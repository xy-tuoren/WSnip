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
using MotionRows = ContextKeyCache::MotionRows;
const MotionRows& fingerprints(const ContextRows& frame, MotionRows& temporary, ContextKeyCache* cache) {
    auto& result = cache && frame.height() <= ContextKeyCache::max_rows ? cache->motion : temporary;
    if (result.band == frame.source_band() && !result.marks.empty()) return result;
    result.band = frame.source_band();
    result.lanes = 0;
    result.marks.assign(frame.height(), Marks{});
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
            if (y >= 2 && (ink & (1u << i)) && (older[i] != previous[i] || key != previous[i])) {
                result.marks[y - 1][i] = std::rotl(older[i], 17) ^ previous[i] ^ std::rotl(key, 37);
                result.lanes |= 1u << i;
            }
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
    std::array<uint8_t, 4> center{};

    void observe(int a, int b, int lane, Rect selected, int height) {
        first = count ? std::min(first, a) : a;
        last = std::max(last, a);
        ++votes[lane];
        ++count;
        central += lane >= bands / 4 && lane < bands * 3 / 4;
        if (lane >= bands * 3 / 8 && lane < bands * 5 / 8) {
            auto& hits = center[std::min(a, b) * 4 / (height - std::abs(a - b))];
            if (hits < 8) ++hits;
        }
        inside += (selected.top <= a && a < selected.bottom) || (selected.top <= b && b < selected.bottom);
    }

    bool article_moves() const {
        // Two scrolling directories and a collapsing title can agree on
        // their own displacement while the entire article has changed.
        return (center[1] >= 8 || center[2] >= 8) && std::count(center.begin(), center.end(), 8) >= 2;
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

// Each key must occur only once in each view. Count only marks that
// independently witness this displacement, distributed along the whole cut.
bool moving_strip(const ContextRows& upper, const ContextRows& lower, Rect strip, Rect patch, int distance) {
    if (strip.width() < std::max(16, upper.width() / 64)) return false;
    const auto a = context_landmarks(upper, strip), b = context_landmarks(lower, strip);
    std::vector<Pair> table(std::bit_ceil(static_cast<unsigned>(upper.height()) * 4));
    for (int y = 1; y < upper.height(); ++y) {
        add(table, a[y], y, true);
        add(table, b[y], y, false);
    }
    int matches = 0, alongside = 0, first = strip.bottom, last = strip.top;
    for (const auto& mark : table) {
        if (mark.a < strip.top || mark.a >= strip.bottom || mark.b <= 0 || mark.a - mark.b != distance) continue;
        ++matches;
        alongside += mark.a >= patch.top && mark.a < patch.bottom;
        first = std::min(first, mark.a);
        last = std::max(last, mark.a);
    }
    return matches >= std::max(10, strip.height() / 6) && alongside >= std::max(3, patch.height() / 6) &&
        first < strip.top + strip.height() / 4 && last >= strip.bottom - strip.height() / 4;
}

int step_limit(int height) {
    return std::min(height - min_displacement_overlap, height * 2 / 3);
}

// For a centered selection the far ends of the overlap can touch a
// toolbar or a floating button. Verify the complete join in document
// coordinates, including part of each crop beyond the join. Both halves
// must move at both ends, with evidence in both outer quarters overall.
bool centered_join(const ContextRows& upper, const ContextRows& lower, Rect crop, int step) {
    const int w = upper.width(), h = upper.height();
    if (step < crop.height() * 3 / 4 || crop.top < h / 4 || crop.bottom > h - h / 4) return false;
    const int depth = std::max(48, crop.height() / 4);
    const int start = std::min(crop.bottom, crop.top + step) - depth;
    const int end = std::max(crop.bottom, crop.top + step) + depth;
    if (start < step || end > h) return false;
    const auto count = static_cast<size_t>(end - start) * w;
    if (std::memcmp(upper.row(start), lower.row(start - step), count * sizeof(uint32_t))) return false;
    bool outer[2]{};
    for (const int y : {start, end - depth}) {
        const auto moves = [&](int lane) {
            const Rect area{w * lane / 4, y, w * (lane + 1) / 4, y + depth};
            return moving_strip(upper, lower, area, area, step);
        };
        for (int side : {0, 1}) {
            if (moves(side ? 3 : 0)) outer[side] = true;
            else if (!moves(1 + side)) return false;
        }
    }
    return outer[0] && outer[1];
}

bool track_changed(const ContextRows& a, const ContextRows& b) {
    const int x = a.width() - 4;
    int same = 0;
    for (int i = 0; i < 8; ++i) {
        const int y = (2 * i + 1) * a.height() / 16;
        const auto u = a.row(y)[x], v = b.row(y)[x];
        int difference = 0;
        for (int s = 0; s < 24; s += 8)
            difference += std::abs(static_cast<int>((u >> s) & 255) - static_cast<int>((v >> s) & 255));
        if (difference <= 24 && ++same > 1) return false;
    }
    return true;
}

bool article_changed(const ContextRows& a, const ContextRows& b, bool track) {
    // A fading thumb alone still needs normal scrollbar cleanup.
    const size_t bytes = size_t(scrollbar_start(a.width())) * sizeof(uint32_t);
    int changes = 0;
    for (int y = 0; y < a.height(); ++y) {
        if (!std::memcmp(a.row(y), b.row(y), bytes)) continue;
        if (track) return true;
        if (++changes >= a.height() / 4) return false;
    }
    return changes != 0;
}

// Count only distinctive strokes with the same position in each frame.
// For a short crop, both its own text and the surrounding page must agree.
bool layout_agrees(const MotionRows& a, const MotionRows& b, Rect selected, PanelInsets panels, int dy, int tenths) {
    const int h = static_cast<int>(a.marks.size());
    const int first = std::max(0, -dy), end = h - std::max(0, dy);
    const int mid = (first + end) / 2;
    std::vector<Pair> table(std::bit_ceil(static_cast<unsigned>(h) * 4));
    unsigned upper = 0, lower = 0;
    int hits = 0, total = 0, inside = 0, local = 0;
    const int width = a.band.width();
    for (int lane = 0; lane < bands; ++lane) {
        if (lane * width / bands < panels.left || (lane + 1) * width / bands > width - panels.right) continue;
        std::fill(table.begin(), table.end(), Pair{});
        for (int y = 1; y + 1 < h; ++y) {
            add(table, a.marks[y][lane], y, true);
            add(table, b.marks[y][lane], y, false);
        }
        for (const auto& mark : table) {
            if (mark.b <= first || mark.b + 1 >= end) continue;
            const bool selected_row = mark.b >= selected.top && mark.b < selected.bottom;
            ++total;
            local += selected_row;
            if (mark.a != mark.b + dy) continue;
            ++hits;
            inside += selected_row;
            (mark.b < mid ? upper : lower) |= 1u << lane;
        }
    }
    const auto both = upper & lower;
    return hits >= 64 && hits * 10 >= total * tenths && inside >= 16 && inside * 10 >= local * tenths &&
           std::popcount(both & 0xffu) >= 3 && std::popcount(both >> 8) >= 3 && std::popcount(both & 0x03c0u) >= 2;
}
} // namespace

std::optional<LayoutMotion> layout_motion(ContextView prior, ContextRows current, PanelInsets panels, bool reflowed) {
    const auto selected = prior.selection;
    auto& image = prior.image;
    if (image.bounds() != current.bounds() || image.width() < 160 || image.height() < 96 ||
        image.height() > ContextKeyCache::max_rows || selected.empty() || intersect(image.bounds(), selected) != selected) return {};
    const bool track = track_changed(image, current);
    const bool stationary = article_changed(image, current, track);
    if (!stationary && !reflowed) return {};
    ContextKeyCache first, second;
    if (!image.cache) image.cache = &first;
    if (!current.cache || current.cache == image.cache) current.cache = &second;
    const auto& old = fingerprints(image, first.motion, image.cache);
    const auto& now = fingerprints(current, second.motion, current.cache);
    if (stationary && layout_agrees(old, now, selected, panels, 0, track ? 6 : 9))
        return LayoutMotion{0, track || reflowed};

    // Only after a witnessed reflow, and only for a short, independently
    // measured scroll. Never use this exception to search history.
    if (!reflowed) return {};
    const auto movement = measure_motion(image, current, selected);
    if (!movement.dy || !movement.spans_article || !movement.spans_overlap ||
        std::abs(*movement.dy) > std::min(image.height() / 3, selected.height() - 12) ||
        !layout_agrees(old, now, selected, panels, *movement.dy, 6)) return {};
    return LayoutMotion{*movement.dy, true};
}

// Some pages have long blank stretches next to a narrow moving column.
// A column cannot start a capture. It must have traveled with the article
// in the preceding step, using the same physical columns in all three views.
std::optional<int> continued_margin_step(const ContextRows& prior, const ContextRows& anchor,
                                         const ContextRows& incoming, int previous_step, PanelInsets panels) {
    const int w = anchor.width(), h = anchor.height();
    if (prior.bounds() != anchor.bounds() || incoming.bounds() != anchor.bounds() || h < 240 ||
        h > ContextKeyCache::max_rows || w < 160 || !previous_step || previous_step <= -h || previous_step >= h) return {};
    const int left = panels.left, right = w - panels.right;
    if (left < 0 || right > w || (right - left) * 2 <= w) return {};
    const int width = std::min((right - left) / 4, std::max(64, w / 9));
    std::vector<Pair> table(std::bit_ceil(static_cast<unsigned>(h) * 4));
    struct Count { int hits{}, first{}, last{}; };
    std::vector<Count> votes(2 * h - 1);
    const auto dominant = [&](const auto& a, const auto& b) -> std::optional<int> {
        std::fill(table.begin(), table.end(), Pair{});
        std::fill(votes.begin(), votes.end(), Count{});
        for (int y = 1; y < h; ++y) {
            add(table, a[y], y, true);
            add(table, b[y], y, false);
        }
        for (const auto& mark : table) {
            if (mark.a <= 0 || mark.b <= 0) continue;
            auto& v = votes[h - 1 + mark.a - mark.b];
            v.first = v.hits ? std::min(v.first, mark.a) : mark.a;
            v.last = std::max(v.last, mark.a);
            ++v.hits;
        }
        const auto best = std::max_element(votes.begin(), votes.end(), [](Count lhs, Count rhs) { return lhs.hits < rhs.hits; });
        const int dy = static_cast<int>(best - votes.begin()) - h + 1;
        const int length = h - std::abs(dy), top = std::max(0, dy);
        if (!dy || best->hits < std::max(20, length / 6) || best->first >= top + length / 3 ||
            best->last < top + 2 * length / 3) return {};
        for (auto it = votes.begin(); it != votes.end(); ++it)
            if (it != best && it->hits * 4 >= best->hits) return {};
        return dy;
    };
    std::optional<int> step;
    for (int x : {left, right - width}) {
        const Rect strip{x, 0, x + width, h};
        const auto reference = context_landmarks(anchor, strip);
        const auto dy = dominant(reference, context_landmarks(incoming, strip));
        if (!dy || dominant(context_landmarks(prior, strip), reference) != previous_step) continue;
        if ((*dy > 0) != (previous_step > 0) || (step && step != dy)) return {};
        step = dy;
    }
    return step;
}

bool distinct_moving_rows(const ContextRows& upper, const ContextRows& lower, Rect overlap, int distance) {
    // The caller has checked every pixel. These keys distinguish blank
    // surroundings with a moving margin from a repeated blank viewport.
    if (upper.bounds() != lower.bounds() || overlap.height() < 48 || upper.height() > ContextKeyCache::max_rows ||
        distance <= 0 || overlap.top < distance || intersect(overlap, upper.bounds()) != overlap) return false;
    // Fine detail near one edge can be lost at the sampling stride of a
    // wide page. Keep the unbroken row check and inspect both outer bands.
    const int width = overlap.width() / 4;
    return moving_strip(upper, lower, {overlap.left, overlap.top, overlap.left + width, overlap.bottom}, overlap, distance) ||
           moving_strip(upper, lower, {overlap.right - width, overlap.top, overlap.right, overlap.bottom}, overlap, distance);
}

namespace {
// The two samples must remain inside the color range of the same sharp
// edge. Compare only neighbors that the two captures reproduce exactly.
bool rasterized_edge(const ContextRows& upper, const ContextRows& lower, int step, Point point, bool check_surround = false) {
    const auto original = upper.row(point.y + step)[point.x];
    const auto incoming = lower.row(point.y)[point.x];
    if ((original ^ incoming) & 0xff000000u) return false;
    const auto area = intersect({point.x - 2, point.y - 2, point.x + 3, point.y + 3},
                                {0, 0, upper.width(), upper.height() - step});
    std::array<int, 3> low{255, 255, 255}, high{};
    int same = 0;
    const auto channel = [](uint32_t color, int c) { return int((color >> (c * 8)) & 255u); };
    for (int y = area.top; y < area.bottom; ++y) {
        const auto* a = upper.row(y + step);
        const auto* b = lower.row(y);
        for (int x = area.left; x < area.right; ++x) {
            if (a[x] != b[x]) continue;
            ++same;
            for (int c = 0; c < 3; ++c) {
                low[c] = std::min(low[c], channel(a[x], c));
                high[c] = std::max(high[c], channel(a[x], c));
            }
        }
    }
    if (check_surround) {
        // Closely spaced strokes can cover much of the small sample.
        // Keep its exact color range and verify a wider matching rim.
        if (same < 10 || point.x < 5 || point.y < 5 || point.x + 5 >= upper.width() ||
            point.y + step + 5 >= upper.height()) return false;
        int matching = 0;
        for (int y = point.y - 5; y <= point.y + 5; ++y) {
            const auto* a = upper.row(y + step);
            const auto* b = lower.row(y);
            for (int x = point.x - 5; x <= point.x + 5; ++x) matching += a[x] == b[x];
        }
        if (matching * 3 < 2 * 121) return false;
    } else if (same * 3 < 2 * area.width() * area.height()) return false;
    int contrast = 0;
    for (int c = 0; c < 3; ++c) {
        const int before = channel(original, c), now = channel(incoming, c);
        const int range = high[c] - low[c];
        if (std::min(before, now) < low[c] - 2 || std::max(before, now) > high[c] + 2 ||
            std::abs(before - now) * 2 > range) return false;
        contrast = std::max(contrast, range);
    }
    return contrast >= 16;
}

// If every changed row has a single sample on each side, compare the
// actual reflected pixels. One complete rendering must match across both
// corners, not alternate between the two frames from row to row.
struct MirroredCorners {
    int first{}, last{}, bottom{}, center{};
    bool before{true}, after{true};

    bool observe(const ContextRows& upper, const ContextRows& lower, int step, int y, int x, int other) {
        if (!bottom) {
            center = x + other;
            first = x;
        } else if (y != bottom || x + other != center || std::abs(last - x) != 1) return false;
        last = x;
        bottom = y + 1;
        for (int u : {x, other}) for (int bit : {0, 8, 16}) {
            const auto channel = [=](uint32_t color) { return static_cast<int>((color >> bit) & 255u); };
            if (std::abs(channel(upper.row(y + step)[u]) - channel(lower.row(y)[u])) > 8) return false;
        }
        const auto mirrors = [&](const ContextRows& frame, int row) {
            for (int v = row - 2; v <= row + 2; ++v) for (int i = -2; i <= 2; ++i)
                if (frame.row(v)[x + i] != frame.row(v)[other - i]) return false;
            return true;
        };
        before = before && mirrors(upper, y + step);
        after = after && mirrors(lower, y);
        return before || after;
    }
};
} // namespace

// A card near the far end of a crop can have two differently rasterized
// corners. Keep the entire gap and both seams exact. Only a verified
// reflected pair can extend beyond the far quarter of either crop.
bool rasterized_article_ends(const ContextRows& upper, const ContextRows& lower, Rect overlap, int step, Rect crop) {
    const int h = crop.height(), width = overlap.width();
    if (h < 80 || width < 192 || upper.bounds() != lower.bounds() || intersect(upper.bounds(), crop) != crop ||
        step <= h || step > h * 2 || step >= upper.height() ||
        overlap.top != crop.top || overlap.bottom != crop.bottom + step || overlap.top < step ||
        intersect(upper.bounds(), overlap) != overlap) return false;
    const int depth = std::min(64, h / 4), extent = h * 2 / 3;
    const auto shared = overlap.offset(0, -step);
    const int limit = static_cast<int>(std::min<int64_t>(256, int64_t(width) * shared.height() / 2048));
    int left = 0, right = 0, brighter = 0, rows = 0, end = 0;
    MirroredCorners pair;
    bool reflected = true, near_end = true;
    for (int y = shared.top; y < shared.bottom; ++y) {
        const auto* a = upper.row(y + step);
        const auto* b = lower.row(y);
        if (std::equal(a + shared.left, a + shared.right, b + shared.left)) continue;
        const int side = y < shared.top + extent ? -1 : y >= shared.bottom - extent ? 1 : 0;
        if (!side || (end && end != side)) return false;
        end = side;
        near_end &= y < shared.top + depth || y >= shared.bottom - depth;
        ++rows;
        int first = shared.right, last = shared.left, count = 0;
        for (int x = shared.left; x < shared.right; ++x) {
            if (a[x] == b[x]) continue;
            if (x < shared.left + 5 || x >= shared.right - 5 || left + right >= limit) return false;
            if (x < shared.left + width / 4) ++left;
            else if (x >= shared.right - width / 4) ++right;
            else return false;
            brighter += a[x] < b[x];
            if (!count) first = x;
            ++count;
            last = x;
            if (!rasterized_edge(upper, lower, step, {x, y}, true)) return false;
        }
        reflected = reflected && count == 2 && first < shared.left + width / 4 &&
                    last >= shared.right - width / 4 && pair.observe(upper, lower, step, y, first, last);
        if (!reflected && !near_end) return false;
    }
    if (left < 4 || right < 4 || rows < 4) return false;
    const bool paired = reflected && left == right && std::abs(pair.last - pair.first) == rows - 1;
    if (!paired && (!near_end || brighter < 4 || left + right - brighter < 4)) return false;
    // Keep the opposite crop as an independent source of moving text.
    if (end < 0) overlap.top += near_end ? depth : extent;
    else overlap.bottom -= near_end ? depth : extent;
    return distinct_moving_rows(upper, lower, overlap, step);
}

std::optional<ContextTravel> rasterized_margin_travel(const ContextView& previous, const ContextRows& incoming,
                                                       const MotionEvidence& motion) {
    if (!motion.dy || !motion.spans_overlap || !motion.spans_article || !motion.touches_selection) return {};
    const int w = incoming.width(), h = incoming.height(), dy = *motion.dy;
    const auto crop = previous.selection;
    if (w < 192 || h < 240 || h > ContextKeyCache::max_rows || previous.image.bounds() != incoming.bounds() ||
        crop.left || crop.right != w || crop.height() < 48 || intersect(incoming.bounds(), crop) != crop ||
        dy > step_limit(h) || dy < -step_limit(h)) return {};
    const int step = std::abs(dy);
    const auto& upper = dy > 0 ? previous.image : incoming;
    const auto& lower = dy > 0 ? incoming : previous.image;
    if (centered_join(upper, lower, crop, step))
        return ContextTravel{dy, {}, context_gap(previous.image, incoming, crop, dy, h), {}};
    if (step < crop.height()) return {};
    const int overlap = h - step;
    const int limit = std::min(4096, w * overlap / 1024);
    int left = w, right = 0, changes = 0, rows = 0;
    // Neither selection can be overpainted. The cut must lie in the gap,
    // between sixteen identical full-width lines on each side.
    int clear = 0, seam = -1;
    const auto consider = [&](int end) {
        const int y = std::min(crop.top, end - 16);
        if (y >= clear + 16 && y >= crop.bottom - step) seam = y;
    };
    for (int y = 0; y < overlap; ++y) {
        const auto* a = upper.row(y + step);
        const auto* b = lower.row(y);
        if (std::equal(a, a + w, b)) continue;
        consider(y);
        clear = y + 1;
        ++rows;
        for (int x = 0; x < w; ++x) {
            if (a[x] == b[x]) continue;
            left = std::min(left, x);
            right = std::max(right, x + 1);
            if ((left < w - w / 3 && right > w / 3) || ++changes > limit ||
                !rasterized_edge(upper, lower, step, {x, y})) return {};
        }
    }
    consider(overlap);
    if (seam < 0 || changes < 12 || rows < 4 || right - left < w / 24 ||
        !moving_article_sides(upper, lower, 0, w, 0, step)) return {};
    ContextTravel result{dy, {}, {}, {}};
    if (step > crop.height()) {
        result.gap = Image(w, step - crop.height());
        for (int y = crop.bottom; y < step + crop.top; ++y) {
            const auto* source = y < step + seam ? upper.row(y) : lower.row(y - step);
            std::copy_n(source, w, result.gap.row(y - crop.bottom));
        }
    }
    return result;
}

Rect moving_illustration(const ContextRows& upper, const ContextRows& lower, Rect overlap, int distance) {
    if (upper.bounds() != lower.bounds() || upper.height() > ContextKeyCache::max_rows ||
        overlap.height() < 48 || overlap.width() < 96 || distance <= 0 || overlap.top < distance ||
        intersect(overlap, upper.bounds()) != overlap) return {};
    Rect patch{overlap.right, overlap.bottom, overlap.left, overlap.top};
    const int minimum = std::max(24, overlap.width() / 8);
    const auto bytes = static_cast<size_t>(overlap.width()) * sizeof(uint32_t);
    for (int y = overlap.top; y < overlap.bottom; ++y) {
        const auto* a = upper.row(y);
        const auto* b = lower.row(y - distance);
        if (!std::memcmp(a + overlap.left, b + overlap.left, bytes)) continue;
        // Refuse scattered edits, including a conflicting text pixel outside
        // the rectangle. Every pixel in either remaining side strip matches.
        if (!patch.empty() && patch.bottom != y) return {};
        int left = overlap.left, right = overlap.right;
        while (a[left] == b[left]) ++left;
        while (a[right - 1] == b[right - 1]) --right;
        if (right - left < minimum) return {};
        // Do not stretch a box around an unrelated glyph beside a picture.
        // Check a short run on each edge, then sample across its interior.
        const int edge = std::clamp((right - left) / 32, 3, 8);
        for (int i = 1; i < edge; ++i)
            if (a[left + i] == b[left + i] || a[right - i - 1] == b[right - i - 1]) return {};
        patch.left = std::min(patch.left, left);
        patch.right = std::max(patch.right, right);
        if (patch.left - overlap.left < 16 && overlap.right - patch.right < 16) return {};
        patch.top = std::min(patch.top, y);
        patch.bottom = y + 1;
        int changed = 0, gap = 0;
        for (int i = 0; i < 16; ++i) {
            const int x = left + (2 * i + 1) * (right - left) / 32;
            gap = a[x] == b[x] ? gap + 1 : 0;
            if (gap >= 4) return {};
            changed += gap == 0;
        }
        if (changed < 8) return {};
    }
    if (patch.height() < 8) return {};
    if (moving_strip(upper, lower, {overlap.left, overlap.top, patch.left, overlap.bottom}, patch, distance) ||
        moving_strip(upper, lower, {patch.right, overlap.top, overlap.right, overlap.bottom}, patch, distance)) return patch;
    return {};
}

std::optional<int> illustrated_step(const ContextRows& anchor, const ContextRows& incoming,
                                   PanelInsets panels, int previous_step, Rect* illustration) {
    const int w = anchor.width(), h = anchor.height();
    if (incoming.bounds() != anchor.bounds() || !previous_step || h < 160 || h > ContextKeyCache::max_rows ||
        panels.left < 0 || panels.right < 0 || panels.left + panels.right >= w / 2) return {};
    const int right = w - panels.right;
    for (int y = 0; y < h; ++y) {
        const auto* a = anchor.row(y);
        const auto* b = incoming.row(y);
        if (!std::equal(a, a + panels.left, b) || !std::equal(a + right, a + w, b + right)) return {};
    }
    const auto motion = measure_motion(anchor, incoming, anchor.bounds());
    if (!motion.dy || !motion.spans_overlap || !motion.spans_article || (*motion.dy > 0) != (previous_step > 0))
        return {};
    const int step = *motion.dy, distance = std::abs(step);
    if (distance > step_limit(h)) return {};
    const auto& upper = step > 0 ? anchor : incoming;
    const auto& lower = step > 0 ? incoming : anchor;
    const auto patch = moving_illustration(upper, lower, {panels.left, distance, right, h}, distance);
    if (patch.empty()) return {};
    // To repaint an old strip, see the inner edge of the picture. A
    // partial frame could otherwise move the seam farther into the article.
    if (illustration && (step > 0 ? patch.top > distance : patch.bottom < h))
        *illustration = patch.offset(0, -std::max(0, step));
    return step;
}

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
    MotionRows first, second_frame;
    const auto& old = fingerprints(anchor, first, anchor.cache);
    const auto& now = fingerprints(incoming, second_frame, incoming.cache == anchor.cache ? nullptr : incoming.cache);
    const auto active = old.lanes & now.lanes;
    if (std::popcount(active) < 3) return {};
    std::vector<Pair> table(std::bit_ceil(static_cast<unsigned>(h) * 4));
    std::vector<Support> evidence(2 * h - 1);
    for (int lane = 0; lane < bands; ++lane) {
        if (!(active & (1u << lane))) continue;
        std::fill(table.begin(), table.end(), Pair{});
        for (int y = 1; y + 1 < h; ++y) {
            add(table, old.marks[y][lane], y, true);
            add(table, now.marks[y][lane], y, false);
        }
        for (const auto& item : table) {
            if (item.a <= 0 || item.b <= 0 || item.a == item.b) continue;
            evidence[h - 1 + item.a - item.b].observe(item.a, item.b, lane, selected, h);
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
        result.spans_article = lookup(best).article_moves();
        const int overlap = h - std::abs(best);
        const int top = std::max(0, best);
        result.spans_overlap = lookup(best).first < top + overlap / 3 &&
            lookup(best).last >= top + overlap * 2 / 3 && lookup(best).both_sides(overlap);
    }
    return result;
}
} // namespace wsnip::scroll_detail
