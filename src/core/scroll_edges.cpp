#include "core/scroll_stitcher.hpp"

#include <algorithm>
#include <bit>
#include <cstdlib>

namespace wsnip {
void ScrollStitcher::reset_context() {
    corner_notice_ = {};
    removed_view_.reset();
    scrollbar_edge_.reset();
    sticky_context_.reset();
    sidebar_fling_.reset();
    initial_edge_.reset();
    cancel_edge_push();
    if (!whole_view_ && !context_ && !undo_context_) return;
    whole_view_ = false;
    context_.reset();
    undo_context_.reset();
    reached_start_ = {};
    reached_end_ = {};
    ++edge_revision_;
}

ScrollStep ScrollStitcher::ingest_view(Image pixels, bool whole) {
    if (!whole || !whole_view_) reset_context();
    whole_view_ = whole;
    if (axis_ == ScrollAxis::Horizontal) pixels = transpose(pixels);
    const int old_position = position_;
    const bool at_edge = position_ == span_.first || position_ == span_.last;
    const bool changed = whole && edge_aligned_ && previous_ && has_scrolled_ && (edge_push_ || at_edge) &&
        previous_->image.bounds() == pixels.bounds() && scroll_detail::context_body_changed(
            previous_->image, pixels, {0, fixed_.top, width_, height_ - fixed_.bottom});
    const auto step = [&] {
        if (whole && sidebar_fling_) {
            if (auto travel = join_sidebar_fling(pixels))
                return commit(Frame(std::move(pixels)), position_ + travel->dy, nullptr, &*travel);
        }
        return ingest_selection(std::move(pixels));
    }();
    if (whole && step == ScrollStep::LostOverlap && lost_)
        retain_sidebar_fling(nullptr, lost_->frame.image.bounds());
    note_edge_alignment(step);
    if (changed && position_ == old_position && edge_aligned_) {
        ++edge_revision_;
        cancel_edge_push();
    }
    return step;
}

int ScrollStitcher::edge_allowance() const {
    return (context_ ? context_->image.height() : whole_view_ ? height_ : 0) / 3;
}

std::optional<ScrollStitcher::EdgeMark> ScrollStitcher::edge_mark(ScrollEdge edge) const {
    return edge_mark(edge, 0);
}

std::optional<ScrollStitcher::EdgeMark> ScrollStitcher::edge_mark(ScrollEdge edge, int slack) const {
    const bool start = edge == ScrollEdge::Start;
    const auto& reached = start ? reached_start_ : reached_end_;
    const int retreat = start ? position_ - span_.first : span_.last - position_;
    if (fragment_length(start)) return {};
    if (!edge_aligned_ || span_.first == span_.last || reached.confirmed || retreat < 0 || retreat > slack) return {};
    if (whole_view_) {
        if (!previous_ || previous_is_reconstructed_) return {};
    } else if (!context_ || context_->moving_rows.empty() || context_->position != position_) return {};
    return EdgeMark{edge, position_, edge_revision_};
}

bool ScrollStitcher::confirm_edge(EdgeMark mark) {
    return edge_mark(mark.edge) == mark && confirm_current_edge(mark.edge, 0);
}

void ScrollStitcher::cancel_edge_push() {
    if (!edge_push_) return;
    if (edge_push_->visual) scrollbar_edge_.reset();
    edge_push_.reset();
    limit_undo();
}

bool ScrollStitcher::renew_edge_push(ScrollEdge edge) {
    if (!whole_view_ || !edge_push_ || edge_push_->visual || edge_push_->start.edge != edge || !edge_mark(edge))
        return begin_edge_push(edge);
    // A second detent can arrive while the application holds a stretched
    // frame. Remember only actual edge positions from this same burst,
    // never additional screenshots, and keep the normal travel bound.
    auto previous = std::move(edge_push_->prior_extents);
    if (edge_push_->start.position == edge_push_->extent && position_ != edge_push_->extent)
        previous.push_back(edge_push_->extent);
    const auto allowance = edge_allowance();
    std::erase_if(previous, [&](int pos) { return std::abs(pos - position_) > allowance; });
    // Keep pre-gesture undo history until we accept or cancel this push.
    edge_push_.reset();
    if (!begin_edge_push(edge)) {
        limit_undo();
        return false;
    }
    edge_push_->prior_extents = std::move(previous);
    return true;
}

bool ScrollStitcher::begin_edge_push(ScrollEdge edge) {
    cancel_edge_push();
    if (context_ && !has_scrolled_ && edge_aligned_ && context_->position == 0) {
        edge_push_ = EdgePush{{edge, 0, edge_revision_}, 0, 0};
        return true;
    }
    const auto mark = edge_mark(edge, edge_allowance());
    if (!mark) return false;
    const bool start = edge == ScrollEdge::Start;
    edge_push_ = EdgePush{*mark, start ? span_.first : span_.last, start ? span_.last : span_.first};
    if (whole_view_) {
        auto& push = *edge_push_;
        push.fixed = fixed_;
        push.rows.resize(height_);
        for (int y = fixed_.top; y < height_ - fixed_.bottom; ++y)
            for (int i = 0; i < scroll_detail::bands; ++i) push.rows[y][i] = previous_->rows[y][i].hash;
    }
    return true;
}

// Recheck the same document rows after a stretch. An animated section can
// have returned to the same coordinate without returning to the same page.
bool ScrollStitcher::push_body_changed() const {
    const auto& push = *edge_push_;
    if (push.rows.empty()) return false;
    const int shift = position_ - push.start.position;
    const int first = std::max(fixed_.top, push.fixed.top - shift);
    const int end = height_ - std::max(fixed_.bottom, push.fixed.bottom + shift);
    const int threshold = std::max(48, (end - first) / 8);
    const auto sides = panels_.insets(width_, position_ + first, position_ + end);
    const auto article = scroll_detail::document_bands(width_, sides);
    if (!article || end <= first) return true;
    const int minimum = std::max(1, (std::popcount(article) + 3) / 4);
    int changed = 0;
    for (int y = first; y < end; ++y) {
        int count = 0;
        for (int i = 0; i < scroll_detail::bands; ++i)
            count += (article & (1u << i)) && push.rows[y + shift][i] != previous_->rows[y][i].hash;
        if (count >= minimum && ++changed >= threshold) return true;
    }
    return false;
}

// A fully returned viewport can be the first stability observation. A
// partial retreat, or an ordinary reversal inside the page, cannot.
bool ScrollStitcher::edge_return_pending() const {
    if (!edge_aligned_ || !edge_push_ || edge_push_->visual) return false;
    const auto& push = *edge_push_;
    if (push.settled_revision == edge_revision_) return false;
    if (std::ranges::find(push.prior_extents, position_) != push.prior_extents.end()) return true;
    if (push.start.position != push.extent || position_ != push.extent) return false;
    return push.start.edge == ScrollEdge::Start ? span_.first < push.extent : span_.last > push.extent;
}

ScrollStitcher::EdgeCheck ScrollStitcher::check_edge_push() {
    if (!edge_push_) return EdgeCheck::Stale;
    if (!edge_aligned_) {
        cancel_edge_push();
        return EdgeCheck::Stale;
    }
    auto& push = *edge_push_;
    const auto edge = push.start.edge;
    const bool start = edge == ScrollEdge::Start;
    const int extent = start ? span_.first : span_.last;
    const int growth = start ? push.extent - extent : extent - push.extent;
    const int travel = start ? push.start.position - extent : extent - push.start.position;
    const int retreat = start ? position_ - extent : extent - position_;
    const int opposite = start ? span_.last : span_.first;
    const int allowance = edge_allowance();
    const bool began_at_edge = push.start.position == push.extent;
    const bool past_mark = began_at_edge && retreat > growth;
    const bool earlier = past_mark && std::ranges::find(push.prior_extents, position_) != push.prior_extents.end();
    // While the viewport is moving back past a provisional mark, one
    // observation between marks cannot establish a new end or a reversal.
    if (past_mark && !earlier && retreat <= allowance && opposite == push.opposite_extent &&
        push.settled_revision != edge_revision_ && std::ranges::any_of(push.prior_extents, [&](int prior) {
            return start ? position_ < prior : position_ > prior;
        })) {
        push.settled_revision = edge_revision_;
        return EdgeCheck::Waiting;
    }
    // A real reversal can pass the pre-gesture edge. Trimming there
    // would discard article rows confirmed before this input began.
    if (!allowance || opposite != push.opposite_extent || travel > allowance || retreat > allowance ||
        (growth && retreat > growth && !earlier) ||
        (start ? reached_start_ : reached_end_).confirmed ||
        (began_at_edge && !growth && !earlier && edge_revision_ != push.start.revision)) {
        cancel_edge_push();
        return EdgeCheck::Stale;
    }
    // An outward push can begin while rereading near an edge. Only trim a
    // rebound from there if it first extends beyond the already captured rows.
    const bool rereading = !began_at_edge && !growth;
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
    const bool confirmed = (!push.visual || visual_rebound_matches()) && !push_body_changed() &&
        confirm_current_edge(edge, retreat, retreat && prior ? &*prior : nullptr);
    cancel_edge_push();
    return confirmed ? EdgeCheck::Reached : EdgeCheck::Stale;
}

bool ScrollStitcher::confirm_current_edge(ScrollEdge edge, int retreat, const scroll_detail::ContextSample* prior) {
    if (whole_view_) {
        if (retreat) trim_rebound(edge);
        (edge == ScrollEdge::Start ? reached_start_ : reached_end_).confirmed = true;
        return true;
    }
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
        if (returned && undo_context_ && undo_context_->selection == selected &&
            undo_context_->image.bounds() == context.image.bounds())
            restore_rebound_margin(context.image, undo_context_->image, selected.top, position_, position_ - undo_context_->position);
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

void ScrollStitcher::restore_rebound_margin(const Image& settled, const Image& shifted, int first_row,
                                            int offset, int shift) {
    if (!shift) return;
    const int first = fixed_.top, last = height_ - fixed_.bottom;
    const int top = offset + std::max(first, first - shift);
    const int bottom = offset + std::min(last, last - shift);
    const int right_margin = scroll_detail::scrollbar_start(width_);
    const auto upper = strips_.upper_bound(top);
    for (auto it = upper == strips_.begin() ? upper : std::prev(upper); it != strips_.end() && it->first < bottom; ++it) {
        const auto strip_top = it->first;
        auto& strip = it->second;
        for (int y = std::max(top, strip_top); y < std::min(bottom, strip_top + strip.height()); ++y) {
            const int screen_row = y - offset + first_row;
            const auto* current = settled.row(screen_row);
            const auto* same_document = shifted.row(screen_row + shift);
            if (!std::equal(current, current + width_, same_document)) continue;
            const auto* same_screen = shifted.row(screen_row);
            auto* stored = strip.row(y - strip_top);
            // A verified detail that moved with the page may have been mistaken for a scrollbar
            // during a partial update. A detail fixed in screen coordinates still stays excluded.
            for (int x = right_margin; x < width_; ++x)
                if (current[x] != same_screen[x]) stored[x] = current[x];
        }
    }
}

void ScrollStitcher::trim_rebound(ScrollEdge edge) {
    scrollbar_edge_.reset();
    const bool start = edge == ScrollEdge::Start;
    if (start) span_.first = position_;
    else span_.last = position_;
    // A whole overshoot strip is never an undo stop. If an append crosses
    // the settled edge, its valid prefix still belongs to that undo step.
    while (!undo_.empty()) {
        auto& saved = undo_.back();
        if (start ? saved.span.first > position_ : saved.span.last < position_) break;
        restore_illustration(saved);
        restore_bars(saved);
        panels_.restore(std::move(saved.panels));
        last_extension_ = saved.edge;
        undo_pixel_bytes_ -= saved.retained_bytes;
        undo_.pop_back();
    }
    undo_context_.reset();
    retain_body_span();
    settle_rebound_bar(edge);
}

std::optional<ScrollEdge> ScrollStitcher::reached_edge() const {
    if (!edge_aligned_) return {};
    if (position_ == span_.first && reached_start_.confirmed) return ScrollEdge::Start;
    if (position_ == span_.last && reached_end_.confirmed) return ScrollEdge::End;
    return {};
}
} // namespace wsnip
