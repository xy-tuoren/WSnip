#include "core/scroll_stitcher.hpp"
#include "core/scroll_motion.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace wsnip {
namespace {
using scroll_detail::ContextRows;
using scroll_detail::PanelInsets;
using scroll_detail::column_displacement;
constexpr size_t sidebar_budget = 8 * 1024 * 1024; // Pixels shared by pending directory views and their gap.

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
    auto step = column_displacement(a, b, w * 3 / 8, w * 5 / 8, h / 4);
    if (!step) {
        step = column_displacement(a, b, w * 3 / 8, w * 5 / 8, h / 6);
        if (step && h - std::abs(*step) - h / 4 >= required) return {};
    }
    if (!step || std::abs(*step) < 8) return {};
    const int distance = std::abs(*step);
    const auto& upper = *step > 0 ? a : b;
    const auto& lower = *step > 0 ? b : a;
    // Stay clear of the toolbar unless the surviving overlap is short. Even
    // near the top require a continuous run, never skip conflicting rows.
    int bottom = std::min(h - distance, selected.bottom);
    // A first fling can leave both crops outside the overlap. To establish
    // a new menu, verify even the top quarter of this gap. A known menu
    // can have a stationary toolbar above it, so keep its existing bounds.
    const bool between = !known && distance >= selected.bottom && selected.top + distance >= h;
    const int first_row = near_edge || between ? 0 : (bottom - h / 4 >= required ? h / 4 : h / 6);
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
        const auto motion = column_displacement(a, b, start, end, first_row, 12, known ? 0 : 2);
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

// A banner can leave the selection before a menu sticks. Even without
// a color change the menu may have moved beyond the entire crop. Retain
// this extra content only if the original frame saw it continuously.
bool retain_menu(const scroll_detail::ContextView& first, const ContextRows& mid, const ContextRows& last,
                 int step, scroll_detail::ContextTravel& result) {
    const auto sides = result.panels;
    if (step <= 0 || (sides.left && sides.right) || (!sides.left && !sides.right)) return true;
    const size_t side = sides.left ? 0 : 1;
    const int width = sides.left + sides.right;
    const int left = sides.left ? 0 : mid.width() - width, right = left + width;
    const auto& start = first.image;
    const auto crop = first.selection;
    const auto colors = [&](const ContextRows& view) {
        return scroll_detail::panel_background(view.source, {left, view.top + crop.top, right, view.top + crop.bottom});
    };
    const auto before = colors(start), after = colors(mid);
    int same = 0;
    for (int x = 0; x < width; ++x) same += before[x] == after[x];
    const bool banner = same * 2 < width;
    // Near the bottom a selection can already contain a fixed footer.
    // With the same paper, keep the selected copy when the earlier
    // frame has no room to verify the whole interval below it.
    if (!banner && (step <= crop.height() + 12 || crop.bottom + crop.height() > mid.height())) return true;
    const auto travel = column_displacement(start, mid, left, right, 0);
    if (!banner && (!travel || *travel < crop.height() || crop.bottom + *travel > mid.height())) return true;
    if (!travel || *travel < 4 || *travel + 12 >= step || *travel > crop.bottom ||
        crop.bottom + *travel > mid.height()) return false;
    for (int y = 0; y < mid.height(); ++y) {
        const auto* row = mid.row(y);
        if (!std::equal(row + left, row + right, last.row(y) + left)) return false;
        if (y <= crop.bottom && y + *travel < start.height() &&
            !std::equal(row + left, row + right, start.row(y + *travel) + left)) return false;
    }
    const Rect full{left, mid.top, right, mid.top + mid.height()};
    const auto fill = scroll_detail::panel_background(mid.source, full);
    if (!std::all_of(fill.begin(), fill.end(), [&](uint32_t color) { return color == fill.front(); }) ||
        !scroll_detail::visible_panel_background(mid.source, full, fill)) return false;
    result.background[side] = fill.front();
    result.header.travel = result.header.original_rows = *travel;
    return true;
}

// On the first forward step the menu may still travel with the page.
// Measure the complete span that did not follow it and include only
// symmetric blank padding around the stationary separator.
std::optional<Rect> first_footer(const ContextRows& a, const ContextRows& b, Rect crop, int dy) {
    if (dy <= 0 || dy > crop.height() / 2) return {};
    const int w = a.width();
    int left = w, right = 0;
    for (int y = crop.top; y < a.height(); ++y) {
        const auto* u = a.row(y);
        const auto* v = b.row(y - dy);
        if (std::equal(u, u + w, v)) continue;
        for (int x = 0; x < left; ++x) if (u[x] != v[x]) { left = x; break; }
        for (int x = w - 1; x >= right; --x) if (u[x] != v[x]) { right = x + 1; break; }
        if (right - left > w * 3 / 8) return {};
    }
    if (right - left < w / 16) return {};
    const int inset = std::min(left, w - right);
    if (inset * 6 > right - left) return {};
    return Rect{left - inset, crop.top, right + inset, crop.bottom};
}
} // namespace

