#include "core/scroll_stitcher.hpp"

#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace wsnip {
namespace {
using scroll_detail::ContextRows;
using scroll_detail::PanelInsets;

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
    return scroll_detail::ContextTravel{dy, next->panels, std::move(gap), {}};
}
} // namespace wsnip
