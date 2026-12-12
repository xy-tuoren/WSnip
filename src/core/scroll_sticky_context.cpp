#include "core/scroll_stitcher.hpp"
#include "core/scroll_motion.hpp"

#include <cstdlib>
#include <cstring>
#include <unordered_map>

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

bool same_directory(const ContextRows& a, const ContextRows& b, Rect area, int shift) {
    Rect changed{};
    for (int y = area.top; y < area.bottom; ++y) {
        const auto* old = a.row(y + shift);
        const auto* now = b.row(y);
        const auto pair = std::mismatch(old + area.left, old + area.right, now + area.left);
        if (pair.first == old + area.right) continue;
        int end = area.right;
        while (old[end - 1] == now[end - 1]) --end;
        changed = unite(changed, {static_cast<int>(pair.first - old), y, end, y + 1});
        if (changed.height() > area.height() / 6) return false;
    }
    return changed.empty() || (changed.bottom < area.bottom && same_label(a, b, changed, shift));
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
    const int third = (right - left) / 3;
    if (displacement(a, b, left, left + third, first_row, 8) != step ||
        displacement(a, b, right - third, right, first_row, 8) != step) return {};
    return Shift{*step, distance + (top + bottom) / 2, {left, w - right}};
}
} // namespace

// Midway through a scroll the top bar and both directories can stop as
// one unit. Establish their common displacement separately from the article.
// This verifies an overlap. A subsequent frame still has to confirm each
// directory before its pixels can be removed from the extended strip.
std::optional<scroll_detail::Match> scroll_detail::sticking_header_match(
    const ContextRows& a, const ContextRows& b, Rect selected, std::optional<int> rejected) {
    const int w = a.width(), h = a.height();
    if (a.bounds() != b.bounds() || w < 256 || h < 240 || h > ContextKeyCache::max_rows) return {};
    const int usable = scrollbar_start(w);
    const int first = h / 4;
    const auto rail = displacement(a, b, 0, w / 6, first);
    if (!rail || *rail < 2 || *rail > first || displacement(a, b, w - w / 6, usable, first) != rail) return {};
    const auto step = displacement(a, b, w * 3 / 8, w * 5 / 8, first);
    if (!step || *step <= *rail + 3 || *step > h / 2) return {};
    // The selection may have tracked the directories. Never override a
    // third displacement or a disputed article position.
    if (rejected && rejected != rail) return {};

    int top = 0;
    for (int y = 0; y < first; ++y) {
        const auto* row = b.row(y);
        if (!std::equal(row, row + usable, a.row(y + *rail))) break;
        if (y < 8 || !std::all_of(row, row + usable, [=](auto pixel) { return pixel == row[0]; })) continue;
        const auto* below = b.row(y + 1);
        const int changed = static_cast<int>(std::count_if(below, below + usable,
            [=](auto pixel) { return contrast(pixel, row[0]) > 24; }));
        if (changed * 4 >= usable * 3) top = y + 1;
    }
    if (!top) return {};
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
    const int third = (right - left) / 3;
    if (displacement(a, b, left, left + third, top) != step ||
        displacement(a, b, right - third, right, top) != step) return {};
    const int incoming = std::max(0, top - selected.top);
    if (selected != a.bounds()) {
        const Rect overlap{left, selected.top + incoming + *step, right, selected.bottom};
        if (!distinct_moving_rows(a, b, overlap, *step)) return {};
    }
    const PanelGaps panels{PanelGap{left, left, true, *rail}, PanelGap{right, right, true, *rail}};
    return Match{*step, {}, panels, incoming, incoming};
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

void ScrollStitcher::remember_sticky_context(Image& capture, const ContextRows& band) {
    const auto alignment = band.source_band();
    if (capture.pixels().size() > 8 * 1024 * 1024) return;
    // A directory can scroll with the page for a while and then stick.
    // Only begin a new observation at an outward edge with no prior rail.
    const auto insets = panels_.insets(width_, position_, position_ + height_);
    if (insets.left || insets.right) return;
    const auto anchor = context_->view(alignment);
    const auto candidate = measure(anchor.image, band, anchor.selection, nullptr);
    if (!candidate || position_ != (candidate->dy > 0 ? span_.last : span_.first)) return;
    sticky_context_.emplace(StickyContext{std::move(capture), alignment, candidate->dy, candidate->seam, candidate->panels});
}

std::optional<scroll_detail::ContextTravel> ScrollStitcher::join_sticky_context(const ContextRows& last) const {
    const auto alignment = last.source_band();
    if (!sticky_context_ || sticky_context_->alignment != alignment) return {};
    const auto& pending = *sticky_context_;
    const auto first = context_->view(alignment);
    const ContextRows mid(pending.image, alignment);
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