// Without a divider, require both outer columns to move by one shorter
// distance and then stop. Only reconnect after the third frame confirms
// the article independently and both full-height margins are unchanged.
// A translucent toolbar can appear as a single directory finishes its
// shorter movement. Require a second advance with the directory stationary.
// Only the pending strip's new bottom rows will enter the canvas. The last
// frame must agree with those rows and the old article, pixel for pixel.
std::optional<scroll_detail::ContextTravel> scroll_detail::stopping_sidebar(
    const Image& anchor, const Image& pending, const Image& current, const Match& settled) {
    const int w = anchor.width(), end = anchor.height() - settled.fixed.bottom;
    const int top = settled.overlap_top, second = settled.displacement;
    const auto& panels = settled.panels;
    if (second < 6 || top < 12 || top > end / 4 || settled.incoming_top != top ||
        settled.fixed.top || end < 240 || end > ContextKeyCache::max_rows || w < 256 ||
        panels[0].has_value() == panels[1].has_value() || pending.bounds() != anchor.bounds() ||
        current.bounds() != anchor.bounds()) return {};
    const bool right = panels[1].has_value();
    const size_t side = right ? 1 : 0;
    const auto& gap = *panels[side];
    if (gap.tentative || gap.first < 1 || gap.last < gap.first || gap.last >= w) return {};
    const int cut = panel_separator(anchor, gap.first, gap.last, top, end).value_or((gap.first + gap.last) / 2);
    const int left = right ? 0 : cut, limit = right ? cut : w;
    const int edge = right ? cut : 0, bound = right ? w : cut;
    if (limit - left < w / 2 || bound - edge < 48) return {};
    if (settled.fixed.bottom) {
        const auto* footer = anchor.row(end);
        const auto* stop = footer + static_cast<size_t>(settled.fixed.bottom) * w;
        if (!std::equal(footer, stop, pending.row(end)) || !std::equal(footer, stop, current.row(end))) return {};
    }
    const Rect body{0, 0, w, end};
    const ContextRows a(anchor, body), b(pending, body), c(current, body);
    // Independent landmarks on both sides of the article rule out a scroll inside one pane.
    const auto first = column_displacement(a, b, left, limit, top);
    if (!first || *first < 8 || *first + second > (end - top) * 2 / 3) return {};
    const int total = *first + second;
    if (!moving_article_sides(a, c, left, limit, top, total) ||
        !moving_article_sides(b, c, left, limit, top, second)) return {};
    const auto rail = column_displacement(a, b, edge, bound, top);
    if (!rail || *rail < 4 || *rail + 8 > *first) return {};
    bool shifted = true;
    for (int y = top; y < end; ++y) {
        if (!std::equal(b.row(y) + edge, b.row(y) + bound, c.row(y) + edge)) return {};
        if (y + second < end && !std::equal(c.row(y) + left, c.row(y) + limit, b.row(y + second) + left)) return {};
        if (y + total < end && !std::equal(c.row(y) + left, c.row(y) + limit, a.row(y + total) + left)) return {};
        if (shifted && y + *rail < end)
            shifted = std::equal(b.row(y) + edge, b.row(y) + bound, a.row(y + *rail) + edge);
    }
    // Both strips are known now. Install the directory on the first so
    // undoing the second cannot expose duplicates. A changed advertisement
    // in the rail must not supply extra pixels below the original copy.
    ContextTravel result{*first, {left, w - limit}, {}, {}};
    result.header.covered = top;
    if (shifted) result.header.travel = *rail;
    return result;
}

