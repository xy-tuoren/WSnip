#include "core/scroll_stitcher.hpp"
#include "core/scroll_motion.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <utility>

namespace wsnip {
namespace {
using scroll_detail::ContextRows;
using scroll_detail::PanelInsets;

struct LinkLine {
    int first{}, end{};
    uint32_t old_ink{}, new_ink{};
};

int contrast(uint32_t a, uint32_t b) {
    int sum = 0;
    for (int shift : {0, 8, 16})
        sum += std::abs(static_cast<int>((a >> shift) & 255) - static_cast<int>((b >> shift) & 255));
    return sum;
}

// Text may become bold and use a different foreground. Changed pixels
// must remain on the two antialiasing ramps over a common background.
bool text_shade(uint32_t color, uint32_t ink, uint32_t paper) {
    if (color == ink || color == paper) return true;
    int low = 0, high = 255;
    for (int bit : {0, 8, 16}) {
        const int base = (paper >> bit) & 255;
        int span = static_cast<int>((ink >> bit) & 255) - base;
        int delta = static_cast<int>((color >> bit) & 255) - base;
        if (span < 0) { span = -span; delta = -delta; }
        if (delta < 0 || delta > span) return false;
        if (!span) continue;
        low = std::max(low, (255 * delta - 255 + span - 1) / span);
        high = std::min(high, (255 * delta + 255) / span);
    }
    return low <= high;
}

bool check_link(const ContextRows& a, const ContextRows& b, Rect area, LinkLine& line, uint32_t paper) {
    if (line.end - line.first < 4) return false;
    line.old_ink = line.new_ink = paper;
    for (int y = line.first; y < line.end; ++y) {
        for (int x = area.left; x < area.right; ++x) {
            const auto old = a.row(y)[x], now = b.row(y)[x];
            if (old == now) continue;
            if (contrast(old, paper) > contrast(line.old_ink, paper)) line.old_ink = old;
            if (contrast(now, paper) > contrast(line.new_ink, paper)) line.new_ink = now;
        }
    }
    if (contrast(line.old_ink, line.new_ink) < 48) return false;
    int before = 0, after = 0, shared = 0, solid = 0, blank = 0;
    for (int y = line.first; y < line.end; ++y) {
        for (int x = area.left; x < area.right; ++x) {
            const auto old = a.row(y)[x], now = b.row(y)[x];
            if (old == now) { blank += old == paper; continue; }
            if (!text_shade(old, line.old_ink, paper) || !text_shade(now, line.new_ink, paper)) return false;
            before += old != paper;
            after += now != paper;
            shared += old != paper && now != paper;
            solid += old == line.old_ink && now == line.new_ink;
        }
    }
    return blank * 2 > area.width() * (line.end - line.first) &&
        solid >= 4 && shared * 2 >= std::max(before, after);
}

// A table of contents may shade the current link just as it reaches
// its pinned position. Require a single rectangular fill (with an optional
// accent stripe), unchanged solid ink and matching glyph coverage.
bool same_label(const ContextRows& a, const ContextRows& b, Rect box, int shift) {
    if (box.width() < 16 || box.height() < 8 || box.height() > a.height() / 6) return false;
    const auto* before = a.row(box.top + shift);
    const auto* after = b.row(box.top);
    int transitions = 0;
    for (int x = box.left; x < box.right; ++x) {
        if (contrast(before[x], after[x]) < 24) return false;
        if (x > box.left && (before[x] != before[x - 1] || after[x] != after[x - 1]) && ++transitions > 1)
            return false;
    }
    int strength = 0;
    uint32_t ink{};
    for (int y = box.top + 1; y < box.bottom - 1; ++y) {
        const auto* old = a.row(y + shift);
        const auto* now = b.row(y);
        for (int x = box.left; x < box.right; ++x) {
            if (old[x] != now[x]) continue;
            const int distance = std::min(contrast(old[x], before[x]), contrast(now[x], after[x]));
            if (distance > strength) { strength = distance; ink = old[x]; }
        }
    }
    if (strength < 96) return false;
    int solid = 0, clear = 0, rows = 0;
    for (int y = box.top; y < box.bottom; ++y) {
        const auto* old = a.row(y + shift);
        const auto* now = b.row(y);
        bool lettering = false;
        for (int x = box.left; x < box.right; ++x) {
            if (old[x] == before[x] && now[x] == after[x]) { ++clear; continue; }
            if (old[x] == before[x] || now[x] == after[x] || y == box.bottom - 1 ||
                !text_shade(old[x], ink, before[x]) || !text_shade(now[x], ink, after[x])) return false;
            // Test the same coverage in both composites, allowing one level of rounding.
            for (int bit : {0, 8, 16}) {
                const auto channel = [=](uint32_t pixel) { return static_cast<int>((pixel >> bit) & 255); };
                const int u = channel(ink) - channel(before[x]), v = channel(ink) - channel(after[x]);
                const int error = (channel(old[x]) - channel(before[x])) * v - (channel(now[x]) - channel(after[x])) * u;
                if (std::abs(error) > std::abs(u) + std::abs(v)) return false;
            }
            solid += old[x] == ink && now[x] == ink;
            lettering = true;
        }
        rows += lettering;
    }
    return solid >= 12 && rows >= 4 && clear * 2 >= box.width() * box.height();
}

bool close_channels(uint32_t old, uint32_t now, int tolerance) {
    for (int bit : {0, 8, 16}) {
        const int delta = static_cast<int>((old >> bit) & 255) - static_cast<int>((now >> bit) & 255);
        if (std::abs(delta) > tolerance) return false;
    }
    return true;
}

// A composited gradient can round up and down in different places on
// successive frames. Check this independently of a verified link highlight.
bool balanced_rounding(const ContextRows& a, const ContextRows& b, Rect area, Rect label) {
    int lighter = 0, darker = 0, rows = 0;
    for (int y = area.top; y < area.bottom; ++y) {
        const auto* old = a.row(y);
        const auto* now = b.row(y);
        if (std::equal(old + area.left, old + area.right, now + area.left)) continue;
        const int before = lighter + darker;
        for (int x = area.left; x < area.right; ++x) {
            if (old[x] == now[x] || label.contains({x, y})) continue;
            if (now[x] > old[x]) ++lighter;
            else ++darker;
        }
        rows += before != lighter + darker;
    }
    return !rows || (rows >= 4 && lighter >= 8 && darker >= 8 &&
                     lighter + darker <= area.width() * area.height() / 32);
}

bool same_directory(const ContextRows& a, const ContextRows& b, Rect area, int shift) {
    Rect label{};
    bool rounded = false;
    for (int y = area.top; y < area.bottom; ++y) {
        const auto* old = a.row(y + shift);
        const auto* now = b.row(y);
        if (std::equal(old + area.left, old + area.right, now + area.left)) continue;
        for (int x = area.left; x < area.right; ++x) {
            if (old[x] == now[x]) continue;
            if (!shift && close_channels(old[x], now[x], 1)) { rounded = true; continue; }
            label = unite(label, {x, y, x + 1, y + 1});
            if (label.height() > area.height() / 6) return false;
        }
    }
    if (!label.empty() && (label.bottom >= area.bottom || !same_label(a, b, label, shift))) return false;
    return !rounded || balanced_rounding(a, b, area, label);
}

// With multiple foreground colors, a rounded corner can switch between
// an interior blend and its background. Require a separate, pixel-exact
// copy of every 5 x 5 neighborhood, in both frames. A corner can
// appear mirrored or rotated through a multiple of 90 degrees.
bool repeated_edges(const ContextRows& a, const ContextRows& b, Rect area, int step,
                    const std::vector<Point>& changes, bool outside = false) {
    using Patch = std::array<uint32_t, 50>;
    struct Sample { Patch patch; Point at; bool independent{}; };
    std::vector<Sample> samples;
    samples.reserve(changes.size());
    for (const auto point : changes) {
        if (!area.contains({point.x - 2, point.y - 2}) || !area.contains({point.x + 2, point.y + 2})) return false;
        Patch key;
        key.fill(0xffffffffu);
        for (bool swap : {false, true}) for (int sy : {-1, 1}) for (int sx : {-1, 1}) {
            Patch patch;
            size_t i = 0;
            for (int y = -2; y <= 2; ++y) for (int x = -2; x <= 2; ++x) {
                const int px = point.x + (swap ? y : x) * sx;
                const int py = point.y + (swap ? x : y) * sy;
                patch[i++] = a.row(py + step)[px];
                patch[i++] = b.row(py)[px];
            }
            if (patch < key) key = patch;
        }
        samples.push_back({key, point});
    }
    std::sort(samples.begin(), samples.end(), [](const Sample& lhs, const Sample& rhs) { return lhs.patch < rhs.patch; });
    for (size_t i = 0; i < samples.size();) {
        size_t end = i + 1;
        auto p = samples[i].at;
        Rect bounds{p.x, p.y, p.x + 1, p.y + 1};
        while (end < samples.size() && samples[i].patch == samples[end].patch) {
            p = samples[end++].at;
            bounds = unite(bounds, {p.x, p.y, p.x + 1, p.y + 1});
        }
        if (end - i < 2) return false;
        for (; i < end; ++i) {
            p = samples[i].at;
            samples[i].independent =
                std::max({p.x - bounds.left, bounds.right - 1 - p.x, p.y - bounds.top, bounds.bottom - 1 - p.y}) >= 3;
            if (!outside && !samples[i].independent) return false;
        }
    }
    // Two adjacent pixels of a tiny arc cannot independently validate
    // each other. Outside the crop each must also be inside an already
    // verified 5 x 5 pair. Never propagate that evidence a second time.
    for (const auto& sample : samples) {
        if (sample.independent) continue;
        if (!std::any_of(samples.begin(), samples.end(), [&](const Sample& other) {
                return other.independent && std::abs(other.at.x - sample.at.x) <= 2 &&
                       std::abs(other.at.y - sample.at.y) <= 2;
            })) return false;
    }
    return true;
}

// Adjacent edges can rasterize with slightly different coverage. Every
// change must lie on a blend between two unchanged neighboring colors.
bool same_article(const ContextRows& a, const ContextRows& b, Rect area, int step, bool exact, Rect protected_rows = {}) {
    const int limit = std::min(512, area.width() * area.height() / 2048);
    std::pair<uint32_t, uint32_t> palette{};
    std::vector<Point> changes;
    int lighter = 0, first = area.bottom, last = 0;
    bool single = true, slight = true;
    for (int y = area.top; y < area.bottom; ++y) {
        const auto* old = a.row(y + step);
        const auto* now = b.row(y);
        if (std::equal(old + area.left, old + area.right, now + area.left)) continue;
        if (exact || (y >= protected_rows.top && y < protected_rows.bottom)) return false;
        first = std::min(first, y);
        last = y;
        for (int x = area.left; x < area.right; ++x) {
            if (old[x] == now[x]) continue;
            if (static_cast<int>(changes.size()) >= limit || !close_channels(old[x], now[x], 8)) return false;
            if (!protected_rows.empty()) slight &= close_channels(old[x], now[x], 1);
            bool supported = false;
            const auto blends = [&](int dx, int dy) {
                if (!area.contains({x - dx, y - dy}) || !area.contains({x + dx, y + dy})) return false;
                const auto p = b.row(y - dy)[x - dx], q = b.row(y + dy)[x + dx];
                if (p != a.row(y + step - dy)[x - dx] || q != a.row(y + step + dy)[x + dx] ||
                    contrast(p, q) < 32 || !text_shade(old[x], p, q) || !text_shade(now[x], p, q)) return false;
                supported = true;
                const std::pair<uint32_t, uint32_t> colors = std::minmax(p, q);
                if ((!changes.empty() && palette != colors) || p == old[x] || q == old[x] || p == now[x] || q == now[x])
                    return false;
                palette = colors;
                return true;
            };
            if (!blends(1, 0) && !blends(0, 1) && !blends(1, 1) && !blends(1, -1)) {
                if (!supported) return false;
                single = false;
            }
            changes.push_back({x, y});
            lighter += now[x] > old[x];
        }
    }
    const int changed = static_cast<int>(changes.size());
    if (!protected_rows.empty())
        return changed >= (slight ? 2 : 12) && repeated_edges(a, b, area, step, changes, true);
    return !changed || (changed >= 12 && lighter >= 2 && changed - lighter >= 2 && (last - first) * 6 >= area.height() &&
                        (single || repeated_edges(a, b, area, step, changes)));
}

bool divider_at(const ContextRows& image, int y, int usable) {
    const auto* row = image.row(y);
    const auto* below = image.row(y + 1);
    // A matching quarter plus one pixel rules out a three-quarter edge.
    // Check this before walking a whole blank paragraph.
    if (row[0] != row[usable - 1] || std::equal(row, row + usable / 4 + 1, below) ||
        !std::equal(row + 1, row + usable, row)) return false;
    const int changed = static_cast<int>(std::count_if(below, below + usable,
        [=](auto pixel) { return contrast(pixel, row[0]) > 24; }));
    return changed * 4 >= usable * 3;
}

int shared_divider(const ContextRows& a, const ContextRows& b, int rail, int first = -1) {
    const int usable = scroll_detail::scrollbar_start(a.width());
    int top = 0;
    for (int y = 0; y < a.height() / 4; ++y) {
        if (!std::equal(b.row(y), b.row(y) + usable, a.row(y + rail))) break;
        if (y >= 8 && (y == first || (y > first && divider_at(b, y, usable)))) top = y + 1;
    }
    return top;
}

} // namespace

// A title bar can collapse on the first movement. Ignore it when measuring
// the article and the two directories separately. Repeated rows get no vote.
std::optional<int> scroll_detail::column_displacement(const ContextRows& a, const ContextRows& b, int left, int right,
                                                      int first_row, int minimum, int tolerance) {
    const int h = a.height();
    const Rect body{left, first_row, right, h};
    const auto first = scroll_detail::context_landmarks(a, body);
    const auto next = scroll_detail::context_landmarks(b, body);
    struct Pair { int first{}, next{}; };
    std::unordered_map<uint64_t, Pair> rows;
    const auto record = [](int& value, int y) { value = value ? -1 : y; };
    for (int y = body.top + 1; y < h; ++y) {
        if (first[y]) record(rows[first[y]].first, y);
        if (next[y]) record(rows[next[y]].next, y);
    }
    std::vector<int> votes(2 * h - 1);
    for (const auto& entry : rows) {
        const auto& mark = entry.second;
        if (mark.first <= 0 || mark.next <= 0) continue;
        ++votes[h - 1 + mark.first - mark.next];
    }
    const auto best = std::max_element(votes.begin(), votes.end());
    if (*best < minimum) return {};
    for (auto other = votes.begin(); other != votes.end(); ++other)
        if (std::abs(other - best) > tolerance && *other * 3 >= *best) return {};
    return static_cast<int>(best - votes.begin()) - h + 1;
}

bool scroll_detail::moving_article_sides(const ContextRows& a, const ContextRows& b, int left, int right, int top,
                                         int dy, int minimum) {
    const int third = (right - left) / 3;
    return column_displacement(a, b, left, left + third, top, minimum) == dy &&
           column_displacement(a, b, right - third, right, top, minimum) == dy;
}

// A rounded corner just outside the incoming selection can change its
// rasterization. Protect every selected row and its two adjacent rows.
// The preceding image supplies the old strip, never these changed pixels.
bool scroll_detail::repeated_margin_edges(const ContextRows& a, const ContextRows& b, Rect crop, int dy) {
    if (!dy || a.bounds() != b.bounds() || crop.empty() || intersect(crop, a.bounds()) != crop ||
        dy >= a.height() || dy <= -a.height() || a.height() > ContextKeyCache::max_rows) return false;
    const int distance = std::abs(dy);
    const Rect shared{0, 0, a.width(), a.height() - distance};
    if (shared.height() < std::max(96, a.height() / 3)) return false;
    const auto selected = crop.offset(0, dy < 0 ? -distance : 0).inflated(2);
    return same_article(dy > 0 ? a : b, dy > 0 ? b : a, shared, distance, false, selected);
}

// Midway through a scroll the top bar and both directories can stop as
// one unit. Establish their common displacement separately from the article.
// This verifies an overlap. A subsequent frame still has to confirm each
// directory before its pixels can be removed from the extended strip.
std::optional<scroll_detail::Match> scroll_detail::sticking_header_match(
    const ContextRows& a, const ContextRows& b, Rect selected, std::optional<int> rejected, bool* shared_motion) {
    if (shared_motion) *shared_motion = false;
    const int w = a.width(), h = a.height();
    if (a.bounds() != b.bounds() || w < 256 || h < 240 || h > ContextKeyCache::max_rows) return {};
    const int usable = scrollbar_start(w);
    const int first = h / 4;
    // A missing divider rejects both directories without building three
    // landmark indexes. The shared prefix still has to match at the measured shift.
    int divider = 8;
    while (divider < first && !divider_at(b, divider, usable)) ++divider;
    if (divider == first) return {};
    const auto rail = column_displacement(a, b, 0, w / 6, first);
    if (!rail || *rail < 2 || *rail > first || column_displacement(a, b, w - w / 6, usable, first) != rail) return {};
    const auto step = column_displacement(a, b, w * 3 / 8, w * 5 / 8, first);
    if (!step || *step <= *rail + 3 || *step > h / 2) return {};
    // The selection may have tracked the directories. Never override a
    // third displacement or a disputed article position.
    if (rejected && rejected != rail) return {};

    const int top = shared_divider(a, b, *rail, divider);
    if (!top) return {};
    if (shared_motion) *shared_motion = true;
    int left = 0, right = usable;
    for (int y = top; y < h - *step; ++y) {
        const auto* from = a.row(y + *step);
        const auto* to = b.row(y);
        if (std::equal(from + left, from + right, to + left)) continue;
        for (int x = w / 2 - 1; x >= left; --x) if (from[x] != to[x]) { left = x + 1; break; }
        for (int x = w / 2; x < right; ++x) if (from[x] != to[x]) { right = x; break; }
        if (left > w * 3 / 8 || right < w * 5 / 8 || right - left <= w / 2) return {};
    }
    if (left < w / 12 || right > w - w / 12) return {};
    if (!same_directory(a, b, {0, top, left, h - *rail}, *rail) ||
        !same_directory(a, b, {right, top, usable, h - *rail}, *rail)) return {};
    if (!moving_article_sides(a, b, left, right, top, *step)) return {};
    const int incoming = std::max(0, top - selected.top);
    if (selected != a.bounds()) {
        const Rect overlap{left, selected.top + incoming + *step, right, selected.bottom};
        if (!distinct_moving_rows(a, b, overlap, *step)) return {};
    }
    const PanelGaps panels{PanelGap{left, left, true, *rail}, PanelGap{right, right, true, *rail}};
    return Match{*step, {}, panels, incoming, incoming};
}

// Once both sides stop, require the same layout and an unbroken match
// across the entire body. Check the article in three separate columns.
std::optional<scroll_detail::Match> scroll_detail::stopped_header_match(
    const ContextRows& a, const ContextRows& b, PanelInsets panels, std::optional<int> proposed, bool cropped) {
    const int h = a.height(), w = a.width(), usable = scrollbar_start(w);
    if (a.bounds() != b.bounds() || w < 256 || h < 240 || h > ContextKeyCache::max_rows) return {};
    const int left = panels.left, right = w - panels.right;
    if (left < w / 12 || right >= usable || right - left <= w / 2) return {};
    const int top = shared_divider(a, b, 0);
    if (!top) return {};
    const int third = (right - left) / 3;
    const auto step = column_displacement(a, b, left + third, left + 2 * third, top);
    if (!step || (proposed && step != proposed) || *step < 6 || h - top - *step < std::max(48, h / 4)) return {};
    const auto lhs = column_displacement(a, b, left, left + third, top);
    const auto rhs = column_displacement(a, b, right - third, right, top);
    if ((lhs && lhs != step) || (rhs && rhs != step) || (!lhs && !rhs)) return {};
    if (!lhs || !rhs) {
        // A code block can leave one third without unique rows. Only in
        // a confirmed crop, require two independent groups in the other
        // third, the window's motion and an exact match of the entire body.
        if (!cropped || !proposed || third < 64) return {};
        const auto group = [&](int start, int end) {
            if (column_displacement(a, b, start, end, top) != step) return false;
            // A single changing column at a split can yield many unique
            // row keys. Require strokes spread across the moving group.
            int rows = 0;
            for (int y = top + 1; y < h - *step; ++y) {
                const auto* current = b.row(y);
                int first = end;
                for (int x = start; x < end; ++x) {
                    if (current[x] == b.row(y - 1)[x] || current[x] == a.row(y)[x]) continue;
                    first = std::min(first, x);
                    if (x - first >= (end - start) / 8) {
                        if (++rows >= 12) return true;
                        break;
                    }
                }
            }
            return false;
        };
        const int x = lhs ? left : right - third;
        if (!group(x, x + third / 2) || !group(x + third / 2, x + third) ||
            !group(left + third, left + 2 * third)) return {};
    }
    if (!same_article(a, b, {left, top, right, h - *step}, *step, !lhs || !rhs)) return {};
    for (auto panel : {Rect{0, top, left, h}, Rect{right, top, usable, h}}) {
        if (!same_directory(a, b, panel, 0) || column_displacement(a, b, panel.left, panel.right, top) != 0) return {};
    }
    return Match{*step, {}, {PanelGap{left, left}, PanelGap{right, right}}, top, top};
}

namespace {
struct FillSwap {
    static constexpr int max_height = 128;
    int first{}, second{}, height{};
    uint32_t paper{};
    std::optional<Point> rounding;
};

// Look for two wide bands, which may touch. All other rows must be
// stationary. One rounded accent pixel is checked against its counterpart
// on the moving stripe below, including the surrounding neighborhood.
std::optional<FillSwap> fill_swap(const ContextRows& a, const ContextRows& b, Rect area) {
    if (area.width() < 48 || area.height() < 96 || area.height() > scroll_detail::ContextKeyCache::max_rows) return {};
    std::array<Rect, 2> bands{};
    FillSwap result{};
    int count = 0, stable = 0, votes = 0;
    for (int y = area.top; y < area.bottom; ++y) {
        const auto* u = a.row(y);
        const auto* v = b.row(y);
        const auto* diff = std::mismatch(u + area.left, u + area.right, v + area.left).first;
        if (diff == u + area.right) {
            if (y > area.top && !std::equal(u + area.left, u + area.right, a.row(y - 1) + area.left) &&
                !std::equal(u + area.left + 1, u + area.right, u + area.left)) ++stable;
            for (int x = area.left; x < area.right; ++x) {
                if (!votes) result.paper = u[x];
                votes += u[x] == result.paper ? 1 : -1;
            }
            continue;
        }
        const int x = static_cast<int>(diff - u);
        int changes = 1;
        for (int i = x + 1; i < area.right; ++i) changes += u[i] != v[i];
        if (changes * 2 <= area.width()) {
            if (changes != 1 || result.rounding || !close_channels(u[x], v[x], 1)) return {};
            result.rounding = Point{x, y};
            continue;
        }
        if (!count || y != bands[count - 1].bottom) {
            if (count == 2) return {};
            bands[count++] = {area.left, y, area.right, y};
        }
        bands[count - 1].bottom = y + 1;
    }
    if (!count || stable < 12 || votes <= 0) return {};
    result.first = bands[0].top;
    result.height = bands[0].height() / (count == 1 ? 2 : 1);
    result.second = count == 1 ? result.first + result.height : bands[1].top;
    if (result.second + result.height != bands[count - 1].bottom || result.height < 12 ||
        result.height > FillSwap::max_height || 6 * result.height > area.height()) return {};
    return result;
}

uint32_t block_color(const ContextRows& view, Rect box) {
    uint32_t color = 0;
    int votes = 0;
    for (int y = box.top; y < box.bottom; ++y) {
        const auto* row = view.row(y);
        for (int x = box.left; x < box.right; ++x) {
            if (!votes) color = row[x];
            votes += color == row[x] ? 1 : -1;
        }
    }
    return color;
}

// A renderer can put a rounding difference on a different copy of a
// repeated accent. Require the exact reverse swap in matching neighborhoods.
bool exchanged_corner(const ContextRows& a, const ContextRows& b, Rect area, Point old, Point incoming, Point outside) {
    if (old.x != outside.x) return false;
    for (const auto p : {old, incoming, outside})
        if (!area.contains({p.x - 2, p.y - 2}) || !area.contains({p.x + 2, p.y + 2})) return false;
    for (int dy = -2; dy <= 2; ++dy) {
        const int x = old.x - 2;
        if (!std::equal(a.row(old.y + dy) + x, a.row(old.y + dy) + x + 5, b.row(outside.y + dy) + x) ||
            !std::equal(b.row(incoming.y + dy) + x, b.row(incoming.y + dy) + x + 5, a.row(outside.y + dy) + x))
            return false;
    }
    return true;
}

bool moved_highlight(const ContextRows& a, const ContextRows& b, Rect area) {
    const auto swap = fill_swap(a, b, area);
    if (!swap) return false;
    const uint32_t paper = swap->paper;
    const int h = swap->height;
    const Rect first{area.left, swap->first, area.right, swap->first + h};
    const auto first_color = block_color(a, first);
    const bool forward = first_color != paper;
    const int old = forward ? swap->first : swap->second;
    const int now = forward ? swap->second : swap->first;
    const uint32_t fill = forward ? first_color : block_color(b, first);
    if (contrast(fill, paper) < 24) return false;
    uint32_t ink = paper;
    int left = area.right, right = area.left;
    for (int i = 0; i < h; ++i) {
        const auto* before = a.row(old + i);
        const auto* after = b.row(now + i);
        for (int x = area.left; x < area.right; ++x) {
            if (before[x] == fill && after[x] == fill) {
                left = std::min(left, x);
                right = std::max(right, x + 1);
            }
            for (auto p : {a.row(now + i)[x], b.row(old + i)[x]})
                if (contrast(p, paper) > contrast(ink, paper)) ink = p;
        }
    }
    if ((right - left) * 2 <= area.width() || std::min(contrast(ink, paper), contrast(ink, fill)) < 72) return false;

    int stripe_left = area.right, stripe_right = area.left, accent = 0;
    bool rounded = false;
    struct Letters {
        int same{}, active{}, plain{}, rows{};
        std::array<int, FillSwap::max_height + 2> ink_rows{};
    };
    std::array<Letters, 2> text{};
    for (int i = 0; i < h; ++i) {
        std::array<int, 2> solids{}, background{};
        for (int x = area.left; x < area.right; ++x) {
            const uint32_t u = a.row(old + i)[x], v = b.row(now + i)[x];
            const uint32_t p = b.row(old + i)[x], q = a.row(now + i)[x];
            if (((u ^ paper) | (v ^ paper) | (p ^ paper) | (q ^ paper)) & 0xff000000u) return false;
            if (x < left || x >= right) {
                if (p != paper || q != paper) return false;
                if (u == paper && v == paper) continue;
                if (u != v) {
                    if (rounded || !swap->rounding ||
                        !exchanged_corner(a, b, area, {x, old + i}, {x, now + i}, *swap->rounding)) return false;
                    rounded = true;
                }
                stripe_left = std::min(stripe_left, x);
                stripe_right = std::max(stripe_right, x + 1);
                accent += contrast(u, paper) >= 48;
                continue;
            }
            // The two chapter titles usually have different lengths.
            // Verify clear background for each title at its own position.
            background[0] += p == paper && u == fill;
            background[1] += q == paper && v == fill;
            if (p == paper && q == paper && u == v && text_shade(u, fill, paper)) continue;
            for (size_t j = 0; j < 2; ++j) {
                const uint32_t plain = j ? q : p, active = j ? v : u;
                if (!text_shade(plain, ink, paper) || !text_shade(active, ink, fill)) return false;
                auto& line = text[j];
                line.ink_rows[i + 1] |= (plain != paper ? 1 : 0) | (active != fill ? 2 : 0);
                line.active += active == ink;
                line.plain += plain == ink;
                solids[j] += plain == ink && active == ink;
            }
        }
        for (size_t j = 0; j < text.size(); ++j) {
            if (background[j] * 4 < right - left) return false;
            text[j].same += solids[j];
            text[j].rows += solids[j] > 0;
        }
    }
    if (rounded != swap->rounding.has_value() || stripe_right <= stripe_left || (stripe_right - stripe_left) * 8 > area.width() ||
        accent * 3 < (stripe_right - stripe_left) * h) return false;
    for (const auto& line : text) {
        if (line.rows < 4 || line.same < 8 || line.same * 6 < std::max(line.active, line.plain)) return false;
        // A heavier font may extend a line by one pixel. Standalone marks
        // in wholly blank rows do not belong to that same title.
        for (int i = 1; i <= h; ++i) {
            const auto& rows = line.ink_rows;
            if (rows[i] && (rows[i - 1] | rows[i] | rows[i + 1]) != 3) return false;
        }
    }
    return true;
}

// Scrolling can change the selected link in a pinned table of contents.
// Prove the color swap in both directions and require stationary lettering
// outside the two labels. This never establishes a panel or a displacement.
bool moved_text_color(const ContextRows& a, const ContextRows& b, Rect area) {
    std::array<LinkLine, 2> lines{};
    int count = 0, stable = 0, votes = 0;
    uint32_t paper = 0;
    for (int y = area.top; y < area.bottom; ++y) {
        const auto* old = a.row(y);
        const auto* now = b.row(y);
        if (std::equal(old + area.left, old + area.right, now + area.left)) {
            if (y > area.top && !std::equal(old + area.left, old + area.right, a.row(y - 1) + area.left) &&
                !std::equal(old + area.left + 1, old + area.right, old + area.left)) ++stable;
            continue;
        }
        if (!count || y > lines[count - 1].end + 1) {
            if (count == 2) return false;
            lines[count++].first = y;
        }
        lines[count - 1].end = y + 1;
        for (int x = area.left; x < area.right; ++x) {
            if (!votes) paper = old[x];
            votes += old[x] == paper ? 1 : -1;
        }
    }
    if (count != 2 || stable < 12 || !votes) return false;
    const auto rows = lines[0].end - lines[0].first + lines[1].end - lines[1].first;
    if (rows * 3 > area.height() || rows > 192) return false;
    for (auto& line : lines)
        if (!check_link(a, b, area, line, paper)) return false;
    return lines[0].old_ink == lines[1].new_ink && lines[0].new_ink == lines[1].old_ink;
}

} // namespace

bool scroll_detail::link_highlight_changed(const ContextRows& a, const ContextRows& b, Rect area) {
    if (area.width() < 16 || area.height() < 48 || intersect(a.bounds(), area) != area || a.bounds() != b.bounds())
        return false;
    return moved_text_color(a, b, area) || moved_highlight(a, b, area);
}

// A directory at the start of its sticky range moves a shorter distance
// than the article. Find that boundary from the already verified copy.
// On the return trip its displacement follows from the same page position.
std::optional<scroll_detail::ContextTravel> scroll_detail::ScrollPanels::released_directories(
    const ContextView& previous, const ContextRows& incoming, int dy, bool leading) const {
    const auto& anchor = previous.image;
    const auto crop = previous.selection;
    const int w = anchor.width(), h = anchor.height(), distance = std::abs(dy);
    if ((!panels_[0].anchor && !panels_[1].anchor) || anchor.bounds() != incoming.bounds() ||
        !distance || distance + 64 > h || h > ContextKeyCache::max_rows || w < 160 || crop.height() < 48) return {};
    const int from = previous.position, to = from + dy;
    const auto exact = [&](int left, int right, int delta) {
        const int shift = std::abs(delta);
        const auto& upper = delta > 0 ? anchor : incoming;
        const auto& lower = delta > 0 ? incoming : anchor;
        const int begin = std::max(shift, crop.top), end = std::min(h, crop.bottom + shift);
        if (end - begin < 48) return false;
        const auto bytes = static_cast<size_t>(right - left) * sizeof(uint32_t);
        for (int y = begin; y < end; ++y)
            if (std::memcmp(upper.row(y) + left, lower.row(y - shift) + left, bytes)) return false;
        return true;
    };
    ContextTravel travel{dy, {}, {}, {}};
    for (size_t side = 0; side < panels_.size(); ++side) {
        const auto& panel = panels_[side];
        if (!panel.anchor) continue;
        const auto& stored = *panel.anchor;
        const int columns = stored.pixels.width(), left = stored.x, right = left + columns;
        if (stored.pixels.height() != crop.height() || columns < w / 16 ||
            (side == 0 ? left != 0 : right != w) || from + crop.height() > panel.end) return {};
        (side == 0 ? travel.panels.left : travel.panels.right) = columns;
        if (panel.document_top) {
            const int head = *panel.document_top;
            const int shift = std::min(to, head) - std::min(from, head);
            if (!exact(left, right, shift)) return {};
            if (shift) travel.directory_heads[side] = head;
            continue;
        }
        if (!leading || dy >= 0 || panel.first > from) return {};
        if (exact(left, right, 0)) continue;
        // The same panel must still be visible at the anchor. An updated
        // selection or independent motion cannot move an old directory.
        for (int y = 0; y < crop.height(); ++y)
            if (!std::equal(stored.pixels.row(y), stored.pixels.row(y) + columns,
                            anchor.row(crop.top + y) + left)) return {};
        const auto shift = column_displacement(anchor, incoming, left, right, 0);
        if (!shift || *shift >= 0 || *shift < dy || crop.top - *shift > h || !exact(left, right, *shift)) return {};
        travel.directory_heads[side] = to - *shift;
    }
    if (!travel.directory_heads[0] && !travel.directory_heads[1]) return {};
    const int left = travel.panels.left, right = w - travel.panels.right;
    if (right - left <= w / 2 || left > w * 3 / 8 || right < w * 5 / 8 || !exact(left, right, dy)) return {};
    if (distance > crop.height()) {
        const auto& upper = dy > 0 ? anchor : incoming;
        const auto& lower = dy > 0 ? incoming : anchor;
        travel.gap = Image(w, distance - crop.height());
        for (int y = crop.bottom; y < crop.top + distance; ++y)
            std::copy_n(y < h ? upper.row(y) : lower.row(y - distance), w, travel.gap.row(y - crop.bottom));
    }
    return travel;
}

// The header hides some of the new selection. Borrow those article rows from
// the earlier capture. Switch to the newer one at the first visible selected
// row or at the edge of the older capture, whichever comes first.
void scroll_detail::append_below_header(Image& target, int offset, const ContextRows& prior, const ContextRows& current,
                                         Rect crop, int header, int distance) {
    const int seam = std::min(prior.height(), distance + std::max(crop.top, header));
    for (int i = 0; i < distance; ++i) {
        const int y = crop.bottom + i;
        const auto* source = y < seam ? prior.row(y) : current.row(y - distance);
        std::copy_n(source, target.width(), target.row(offset + i));
    }
}

} // namespace wsnip
