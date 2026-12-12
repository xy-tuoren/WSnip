#include "core/scroll_motion.hpp"

#include <bit>
#include <cstdlib>

namespace wsnip::scroll_detail {
namespace {
using Marks = std::array<uint64_t, bands>;
constexpr int samples = 12;

// Three consecutive scanlines distinguish glyph strokes from the long
// straight edges of toolbars, repeated separators and featureless padding.
std::vector<Marks> fingerprints(const ContextRows& frame) {
    std::vector<Marks> result(frame.height());
    std::array<int, bands * samples> columns{};
    for (int i = 0; i < bands * samples; ++i)
        columns[i] = (2 * i + 1) * frame.width() / (2 * bands * samples);
    Marks older{}, previous{};
    unsigned ink = 0;
    for (int y = 0; y < frame.height(); ++y) {
        const auto* row = frame.row(y);
        unsigned next_ink = 0;
        for (int i = 0; i < bands; ++i) {
            const auto* xs = columns.data() + i * samples;
            const auto first = row[xs[0]] & 0xffffffu;
            uint32_t difference = 0;
            uint64_t key = 14695981039346656037ull;
            for (int x = 0; x < samples; ++x) {
                const auto rgb = row[xs[x]] & 0xffffffu;
                difference |= first ^ rgb;
                key = (key ^ rgb) * 1099511628211ull;
            }
            if (difference) next_ink |= 1u << i;
            if (y >= 2 && (ink & (1u << i)) && (older[i] != previous[i] || key != previous[i]))
                result[y - 1][i] = std::rotl(older[i], 17) ^ previous[i] ^ std::rotl(key, 37);
            older[i] = previous[i];
            previous[i] = key;
        }
        ink = next_ink;
    }
    return result;
}

struct Pair {
    uint64_t key{};
    int a{}, b{};
};

// Reuse one bounded table per column. Duplicates in either frame lose
// their vote. Ignore heavily colliding keys instead of scanning the table.
void add(std::vector<Pair>& table, uint64_t key, int y, bool first) {
    if (!key) return;
    const size_t mask = table.size() - 1;
    size_t index = ((key ^ (key >> 32)) * 11400714819323198485ull) & mask;
    for (int i = 0; i < 32; ++i, index = (index + 1) & mask) {
        auto& item = table[index];
        if (item.key && item.key != key) continue;
        item.key = key;
        auto& value = first ? item.a : item.b;
        value = value ? -1 : y;
        return;
    }
}

struct Support {
    int count{}, inside{}, central{}, first{}, last{};
    std::array<int, bands> votes{};

    void observe(int a, int b, int lane, Rect selected) {
        first = count ? std::min(first, a) : a;
        last = std::max(last, a);
        ++votes[lane];
        ++count;
        central += lane >= bands / 4 && lane < bands * 3 / 4;
        inside += (selected.top <= a && a < selected.bottom) || (selected.top <= b && b < selected.bottom);
    }

    bool both_sides(int overlap) const {
        // A changing illustration can cover the entire center. Two sets
        // of outer columns can still corroborate an existing full-frame match.
        if (count < 48 || last - first < overlap / 3) return false;
        int left = 0, right = 0;
        for (int i = 0; i < bands / 2; ++i) {
            left += votes[i] >= 8;
            right += votes[i + bands / 2] >= 8;
        }
        return left >= 2 && right >= 2;
    }

    bool distributed(int overlap) const {
        if (count < 24 || central < 12 || last - first < std::clamp(overlap / 8, 24, 100)) return false;
        int active = 0, inner = 0;
        for (int i = 0; i < bands; ++i) {
            if (votes[i] < 4) continue;
            ++active;
            inner += i >= bands / 4 && i < bands * 3 / 4;
        }
        return active >= 3 && inner >= 2;
    }
};
} // namespace

MotionEvidence measure_motion(const ContextRows& anchor, const ContextRows& incoming, Rect selected, int proposed) {
    const int h = anchor.height();
    if (anchor.bounds() != incoming.bounds() || h < 48 || h > 32768 || anchor.width() < 64 ||
        selected.empty() || intersect(selected, anchor.bounds()) != selected) return {};
    const auto old = fingerprints(anchor), now = fingerprints(incoming);
    std::vector<Pair> table(std::bit_ceil(static_cast<unsigned>(h) * 4));
    std::vector<Support> evidence(2 * h - 1);
    for (int lane = 0; lane < bands; ++lane) {
        std::fill(table.begin(), table.end(), Pair{});
        for (int y = 1; y + 1 < h; ++y) {
            add(table, old[y][lane], y, true);
            add(table, now[y][lane], y, false);
        }
        for (const auto& item : table) {
            if (item.a <= 0 || item.b <= 0 || item.a == item.b) continue;
            evidence[h - 1 + item.a - item.b].observe(item.a, item.b, lane, selected);
        }
    }
    // A title bar can move part of the way while the article keeps going.
    // Vote by the central half, so two dense directories cannot outvote it.
    int best = 0, second = 0;
    const auto lookup = [&](int dy) -> const Support& { return evidence[h - 1 + dy]; };
    for (int dy = 1 - h; dy < h; ++dy) {
        const auto& score = lookup(dy);
        if (!score.distributed(h - std::abs(dy))) continue;
        if (score.central > lookup(best).central) {
            second = best;
            best = dy;
        } else if (score.central > lookup(second).central) second = dy;
    }
    MotionEvidence result;
    if (proposed > -h && proposed < h) {
        const int overlap = h - std::abs(proposed);
        result.proposed_supported = lookup(proposed).distributed(overlap) ||
            (selected == anchor.bounds() && lookup(proposed).both_sides(overlap));
    }
    if (best && lookup(best).central > lookup(second).central * 2) {
        result.dy = best;
        result.touches_selection = lookup(best).inside >= 4;
        const int overlap = h - std::abs(best);
        const int top = std::max(0, best);
        result.spans_overlap = lookup(best).first < top + overlap / 3 &&
            lookup(best).last >= top + overlap * 2 / 3 && lookup(best).both_sides(overlap);
    }
    return result;
}
} // namespace wsnip::scroll_detail