// Undo reconstructs article rows, not the toolbar that was covering them.
// Reuse the confirmed directory without retaining another full viewport.
std::optional<scroll_detail::Match> scroll_detail::ScrollPanels::resume_sidebar(
    const Image& restored, const Image& current, int position, Margins fixed, int visible_top) const {
    const int w = restored.width(), end = restored.height() - fixed.bottom;
    if (fixed.top || visible_top < 12 || visible_top > end / 4 || end < 240 || end > ContextKeyCache::max_rows ||
        current.bounds() != restored.bounds()) return {};
    const auto sides = insets(w, position, position + end);
    if ((sides.left > 0) == (sides.right > 0)) return {};
    const auto& panel = panels_[sides.left ? 0 : 1];
    if (!panel.anchor || panel.end < position + end || panel.first > position || panel.document_top) return {};
    const auto& copy = panel.anchor->pixels;
    const int shift = copy.height() - end;
    if (shift < 0 || shift >= end / 2 || panel.anchor->x + copy.width() > w) return {};
    // A narrow solid divider may have been included with the article.
    int top = visible_top;
    while (top - visible_top < 8 && std::all_of(current.row(top), current.row(top) + w,
            [color = current.row(top)[0]](uint32_t pixel) { return pixel == color; })) ++top;
    for (int y = top; y < end; ++y) {
        const auto* row = copy.row(y + shift);
        if (!std::equal(row, row + copy.width(), current.row(y) + panel.anchor->x)) return {};
    }
    const int left = sides.left, right = w - sides.right;
    const Rect body{0, 0, w, end};
    const ContextRows a(restored, body), b(current, body);
    const auto dy = column_displacement(a, b, left, right, top);
    if (!dy || *dy < 6 || *dy > (end - top) * 2 / 3 ||
        !moving_article_sides(a, b, left, right, top, *dy)) return {};
    for (int y = top; y + *dy < end; ++y)
        if (!std::equal(b.row(y) + left, b.row(y) + right, a.row(y + *dy) + left)) return {};
    return Match{*dy, fixed, {}, top, top};
}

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
    const auto rail = column_displacement(a, b, 0, left, 0);
    if (!rail || *rail < 4 || *rail > h / 2 || *rail + 12 >= shift->dy ||
        column_displacement(a, b, right, w, 0) != rail) return {};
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

// A menu may slide while the controls at its bottom never move. The
// separator and everything below it must stay pixel-exact. Independently
// verify the article and the menu content above the separator.
std::optional<scroll_detail::ContextTravel> scroll_detail::ScrollPanels::fixed_menu_footer(
    const ContextView& previous, const ContextRows& incoming, int dy) const {
    const auto& a = previous.image;
    const auto crop = previous.selection;
    const int h = a.height(), w = a.width();
    if (a.bounds() != incoming.bounds() || w < 160 || h < 240 || h > ContextKeyCache::max_rows ||
        crop.height() < 96 || crop.top < h / 2 || h - crop.bottom > h / 8 || !dy || dy < 64 - h || dy > h - 64 ||
        (panels_[0].anchor && panels_[1].anchor)) return {};
    const int distance = std::abs(dy);
    const auto& panel = panels_[panels_[0].anchor ? 0 : 1];
    const auto* stored = panel.anchor.get();
    int left, right;
    std::vector<uint32_t> initial;
    if (stored) {
        if (stored->pixels.height() != crop.height() || panel.document_top || stored->card_top ||
            previous.position < panel.first || previous.position + crop.height() > panel.end) return {};
        left = stored->x;
        right = left + stored->pixels.width();
    } else {
        const auto area = first_footer(a, incoming, crop, dy);
        if (!area) return {};
        left = area->left;
        right = area->right;
        const Rect original = area->offset(0, a.top);
        initial = panel_background(a.source, original);
        if (!visible_panel_background(a.source, original, initial)) return {};
    }
    const int columns = right - left;
    if (columns < w / 16 || columns > w * 3 / 8 || (left && right != w)) return {};
    const auto& fill = stored ? stored->fill : initial;
    const auto same = [&](const uint32_t* u, const uint32_t* v) { return std::equal(u, u + columns, v); };

    // Start at a broad separator with an exposed blank row above it.
    // The controls below must have several distinct nonempty scan lines.
    int divider = 0;
    for (int y = crop.top + crop.height() / 3; y <= crop.bottom - 24; ++y) {
        const auto* row = a.row(y) + left;
        const auto color = row[columns / 2];
        if (color == fill[columns / 2] ||
            std::count(row, row + columns, color) * 4 < columns * 3 ||
            !same(a.row(y - 1) + left, fill.data())) continue;
        divider = y;
        break;
    }
    if (!divider) return {};
    int printed = 0;
    for (int y = divider; y < h; ++y) {
        const auto* row = a.row(y) + left;
        if (!same(row, incoming.row(y) + left)) return {};
        if (y >= crop.bottom) continue;
        if (stored && !same(row, stored->pixels.row(y - crop.top))) return {};
        if (y >= divider + 4 && !same(row, fill.data()) && !same(row, a.row(y - 1) + left)) ++printed;
    }
    if (printed < 6) return {};

    const int body_left = left ? 0 : right, body_right = left ? left : w;
    const auto& upper = dy > 0 ? a : incoming;
    const auto& lower = dy > 0 ? incoming : a;
    if (!moving_article_sides(a, incoming, body_left, body_right, 0, dy)) return {};
    for (int y = 0; y < h - distance; ++y)
        if (!std::equal(upper.row(y + distance) + body_left, upper.row(y + distance) + body_right,
                        lower.row(y) + body_left)) return {};

    const auto menu = [&](const ContextRows& view) {
        return ContextRows(view.source, {0, view.top, w, view.top + divider});
    };
    const auto shift = column_displacement(menu(upper), menu(lower), left, right, 0);
    if (!shift || (!stored && *shift != distance) || *shift < 4 || *shift > distance || *shift > divider / 2) return {};
    // Nothing may disappear behind the footer. Match the entire common
    // menu and require plain paper on every row beyond its final label.
    for (int y = 0; y < divider; ++y) {
        const auto* expected = y + *shift < divider ? upper.row(y + *shift) + left : fill.data();
        if (!same(expected, lower.row(y) + left)) return {};
    }
    ContextTravel result{dy, {body_left, w - body_right}, context_gap(a, incoming, crop, dy, h), {}};
    result.panel_footer = divider - crop.top;
    return result;
}

