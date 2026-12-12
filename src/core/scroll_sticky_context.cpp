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

// A title bar can collapse on the first movement. Ignore it when measuring
// the article and the two directories separately. Repeated rows get no vote.
std::optional<int> displacement(const ContextRows& a, const ContextRows& b, int left, int right,
                                int first_row, int minimum = 12, int tolerance = 0) {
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

bool directory(const ContextRows& image, Rect selected, int left, int right) {
    const Rect area{left, selected.top + image.top, right, selected.bottom + image.top};
    return scroll_detail::visible_panel_background(image.source, area, scroll_detail::panel_background(image.source, area));
}

// Verify every article pixel across the transition. An outer strip with
// a shorter travel is only a candidate until it stops in a third frame.
struct Shift { int dy, seam; PanelInsets panels; };
std::optional<Shift> measure(const ContextRows& a, const ContextRows& b, Rect selected, const PanelInsets* known) {
    const int w = a.width(), h = a.height();
    if (w < 160 || h < 240) return {};
    const bool near_edge = selected.top < h / 4 || selected.bottom > h * 3 / 4;
    const int required = std::max(48, selected.height() / 3);
    auto step = displacement(a, b, w * 3 / 8, w * 5 / 8, h / 4);
    if (!step) {
        step = displacement(a, b, w * 3 / 8, w * 5 / 8, h / 6);
        if (step && h - std::abs(*step) - h / 4 >= required) return {};
    }
    if (!step || std::abs(*step) < 8) return {};
    const int distance = std::abs(*step);
    const auto& upper = *step > 0 ? a : b;
    const auto& lower = *step > 0 ? b : a;
    // Stay clear of the toolbar unless the surviving overlap is short. Even
    // near the top require a continuous run, never skip conflicting rows.
    int bottom = std::min(h - distance, selected.bottom);
    const int first_row = near_edge ? 0 : (bottom - h / 4 >= required ? h / 4 : h / 6);
    int top = std::max(first_row, selected.top - distance);
    if (near_edge) {
        // One selection can disappear completely during the first fling.
        // Check the shared rows all the way to the crop and a separate
        // stretch of the article on its far side, in either direction.
        if (distance >= selected.bottom) bottom += required;
        if (selected.top + distance >= h) top -= required;
    }
    if (top < 0 || bottom > h - distance || bottom - top < required) return {};
    int left = known ? known->left : 0, right = known ? w - known->right : w;
    if (right - left <= w / 2 || left > w * 3 / 8 || right < w * 5 / 8) return {};
    for (int y = top; y < bottom; ++y) {
        const auto* u = upper.row(y + distance);
        const auto* v = lower.row(y);
        if (!std::memcmp(u + left, v + left, static_cast<size_t>(right - left) * sizeof(uint32_t))) continue;
        for (int x = w / 2 - 1; x >= left; --x) if (u[x] != v[x]) { left = x + 1; break; }
        for (int x = w / 2; x < right; ++x) if (u[x] != v[x]) { right = x; break; }
        if (right - left <= w / 2 || left > w * 3 / 8 || right < w * 5 / 8) return {};
    }
    if (!left && right == w) return {};
    // After the first crop, more of the same stationary directory can become
    // visible. Never admit a new side or move the boundary into an article.
    if (known && ((!known->left && left) || (!known->right && right != w))) return {};
    const auto panel = [&](int start, int end) {
        if (start == end) return true;
        if (end - start < w / 16 || !directory(a, selected, start, end) || !directory(b, selected, start, end)) return false;
        const auto motion = displacement(a, b, start, end, first_row, 12, known ? 0 : 2);
        if (!motion) return false;
        if (!known && *motion) return (*motion > 0) == (*step > 0) && std::abs(*motion) >= 4 && std::abs(*motion) + 12 < distance;
        if (*motion) return false;
        for (int y = selected.top; y < selected.bottom; ++y)
            if (!std::equal(a.row(y) + start, a.row(y) + end, b.row(y) + start)) return false;
        return true;
    };
    if (!panel(0, left) || !panel(right, w)) return {};
    // Check moving detail on both sides of the body. A local animation in a
    // central card cannot establish the motion of a page surrounding it.
    if (!scroll_detail::moving_article_sides(a, b, left, right, first_row, *step, 8)) return {};
    return Shift{*step, distance + (top + bottom) / 2, {left, w - right}};
}
} // namespace

