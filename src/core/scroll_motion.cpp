#include "core/scroll_motion.hpp"

#include <bit>
#include <cstdlib>
#include <cstring>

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

template<typename Row>
std::vector<uint64_t> transitions(int w, int count, Row row_at) {
    constexpr int points = 32;
    std::array<int, points> columns{};
    for (int i = 0; i < points; ++i) columns[i] = (2 * i + 1) * w / (points * 2);
    std::vector<uint64_t> keys(count);
    uint64_t previous = 0;
    for (int y = 0; y < count; ++y) {
        const auto* row = row_at(y);
        uint64_t key = 14695981039346656037ull;
        unsigned changes = 0;
        for (int i = 0; i < points; ++i) {
            const auto rgb = row[columns[i]] & 0xffffffu;
            key = (key ^ rgb) * 1099511628211ull;
            if (i && rgb != (row[columns[i - 1]] & 0xffffffu)) changes |= 1u << i;
        }
        // Count the leading edge of a repeated scanline in a single glyph once.
        if (y && key != previous && (changes & 0x0000ffffu) && (changes & 0xfffe0000u)) keys[y] = key;
        previous = key;
    }
    return keys;
}

int step_limit(int height) {
    return std::min(height - min_displacement_overlap, height * 2 / 3);
}
} // namespace

// A previous wheel step is a cheap hypothesis for steady motion. Compare
// every pixel before reusing any fingerprints. Two well-separated rows in
// the selected overlap must also be unique in the union of both views, so
// repeated list cells or a long stretch of whitespace cannot set the speed.
bool exact_translation(const ContextRows& anchor, const ContextRows& incoming, Rect selected, int step) {
    const int w = anchor.width(), h = anchor.height();
    if (!step || anchor.bounds() != incoming.bounds() || w < 64 || h > 32768 ||
        selected.empty() || intersect(selected, anchor.bounds()) != selected ||
        step < -step_limit(selected.height()) || step > step_limit(selected.height())) return false;
    const int distance = std::abs(step);
    const auto& upper = step > 0 ? anchor : incoming;
    const auto& lower = step > 0 ? incoming : anchor;
    if (std::memcmp(upper.row(distance), lower.row(0), static_cast<size_t>(h - distance) * w * sizeof(uint32_t)))
        return false;
    const auto keys = transitions(w, h + distance, [&](int y) {
        return y < h ? upper.row(y) : lower.row(y - distance);
    });
    const auto unique = [&](int begin, int end) {
        int attempts = 0;
        for (int y = begin; y < end && attempts < 8; ++y) {
            if (!keys[y]) continue;
            ++attempts;
            if (std::count(keys.begin(), keys.end(), keys[y]) == 1) return true;
        }
        return false;
    };
    const int begin = selected.top + distance, end = selected.bottom;
    const int third = (end - begin) / 3;
    return unique(begin, begin + third) && unique(end - third, end);
}

std::optional<int> continued_translation(const ContextRows& anchor, const ContextRows& incoming, Rect selected, int predicted) {
    if (exact_translation(anchor, incoming, selected, predicted)) return predicted;
    const int w = anchor.width(), h = selected.height();
    if (!predicted || w < 64 || h < 48 || anchor.height() > 32768 || anchor.bounds() != incoming.bounds() ||
        intersect(selected, anchor.bounds()) != selected) return {};
    // A wheel can accelerate between samples. Search in the part of the
    // selection that survives any short step along the current direction.
    const auto& upper = predicted > 0 ? anchor : incoming;
    const auto& lower = predicted > 0 ? incoming : anchor;
    const auto old = transitions(w, h, [&](int y) { return upper.row(selected.top + y); });
    const auto now = transitions(w, h, [&](int y) { return lower.row(selected.top + y); });
    int attempts = 0;
    for (int y = step_limit(h) + 1; y < h && attempts < 8; ++y) {
        if (!old[y]) continue;
        ++attempts;
        if (std::count(old.begin(), old.end(), old[y]) != 1) continue;
        auto found = std::find(now.begin(), now.end(), old[y]);
        if (found == now.end() || std::find(found + 1, now.end(), old[y]) != now.end()) continue;
        const int distance = y - static_cast<int>(found - now.begin());
        if (distance <= 0 || distance > step_limit(h)) return {};
        const int step = predicted > 0 ? distance : -distance;
        if (step != predicted && exact_translation(anchor, incoming, selected, step)) return step;
        return {};
    }
    return {};
}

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