// Once the directory is anchored, a second fling can cross the entire
// selection. Require the same header and directory boundaries, and a
// second, independent measurement of the exact article displacement.
std::optional<scroll_detail::ContextTravel> ScrollStitcher::past_sidebar(
    const scroll_detail::ContextView& prior, const ContextRows& next, PanelInsets sides) const {
    const int header = panels_.confirmed_header(sides.right != 0);
    if (!header) return {};
    auto crop = prior.selection;
    const auto motion = measure_motion(prior.image, next, crop);
    if (!motion.dy || !motion.spans_article || !motion.spans_overlap || *motion.dy <= crop.height()) return {};
    crop.bottom -= fixed_.bottom;
    const scroll_detail::SidebarMotion known{0, 0, header, fixed_.bottom ? crop.bottom : 0, sides};
    const auto move = sidebar_motion(prior.image, next, prior.selection, &known);
    if (!move || move->article != *motion.dy || move->menu || move->bottom < crop.bottom) return {};
    scroll_detail::ContextTravel travel{move->article, sides, {}, {}};
    if (exceeds_limit(position_ + move->article)) return travel;
    travel.extension = Image(crop.width(), move->article);
    const ContextRows source(prior.image.source,
                             {0, prior.image.top, crop.width(), prior.image.top + move->bottom});
    append_below_header(travel.extension, 0, source, next, crop, move->top, move->article);
    return travel;
}

// A fast first movement can expose the toolbar and carry the directory
// past its resting point. Hold the capture only after verifying that the
// article and the menu independently moved through the same window.
bool ScrollStitcher::retain_sidebar_fling(Image* capture, Rect alignment) {
    if (!previous_ || !lost_ || (capture && !context_) || previous_is_reconstructed_ || fixed_.top ||
        span_.first != span_.last || fragment_ || !floating_overlays_.empty() || !obscured_.empty()) return false;
    const auto& first = capture ? context_->image : previous_->image;
    const auto& last = capture ? *capture : lost_->frame.image;
    if (first.bounds() != last.bounds() || alignment.empty() || intersect(first.bounds(), alignment) != alignment ||
        alignment.width() != width_ || last.pixels().size() > sidebar_budget) return false;
    if (!sidebar_fling_) {
        const auto crop = capture ? context_->view(alignment).selection : alignment;
        const auto motion = scroll_detail::sidebar_motion({first, alignment}, {last, alignment}, crop);
        // A full undo may have restored the original window and footer.
        // Recheck their geometry against the new pair before starting over.
        if (!motion || (fixed_.bottom && fixed_.bottom != crop.bottom - motion->bottom)) return false;
        if (has_scrolled_ && capture) {
            const auto reference = previous_->image.pixels();
            if (!std::equal(reference.begin(), reference.end(), first.row(context_->selection.top))) return false;
        }
        sidebar_fling_.emplace(SidebarFling{*motion, alignment, {}, {}});
    }
    // A whole-view capture is already in lost_. Never duplicate it.
    // A split repaint cannot replace the last verified article/menu pair.
    if (capture && sidebar_fling_->previous.empty()) sidebar_fling_->previous = std::move(*capture);
    return true;
}