// Without a divider, require both outer columns to move by one shorter
// distance and then stop. Only reconnect after the third frame confirms
// the article independently and both full-height margins are unchanged.
std::optional<scroll_detail::ContextTravel> scroll_detail::stopping_directories(
    const ContextRows& a, const ContextRows& b, const ContextRows& c, const Match& settled) {
    const int w = a.width(), h = a.height();
    if (settled.displacement < 8 || settled.overlap_top || settled.incoming_top || settled.fixed.top ||
        settled.fixed.bottom || !settled.panels[0] || !settled.panels[1] || settled.panels[0]->tentative ||
        settled.panels[1]->tentative || a.bounds() != b.bounds() || a.bounds() != c.bounds() ||
        w < 256 || h < 240 || h > ContextKeyCache::max_rows) return {};
    const auto shift = measure(a, b, a.bounds(), nullptr);
    if (!shift || shift->dy <= 0) return {};
    const int left = shift->panels.left, right = w - shift->panels.right;
    const auto fits = [](int x, const PanelGap& gap) { return x >= gap.first && x <= gap.last; };
    if (!left || right == w || !fits(left, *settled.panels[0]) || !fits(right, *settled.panels[1])) return {};
    const auto rail = displacement(a, b, 0, left, 0);
    if (!rail || *rail < 4 || *rail > h / 2 || *rail + 12 >= shift->dy ||
        displacement(a, b, right, w, 0) != rail) return {};
    const auto stable = measure(b, c, b.bounds(), &shift->panels);
    if (!stable || stable->dy != settled.displacement || stable->panels.left != left ||
        stable->panels.right != w - right) return {};
    for (int y = 0; y < h - *rail; ++y) {
        const auto* from = a.row(y + *rail);
        const auto* to = b.row(y);
        if (!std::equal(from, from + left, to) || !std::equal(from + right, from + w, to + right)) return {};
    }
    // Both moves are already verified. Store the completed margins with
    // the first strip so undoing the second never exposes a duplicate.
    ContextTravel result{shift->dy, shift->panels, {}, {}};
    result.header.travel = *rail;
    return result;
}

