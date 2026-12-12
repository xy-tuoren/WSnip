#include "core/scroll_stitcher.hpp"

#include <algorithm>
#include <cstdlib>

namespace wsnip {
void ScrollStitcher::reset_context() {
    sticky_context_.reset();
    initial_edge_.reset();
    cancel_edge_push();
    if (!context_ && !undo_context_) return;
    context_.reset();
    undo_context_.reset();
    reached_start_ = {};
    reached_end_ = {};
    ++edge_revision_;
}

std::optional<ScrollStitcher::EdgeMark> ScrollStitcher::edge_mark(ScrollEdge edge) const {
    return edge_mark(edge, 0);
}

std::optional<ScrollStitcher::EdgeMark> ScrollStitcher::edge_mark(ScrollEdge edge, int slack) const {
    const bool start = edge == ScrollEdge::Start;
    const auto& reached = start ? reached_start_ : reached_end_;
    const int retreat = start ? position_ - span_.first : span_.last - position_;
    if (fragment_length() && fragment_->above == start) return {};
    if (!edge_aligned_ || span_.first == span_.last || reached.confirmed || !context_ ||
        context_->moving_rows.empty() || context_->position != position_ || retreat < 0 || retreat > slack) return {};
    return EdgeMark{edge, position_, edge_revision_};
}

bool ScrollStitcher::confirm_edge(EdgeMark mark) {
    return edge_mark(mark.edge) == mark && confirm_current_edge(mark.edge, 0);
}

bool ScrollStitcher::begin_edge_push(ScrollEdge edge) {
    cancel_edge_push();
    if (context_ && !has_scrolled_ && edge_aligned_ && context_->position == 0) {
        edge_push_ = EdgePush{{edge, 0, edge_revision_}, 0, 0};
        return true;
    }
    const auto mark = edge_mark(edge, context_ ? context_->image.height() / 3 : 0);
    if (!mark) return false;
    const bool start = edge == ScrollEdge::Start;
    edge_push_ = EdgePush{*mark, start ? span_.first : span_.last, start ? span_.last : span_.first};
    return true;
}

ScrollStitcher::EdgeCheck ScrollStitcher::check_edge_push() {
    if (!edge_push_) return EdgeCheck::Stale;
    auto& push = *edge_push_;
    const auto edge = push.start.edge;
    const bool start = edge == ScrollEdge::Start;
    const int extent = start ? span_.first : span_.last;
    const int growth = start ? push.extent - extent : extent - push.extent;
    const int travel = start ? push.start.position - extent : extent - push.start.position;
    const int retreat = start ? position_ - extent : extent - position_;
    const int opposite = start ? span_.last : span_.first;
    const int allowance = context_ ? context_->image.height() / 3 : 0;
    const bool began_at_edge = push.start.position == push.extent;
    if (!allowance || opposite != push.opposite_extent || travel > allowance || retreat > allowance ||
        (start ? reached_start_ : reached_end_).confirmed ||
        (began_at_edge && !growth && edge_revision_ != push.start.revision)) {
        cancel_edge_push();
        return EdgeCheck::Stale;
    }
    // An outward push can begin while rereading near an edge. Only trim a
    // rebound from there if it first extends beyond the already captured rows.
    const bool rereading = !began_at_edge && (!growth || retreat > growth);
    if (rereading || (growth && !retreat)) {
        push.settled_revision.reset();
        return EdgeCheck::Waiting;
    }
    if (push.settled_revision != edge_revision_) {
        push.settled_revision = edge_revision_;
        return EdgeCheck::Waiting;
    }
    if (!has_scrolled_) {
        // A still first frame proves no motion by itself. Wait for the first
        // movement away from this edge before admitting any outside pixels.
        initial_edge_ = edge;
        cancel_edge_push();
        return EdgeCheck::Reached;
    }
    const auto& prior = push.return_context ? push.return_context : undo_context_;
    const bool confirmed = confirm_current_edge(edge, retreat, retreat && prior ? &*prior : nullptr);
    cancel_edge_push();
    return confirmed ? EdgeCheck::Reached : EdgeCheck::Stale;
}

bool ScrollStitcher::confirm_current_edge(ScrollEdge edge, int retreat, const scroll_detail::ContextSample* prior) {
    if (!context_ || context_->position != position_) return false;
    const auto& context = *context_;
    const auto selected = context.selection;
    auto rows = context.moving_rows;
    const bool returned = prior && prior->position == position_ && prior->selection == selected &&
        !prior->moving_rows.empty() && prior->image.bounds() == context.image.bounds() &&
        std::equal(context.image.row(selected.top), context.image.row(selected.bottom), prior->image.row(selected.top));
    if (returned) {
        const auto agrees = [&](int y) { return std::equal(context.image.row(y), context.image.row(y) + width_, prior->image.row(y)); };
        if (rows.empty()) rows = selected;
        // Restore only the consecutive rows that agree pixel for pixel in the latest capture.
        if (edge == ScrollEdge::Start) {
            while (rows.top > prior->moving_rows.top && agrees(rows.top - 1)) --rows.top;
        } else {
            while (rows.bottom < prior->moving_rows.bottom && agrees(rows.bottom)) ++rows.bottom;
        }
    }
    if (rows.empty()) return false;
    const auto area = edge == ScrollEdge::Start
        ? Rect{0, rows.top, width_, selected.top}
        : Rect{0, selected.bottom, width_, rows.bottom};
    if (!fits_output(output_length() - retreat + area.height())) return false;
    if (retreat) {
        if (returned && undo_context_) restore_rebound_margin(context, *undo_context_);
        trim_rebound(edge);
    }
    auto& reached = edge == ScrollEdge::Start ? reached_start_ : reached_end_;
    reached.extra = context.image.crop(area);
    if (edge == ScrollEdge::End && !reached.extra.empty()) {
        // A fixed directory is rendered once in the body. The extra tail
        // continues its background instead of repeating its last links.
        for (const auto& fill : panels_.tail_fill(span_.last + height_)) {
            const auto right = fill.x + static_cast<int>(fill.pixels.size());
            if (fill.pixels.empty() || !scroll_detail::visible_panel_background(reached.extra,
                {fill.x, 0, right, reached.extra.height()}, fill.pixels)) continue;
            for (int y = 0; y < reached.extra.height(); ++y)
                std::copy(fill.pixels.begin(), fill.pixels.end(), reached.extra.row(y) + fill.x);
        }
    }
    reached.confirmed = true;
    return true;
}

void ScrollStitcher::restore_rebound_margin(const scroll_detail::ContextSample& settled,
                                            const scroll_detail::ContextSample& shifted) {
    const int shift = settled.position - shifted.position;
    if (!shift || shifted.selection != settled.selection || shifted.image.bounds() != settled.image.bounds()) return;
    const int first = fixed_.top, last = height_ - fixed_.bottom;
    const int top = position_ + std::max(first, first - shift);
    const int bottom = position_ + std::min(last, last - shift);
    const int right_margin = scroll_detail::scrollbar_start(width_);
    const auto upper = strips_.upper_bound(top);
    for (auto it = upper == strips_.begin() ? upper : std::prev(upper); it != strips_.end() && it->first < bottom; ++it) {
        const auto strip_top = it->first;
        auto& strip = it->second;
        for (int y = std::max(top, strip_top); y < std::min(bottom, strip_top + strip.height()); ++y) {
            const int screen_row = y - position_ + settled.selection.top;
            const auto* current = settled.image.row(screen_row);
            const auto* same_document = shifted.image.row(screen_row + shift);
            if (!std::equal(current, current + width_, same_document)) continue;
            const auto* same_screen = shifted.image.row(screen_row);
            auto* stored = strip.row(y - strip_top);
            // A verified detail that moved with the page may have been mistaken for a scrollbar
            // during a partial update. A detail fixed in screen coordinates still stays excluded.
            for (int x = right_margin; x < width_; ++x)
                if (current[x] != same_screen[x]) stored[x] = current[x];
        }
    }
}

void ScrollStitcher::trim_rebound(ScrollEdge edge) {
    const bool start = edge == ScrollEdge::Start;
    if (start) span_.first = position_;
    else span_.last = position_;
    // A whole overshoot strip is never an undo stop. If an append crosses
    // the settled edge, its valid prefix still belongs to that undo step.
    while (!undo_.empty()) {
        auto& saved = undo_.back();
        if (start ? saved.span.first > position_ : saved.span.last < position_) break;
        restore_illustration(saved);
        restore_footer(saved);
        undo_pixel_bytes_ -= saved.retained_bytes;
        undo_.pop_back();
    }
    undo_context_.reset();
    retain_body_span();
}

std::optional<ScrollEdge> ScrollStitcher::reached_edge() const {
    if (!edge_aligned_) return {};
    if (position_ == span_.first && reached_start_.confirmed) return ScrollEdge::Start;
    if (position_ == span_.last && reached_end_.confirmed) return ScrollEdge::End;
    return {};
}
} // namespace wsnip