std::optional<scroll_detail::ContextTravel> ScrollStitcher::join_sidebar_fling(const ContextRows& next) {
    auto& saved = *sidebar_fling_;
    const auto discard = [&]() -> std::optional<scroll_detail::ContextTravel> {
        sidebar_fling_.reset();
        return {};
    };
    if (!lost_ || saved.alignment != next.source_band() || (!whole_view_ && !context_) ||
        previous_is_reconstructed_ || span_.first != span_.last || fragment_ || fixed_.top) return discard();
    const auto& origin = whole_view_ ? previous_->image : context_->image;
    const auto& last = whole_view_ ? lost_->frame.image : saved.previous;
    if (last.bounds() != next.source.bounds() || origin.bounds() != last.bounds()) return discard();
    const ContextRows initial(origin, saved.alignment), prior(last, saved.alignment);
    const auto area = whole_view_ ? next.bounds() : context_->view(saved.alignment).selection;
    const auto count = static_cast<size_t>(width_) * prior.height();
    if (std::equal(prior.row(0), prior.row(0) + count, next.row(0))) return {};
    const auto& start = saved.first;
    const auto movement = scroll_detail::sidebar_motion(prior, next, area, &start);
    // The cropped path retains an independent verified view. An incomplete
    // read can be ignored until a new displacement proves both regions.
    // Whole-window capture instead reuses lost_, which the next read replaces.
    if (!movement && !whole_view_) return {};
    if (!movement || movement->article >= start.article) return discard();
    const int bottom = start.bottom, top = start.top;
    if (saved.gap.empty()) {
        // The menu must have retreated while the article kept advancing.
        // Reconcile its net travel directly against the original labels.
        const int shift = start.menu + movement->menu;
        if (movement->menu >= 0) return whole_view_ ? discard() : std::nullopt;
        if (shift <= 0) return discard();
        const auto paper = scroll_detail::sidebar_origin(initial, next, start, shift);
        if (!paper) return whole_view_ ? discard() : std::nullopt;
        const int from = bottom - start.article, end = movement->article + top;
        if (from >= end || next.source.pixels().size() + static_cast<size_t>(width_) * (end - from) > sidebar_budget)
            return discard();
        // Only these rows occur in neither of the other unobscured
        // views. The previous capture is released after this step.
        saved.gap = prior.crop({0, from, width_, end});
        saved.previous = {};
        saved.distance = start.article + movement->article;
        saved.shift = shift;
        saved.paper = *paper;
        return {};
    }
    // Wait for a third independent article displacement. Only now is
    // there evidence that the directory has actually stopped.
    if (movement->menu) return discard();
    const int distance = saved.distance + movement->article;
    scroll_detail::ContextTravel result{distance, start.panels, {}, {}};
    if (exceeds_limit(position_ + distance)) return result;
    const int stop = std::min(area.bottom, bottom);
    const int leading = std::max(area.top, top);
    const int original = std::min(saved.shift, bottom - stop);
    if (stop - area.top + original < saved.shift && area.bottom <= bottom) return discard();
    result.header = {top, saved.shift, leading - area.top, original};
    result.background[start.panels.right ? 1 : 0] = saved.paper;
    result.extension = Image(width_, distance);
    const int seam = saved.distance + std::min(bottom, leading + movement->article);
    for (int i = 0; i < distance; ++i) {
        const int y = stop + i;
        const auto* row = y < bottom ? initial.row(y)
                        : y < saved.distance + top ? saved.gap.row(y - bottom)
                        : y < seam ? prior.row(y - saved.distance)
                        : next.row(y - distance);
        std::copy_n(row, width_, result.extension.row(i));
    }
    if (area.bottom > bottom) {
        configure_margins({0, area.bottom - bottom});
        if (!whole_view_) footer_rule_ = fixed_.bottom;
    }
    lost_.reset();
    return result;
}

void ScrollStitcher::remember_sticky_context(Image& capture, const ContextProbe& probe) {
    const auto& band = probe.band;
    const auto alignment = band.source_band();
    if (capture.pixels().size() > sidebar_budget) return;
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
    scroll_detail::ContextTravel result{dy, seen, {}, {}};
    if (!previous_is_reconstructed_ && !retain_menu(first, mid, last, pending.dy, result)) return {};
    // Join only inside the two verified overlaps. Pixels in the selection
    // itself come from the endpoint frames through the ordinary commit path.
    auto& gap = result.gap;
    const int length = std::abs(dy) - first.selection.height();
    if (length > 0) {
        gap = Image(upper.width(), length);
        for (int i = 0; i < length; ++i) {
            const int y = first.selection.bottom + i;
            const auto* source = y < first_seam ? upper.row(y) : y < last_seam ? mid.row(y - a) : lower.row(y - std::abs(dy));
            std::copy_n(source, gap.width(), gap.row(i));
        }
    }
    return result;
}
} // namespace wsnip