bool scroll_detail::moving_article_sides(const ContextRows& a, const ContextRows& b, int left, int right, int top,
                                         int dy, int minimum) {
    const int third = (right - left) / 3;
    return displacement(a, b, left, left + third, top, minimum) == dy &&
           displacement(a, b, right - third, right, top, minimum) == dy;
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
    const auto rail = displacement(a, b, 0, w / 6, first);
    if (!rail || *rail < 2 || *rail > first || displacement(a, b, w - w / 6, usable, first) != rail) return {};
    const auto step = displacement(a, b, w * 3 / 8, w * 5 / 8, first);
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
    const auto step = displacement(a, b, left + third, left + 2 * third, top);
    if (!step || (proposed && step != proposed) || *step < 6 || h - top - *step < std::max(48, h / 4)) return {};
    const auto lhs = displacement(a, b, left, left + third, top);
    const auto rhs = displacement(a, b, right - third, right, top);
    if ((lhs && lhs != step) || (rhs && rhs != step) || (!lhs && !rhs)) return {};
    if (!lhs || !rhs) {
        // A code block can leave one third without unique rows. Only in
        // a confirmed crop, require two independent groups in the other
        // third, the window's motion and an exact match of the entire body.
        if (!cropped || !proposed || third < 64) return {};
        const auto group = [&](int start, int end) {
            if (displacement(a, b, start, end, top) != step) return false;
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
        if (!same_directory(a, b, panel, 0) || displacement(a, b, panel.left, panel.right, top) != 0) return {};
    }
    return Match{*step, {}, {PanelGap{left, left}, PanelGap{right, right}}, top, top};
}

// Scrolling can change the selected link in a pinned table of contents.
// Prove the color swap in both directions and require stationary lettering
// outside the two labels. This never establishes a panel or a displacement.
bool scroll_detail::link_highlight_changed(const ContextRows& a, const ContextRows& b, Rect area) {
    if (area.width() < 16 || area.height() < 48 || intersect(a.bounds(), area) != area || a.bounds() != b.bounds())
        return false;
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

std::optional<scroll_detail::ContextTravel> scroll_detail::fixed_panel_travel(
    const ContextView& previous, const ContextRows& incoming, PanelInsets panels) {
    const auto& anchor = previous.image;
    const auto selected = previous.selection;
    const auto move = measure(anchor, incoming, selected, &panels);
    if (!move || move->panels.left != panels.left || move->panels.right != panels.right ||
        std::abs(move->dy) * 2 <= selected.height()) return {};
    const bool down = move->dy > 0;
    const auto& upper = down ? anchor : incoming;
    const auto& lower = down ? incoming : anchor;
    const int distance = std::abs(move->dy);
    Image gap;
    if (distance > selected.height()) {
        gap = Image(anchor.width(), distance - selected.height());
        for (int i = 0; i < gap.height(); ++i) {
            const int y = selected.bottom + i;
            std::copy_n(y < move->seam ? upper.row(y) : lower.row(y - distance), gap.width(), gap.row(i));
        }
    }
    return ContextTravel{move->dy, panels, std::move(gap), {}};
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
        const auto shift = displacement(anchor, incoming, left, right, 0);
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

void ScrollStitcher::remember_sticky_context(Image& capture, const ContextProbe& probe) {
    const auto& band = probe.band;
    const auto alignment = band.source_band();
    if (capture.pixels().size() > 8 * 1024 * 1024) return;
    // A directory can scroll with the page for a while and then stick.
    // Only begin a new observation at an outward edge with no prior rail.
    const auto insets = panels_.insets(width_, position_, position_ + height_);
    if (insets.left || insets.right) return;
    const auto anchor = context_->view(alignment);
    // A fling can cross both the selection and the point where a navigation bar sticks.
    // Once we see that common motion, a crop-only match could erase a directory tail.
    // Wait for the entire article and both settled panels, within the one-frame budget.
    if (position_ == span_.last && !previous_is_reconstructed_ && obscured_.empty() && (!lost_ || !lost_->ambiguous)) {
        bool shared = false;
        const auto full = scroll_detail::sticking_header_match(anchor.image, band, band.bounds(), {}, &shared);
        if (shared && !full) return;
        if (full) {
            const auto crop = anchor.selection;
            const int top = full->overlap_top, rail = full->panels[0]->verified_travel;
            const int visible = crop.bottom - std::max(top, crop.top);
            if (visible < 48 || rail <= 0 || rail > visible) return;
            const auto& motion = probe.motion;
            if (motion.dy != full->displacement || !motion.spans_article || !motion.spans_overlap || !motion.touches_selection)
                return;
            const PanelInsets panels{full->panels[0]->first, band.width() - full->panels[1]->first};
            sticky_context_.emplace(StickyContext{std::move(capture), alignment, *motion.dy, 0, panels, top, rail});
            return;
        }
    }
    const auto candidate = measure(anchor.image, band, anchor.selection, nullptr);
    if (!candidate) {
        if (position_ == span_.last && !previous_is_reconstructed_ && obscured_.empty() && (!lost_ || !lost_->ambiguous)) {
            if (const auto bar = scroll_detail::new_header_above_selection(anchor, band, probe.motion))
                sticky_context_.emplace(StickyContext{std::move(capture), alignment, bar->displacement, 0, {}, bar->overlap_top});
        }
        return;
    }
    if (position_ != (candidate->dy > 0 ? span_.last : span_.first)) return;
    sticky_context_.emplace(StickyContext{std::move(capture), alignment, candidate->dy, candidate->seam, candidate->panels});
}

std::optional<scroll_detail::ContextTravel> ScrollStitcher::join_sticky_context(const ContextRows& last) const {
    const auto alignment = last.source_band();
    if (!sticky_context_ || sticky_context_->alignment != alignment) return {};
    const auto& pending = *sticky_context_;
    const auto first = context_->view(alignment);
    const ContextRows mid(pending.image, alignment);
    if (pending.header) {
        const auto crop = first.selection;
        const auto motion = scroll_detail::measure_motion(mid, last, crop);
        if (!motion.dy || *motion.dy <= 0 || !motion.spans_overlap || !motion.touches_selection) return {};
        if (pending.rail) {
            if (!motion.spans_article) return {};
            const auto settled = scroll_detail::stopped_header_match(mid, last, pending.panels, *motion.dy, true);
            if (!settled || settled->overlap_top != pending.header) return {};
        } else if (!scroll_detail::settled_new_header(mid, last, motion, pending.header, crop.top)) return {};
        const int dy = pending.dy + *motion.dy;
        scroll_detail::ContextTravel result{dy, pending.panels, {}, {}};
        if (exceeds_limit(position_ + dy)) return result; // commit reports the limit before changing the canvas.
        result.header = {pending.header, pending.rail, std::max(0, pending.header - crop.top),
                         std::min(pending.rail, first.image.height() - crop.bottom)};
        result.extension = Image(width_, dy);
        scroll_detail::append_below_header(result.extension, 0, first.image, mid, crop, pending.header, pending.dy);
        scroll_detail::append_below_header(result.extension, pending.dy, mid, last, crop, pending.header, *motion.dy);
        return result;
    }
    const auto next = measure(mid, last, first.selection, &pending.panels);
    if (!next || (next->dy > 0) != (pending.dy > 0)) return {};
    const auto stable_margin = [&](int left, int right) {
        if (right == left) return true;
        // The new columns must already have been a blank gutter in the first
        // selection. Newly seen ink belongs to the confirmed, stationary side.
        const auto& sel = first.selection;
        for (int y = sel.top + 1; y < sel.bottom; ++y)
            if (!std::equal(first.image.row(y) + left, first.image.row(y) + right, first.image.row(sel.top) + left))
                return false;
        return true;
    };
    if (!stable_margin(pending.panels.left, next->panels.left) ||
        !stable_margin(mid.width() - next->panels.right, mid.width() - pending.panels.right)) return {};
    // A narrow selected label may become wider when it is highlighted.
    // Include wider, stationary ink seen outside the selection only if
    // these extra columns were blank in all three selected strips.
    const auto ignored = scroll_detail::label_search_insets(mid, last, first.selection);
    const auto full_width = [&](int known, bool right) {
        const auto sel = first.selection;
        const int width = scroll_detail::stationary_label_extent(mid, last, sel, ignored.top,
                                                                  mid.height() - ignored.bottom, known, right);
        if (width <= known || width > mid.width() * 3 / 8) return known;
        const int left = right ? mid.width() - width : known;
        const int end = right ? mid.width() - known : width;
        for (int y = sel.top; y < sel.bottom; ++y)
            if (!std::equal(first.image.row(y) + left, first.image.row(y) + end, mid.row(sel.top) + left)) return known;
        return width;
    };
    PanelInsets seen{full_width(next->panels.left, false), full_width(next->panels.right, true)};
    if ((seen.left + seen.right) * 2 >= mid.width()) seen = next->panels;
    const int dy = pending.dy + next->dy;
    const bool down = dy > 0;
    const auto& upper = down ? first.image : last;
    const auto& lower = down ? last : first.image;
    const int a = std::abs(down ? pending.dy : next->dy);
    const int first_seam = down ? pending.seam : next->seam;
    const int last_seam = a + (down ? next->seam : pending.seam);
    if (first_seam >= last_seam || exceeds_limit(position_ + dy)) return {};
    // Join only inside the two verified overlaps. Pixels in the selection
    // itself come from the endpoint frames through the ordinary commit path.
    Image gap;
    const int length = std::abs(dy) - first.selection.height();
    if (length > 0) {
        gap = Image(upper.width(), length);
        for (int i = 0; i < length; ++i) {
            const int y = first.selection.bottom + i;
            const auto* source = y < first_seam ? upper.row(y) : y < last_seam ? mid.row(y - a) : lower.row(y - std::abs(dy));
            std::copy_n(source, gap.width(), gap.row(i));
        }
    }
    return scroll_detail::ContextTravel{dy, seen, std::move(gap), {}};
}
} // namespace wsnip
