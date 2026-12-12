#include "core/scroll_stitcher.hpp"

#include "core/scroll_gutters.hpp"
#include "core/scroll_overlays.hpp"

#include <cmath>
#include <cstring>

namespace wsnip {
namespace {
int signed_estimate(int previous, int next) {
    const int direction = next > 0 ? 1 : -1;
    const int speed = std::abs(next);
    const auto estimated = previous * direction > 0 && std::abs(previous) * 2 >= speed
        ? std::sqrt(static_cast<double>(std::abs(previous)) * speed) : 1.2 * speed;
    return direction * static_cast<int>(std::lround(estimated));
}

bool equal_rows(const uint32_t* a, const uint32_t* b, int count) {
    return std::memcmp(a, b, static_cast<size_t>(count) * sizeof(uint32_t)) == 0;
}

void include_overlay(std::vector<Rect>& overlays, Rect area) {
    if (area.empty()) return;
    for (auto it = overlays.begin(); it != overlays.end();) {
        if (intersect(*it, area).empty()) { ++it; continue; }
        area = unite(*it, area);
        it = overlays.erase(it);
    }
    if (overlays.size() < 8) overlays.push_back(area);
}

// Where both frames expose the row, check the exact source before modifying it.
bool visible_pixels_agree(const uint32_t* a, const uint32_t* b, int left, int right,
                          int y, std::span<const Rect> hidden) {
    while (left < right) {
        int next = right, blocked_until = left;
        for (const auto area : hidden) {
            if (y < area.top || y >= area.bottom || area.right <= left) continue;
            if (area.left <= left) blocked_until = std::max(blocked_until, area.right);
            else next = std::min(next, area.left);
        }
        if (blocked_until > left) { left = blocked_until; continue; }
        if (!equal_rows(a + left, b + left, next - left)) return false;
        left = next;
    }
    return true;
}
} // namespace

Image transpose(const Image& pixels) {
    Image result(pixels.height(), pixels.width());
    if (result.empty()) return result;
    constexpr int tile = 32;
    for (int top = 0; top < pixels.height(); top += tile) {
        for (int left = 0; left < pixels.width(); left += tile) {
            for (int x = left; x < std::min(pixels.width(), left + tile); ++x) {
                auto target = result.row(x);
                for (int y = top; y < std::min(pixels.height(), top + tile); ++y) target[y] = pixels.row(y)[x];
            }
        }
    }
    return result;
}

ScrollStitcher::ScrollStitcher(ScrollAxis axis, int max_length, uint64_t max_pixels)
    : axis_(axis), max_length_(std::max(48, max_length)), max_pixels_(std::min(max_pixels, Image::max_pixels)) {}

void ScrollStitcher::configure_margins(Margins fixed) {
    if (span_.first != span_.last) return;
    header_ = previous_->image.crop({0, 0, width_, fixed.top});
    footer_ = previous_->image.crop({0, height_ - fixed.bottom, width_, height_});
    auto body = previous_->image.crop({0, fixed.top, width_, height_ - fixed.bottom});
    strips_.clear();
    strips_.emplace(fixed.top, std::move(body));
    fixed_ = fixed;
}

ScrollStep ScrollStitcher::ingest(Image pixels) {
    reset_context();
    if (axis_ == ScrollAxis::Horizontal) pixels = transpose(pixels);
    const auto step = ingest_selection(std::move(pixels));
    note_edge_alignment(step);
    return step;
}

ScrollStep ScrollStitcher::ingest_capture(Image capture, Rect selected) {
    if (selected.empty() || intersect(capture.bounds(), selected) != selected) {
        reset_context();
        note_edge_alignment(ScrollStep::LostOverlap);
        return ScrollStep::LostOverlap;
    }
    if (selected == capture.bounds()) return ingest(std::move(capture));
    const auto band = scroll_axes(selected, axis_);
    if (band.left || band.right != scroll_axes(capture.bounds(), axis_).right)
        return ingest(capture.crop(selected));
    // Context matching, edge checks and undo all operate in row coordinates.
    if (axis_ == ScrollAxis::Horizontal) capture = transpose(capture);
    selected = band;
    auto pixels = capture.crop(selected);
    if (context_ && (context_->selection != selected || context_->image.bounds() != capture.bounds())) reset_context();
    const bool same_geometry = context_ && context_->position == position_;
    const auto prior_position = position_;
    const bool prior_aligned = edge_aligned_;
    const bool can_verify_context = same_geometry && !fixed_.top && !fixed_.bottom && floating_overlays_.empty();
    const bool same_selection = can_verify_context &&
        equal_rows(context_->image.row(selected.top), pixels.row(0), selected.width() * selected.height());
    std::optional<scroll_detail::ContextTravel> travel;
    if (can_verify_context && !same_selection) {
        if (const auto insets = panels_.context_insets(context_->image, selected, position_)) {
            bool unresolved = false;
            if (!insets->left && !insets->right)
                travel = scroll_detail::tiled_gutter_travel(*context_, capture, unresolved);
            if (unresolved) {
                note_edge_alignment(ScrollStep::LostOverlap);
                return ScrollStep::LostOverlap;
            }
            if (!travel) travel = scroll_detail::context_travel(*context_, capture, *insets, span_.first == span_.last);
        }
    }
    const auto step = [&] {
        if (!travel) return ingest_selection(std::move(pixels), same_geometry ? &capture : nullptr);
        Frame current(std::move(pixels));
        if (fragment_length()) {
            if (const auto connected = bridge_fragment(current)) return *connected;
        }
        return commit(std::move(current), position_ + travel->dy, nullptr, &*travel, &capture);
    }();
    note_edge_alignment(step);
    // On the first wheel, rows outside the selection may repaint first. Keep
    // the starting context until the selected rows confirm an actual move.
    if (same_selection && !has_scrolled_ && (step == ScrollStep::Unchanged || step == ScrollStep::Revisited)) return step;
    if (step != ScrollStep::LostOverlap && step != ScrollStep::Limit) {
        if (travel) lost_.reset();
        const auto gutters = travel ? travel->gutters : same_geometry && step == ScrollStep::Unchanged
            ? context_->gutters : scroll_detail::PanelInsets{};
        std::shared_ptr<const scroll_detail::GutterSeed> seed;
        if (same_geometry && (gutters.left || gutters.right)) {
            seed = context_->seed;
            if (!seed && !context_->position) seed = scroll_detail::remember_gutter_seed(*context_, gutters);
        }
        Rect moving_rows, edge_body;
        if (same_geometry) {
            if (position_ == prior_position && !context_->moving_rows.empty()) {
                edge_body = context_->edge_body;
                if ((edge_push_ || position_ == span_.first || position_ == span_.last) &&
                    scroll_detail::context_body_changed(context_->image, capture, edge_body)) {
                    ++edge_revision_;
                    cancel_edge_push();
                }
                // The strip can stay put while a menu or a loading indicator changes
                // the pixels outside it. Keep only the extension still visible.
                moving_rows = selected;
                const auto unchanged = [&](int y) { return equal_rows(context_->image.row(y), capture.row(y), width_); };
                while (moving_rows.top > context_->moving_rows.top && unchanged(moving_rows.top - 1)) --moving_rows.top;
                while (moving_rows.bottom < context_->moving_rows.bottom && unchanged(moving_rows.bottom)) ++moving_rows.bottom;
            } else if (position_ != prior_position && (prior_aligned || travel) && floating_overlays_.empty()) {
                const auto panels = panels_.repair_insets(width_, position_ + fixed_.top, position_ + height_ - fixed_.bottom);
                const scroll_detail::PanelInsets excluded{std::max(panels.left, gutters.left), std::max(panels.right, gutters.right)};
                moving_rows = scroll_detail::moving_context_rows(*context_, capture, position_ - prior_position, excluded);
                if (!moving_rows.empty()) {
                    edge_body = {excluded.left, moving_rows.top, width_ - excluded.right, moving_rows.bottom};
                }
            }
        }
        if (step == ScrollStep::Extended) {
            // The next overshoot strip would replace the undo viewport at the original edge.
            // Keep it until this gesture settles so a clean return can verify the same rows.
            if (edge_push_ && !edge_push_->return_context && undo_context_ && undo_context_->position == edge_push_->extent)
                edge_push_->return_context = std::move(undo_context_);
            undo_context_ = std::move(context_);
        }
        context_ = scroll_detail::ContextSample{std::move(capture), selected, position_, gutters, std::move(seed), moving_rows, edge_body};
        if (travel && travel->original_phase) scroll_detail::refresh_gutter_seed(*context_);
    }
    return step;
}

ScrollStep ScrollStitcher::ingest_selection(Image pixels, const Image* capture) {
    if (pixels.empty()) return ScrollStep::LostOverlap;
    if (pixels.width() < 32 || pixels.height() < 48 || pixels.height() > max_length_ || pixels.pixels().size() > max_pixels_)
        return ScrollStep::Limit;
    if (!previous_) {
        width_ = pixels.width();
        height_ = pixels.height();
        previous_.emplace(std::move(pixels));
        strips_.emplace(0, previous_->image);
        remember_strip(0, 0, height_);
        return ScrollStep::Started;
    }
    if (pixels.width() != width_ || pixels.height() != height_) return ScrollStep::LostOverlap;
    if (equal_rows(pixels.pixels().data(), previous_->image.pixels().data(), width_ * height_)) {
        previous_is_reconstructed_ = false;
        if (lost_) { lost_.reset(); return ScrollStep::Revisited; }
        return ScrollStep::Unchanged;
    }
    // A caret in a verified fixed bar can be the only changed column. The
    // document still identifies this viewport even if that column is blank.
    if (edge_aligned_ && !previous_is_reconstructed_ && (fixed_.top || fixed_.bottom)) {
        const int end = height_ - fixed_.bottom;
        if (equal_rows(pixels.row(fixed_.top), previous_->image.row(fixed_.top), width_ * (end - fixed_.top))) {
            int textured_rows = 0;
            for (int y = fixed_.top; y < end; ++y) {
                const auto& row = previous_->rows[y];
                const bool textured = std::any_of(row.begin(), row.end(), [](const auto& band) { return band.range >= 20; });
                if (textured && ++textured_rows == 4) return ScrollStep::Unchanged;
            }
        }
    }
    // The selection can be unchanged while the pixels needed to verify it reappear outside it.
    if ((!capture || fragment_) && lost_ && equal_rows(pixels.pixels().data(), lost_->frame.image.pixels().data(), width_ * height_))
        return ScrollStep::LostOverlap;

    Frame current(std::move(pixels));
    const bool initial_span = span_.first == span_.last;
    const auto insets = panels_.insets(width_, position_ + fixed_.top, position_ + height_ - fixed_.bottom);
    const auto next = scroll_detail::match(*previous_, current, fixed_, motion_, initial_span, insets, floating_overlays_);
    bool conflicting = false;
    if (capture && floating_overlays_.empty() && !insets.left && !insets.right &&
        (!next || (next->displacement && !next->panels[0] && !next->panels[1]))) {
        auto fixed = fixed_;
        if (initial_span) fixed = next ? next->fixed : scroll_detail::stationary_margins(*previous_, current);
        const auto proposed = next ? std::optional{next->displacement} : std::nullopt;
        if (auto verified = scroll_detail::context_bar_travel(*context_, *capture, fixed, initial_span, proposed, conflicting)) {
            const int offset = position_ + verified->travel.dy;
            if (exceeds_limit(offset)) return ScrollStep::Limit;
            if (initial_span) configure_margins(verified->fixed);
            lost_.reset();
            return commit(std::move(current), offset, nullptr, &verified->travel);
        }
        if (proposed && (initial_span || (!fixed.top && !fixed.bottom)))
            conflicting |= scroll_detail::context_rejects_step(*context_, *capture, *proposed,
                                                              undo_context_ ? &*undo_context_ : nullptr, lost_.has_value());
    }
    if (fragment_length() && !conflicting) {
        if (const auto connected = bridge_fragment(current)) return *connected;
    }
    if (next && !conflicting) {
        if (next->stationary_page && floating_overlays_.empty()) {
            const bool recovered = lost_.has_value();
            lost_.reset();
            return recovered ? ScrollStep::Revisited : ScrollStep::Unchanged;
        }
        if (initial_span && next->displacement && (next->fixed.top || next->fixed.bottom)) configure_margins(next->fixed);
        const auto offset = position_ + next->displacement;
        lost_.reset();
        return commit(std::move(current), offset, &*next, nullptr, capture);
    }
    const auto known = find_revisit(current);
    if (known.offset) {
        lost_.reset();
        panels_.clear_candidates();
        const auto step = commit(std::move(current), *known.offset);
        // The distance to a history match says nothing about the next wheel step.
        motion_ = 0;
        return step;
    }
    bool advanced = false;
    if (!conflicting && !known.unresolved && lost_ && !lost_->ambiguous) {
        const auto stable = scroll_detail::match(lost_->frame, current, fixed_, motion_, false);
        if (stable && stable->overlap_top <= fixed_.top && std::abs(stable->displacement) >= 6) {
            const int prediction = signed_estimate(motion_, stable->displacement);
            const bool continuing = stable->displacement > 0 ? motion_ > 0 && position_ == span_.last
                                                             : motion_ < 0 && position_ == span_.first;
            const auto blank = !fragment_ ? scroll_detail::infer_blank_displacement(
                *previous_, lost_->frame, fixed_, prediction, insets, continuing) : std::nullopt;
            if (blank) {
                const int gap_offset = position_ + *blank;
                const int final_offset = gap_offset + stable->displacement;
                if (exceeds_limit(final_offset)) return ScrollStep::Limit;
                auto gap = std::move(lost_->frame);
                lost_.reset();
                const auto first = commit(std::move(gap), gap_offset);
                if (first == ScrollStep::Limit || first == ScrollStep::LostOverlap) return first;
                const auto second = commit(std::move(current), final_offset, &*stable);
                return second == ScrollStep::Revisited && first == ScrollStep::Extended ? first : second;
            }
            if (continuing && !insets.left && !insets.right && !stable->stationary_page && !stable->panels[0] && !stable->panels[1])
                advanced = extend_fragment(current, stable->displacement);
        }
    }
    if (!advanced && fragment_) {
        if (fragment_length()) fragment_->active = false;
        else fragment_.reset();
    }
    lost_.emplace(UnplacedFrame{std::move(current), known.unresolved || conflicting});
    return ScrollStep::LostOverlap;
}

bool ScrollStitcher::exceeds_limit(int offset) const {
    return !fits_output(height_ + std::max(span_.last, offset) - std::min(span_.first, offset) + fragment_length());
}

bool ScrollStitcher::fits_output(int length) const {
    return length <= max_length_ && static_cast<uint64_t>(length) * width_ <= max_pixels_;
}

void ScrollStitcher::note_edge_alignment(ScrollStep step) {
    const bool aligned = step != ScrollStep::LostOverlap && step != ScrollStep::Limit;
    if (aligned && fragment_) {
        if (fragment_length()) fragment_->active = false;
        else fragment_.reset();
    }
    if (aligned != edge_aligned_) ++edge_revision_;
    if (!aligned) cancel_edge_push();
    edge_aligned_ = aligned;
}

void ScrollStitcher::reset_context() {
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
        equal_rows(prior->image.row(selected.top), context.image.row(selected.top), width_ * selected.height());
    if (returned) {
        const auto agrees = [&](int y) { return equal_rows(prior->image.row(y), context.image.row(y), width_); };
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
            if (!equal_rows(current, same_document, width_)) continue;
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
        const auto& saved = undo_.back();
        if (start ? saved.span.first > position_ : saved.span.last < position_) break;
        undo_panel_bytes_ -= saved.retained_panel_bytes;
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

ScrollStep ScrollStitcher::commit(Frame frame, int offset, const scroll_detail::Match* alignment,
                                  scroll_detail::ContextTravel* travel, const Image* capture) {
    const Image* gap = travel && !travel->gap.empty() ? &travel->gap : nullptr;
    const int first = std::min(span_.first, offset), last = std::max(span_.last, offset);
    if (exceeds_limit(offset)) return ScrollStep::Limit;
    const int body_start = fixed_.top, body_end = height_ - fixed_.bottom;
    const int visible_top = alignment ? std::max(body_start, alignment->incoming_top) : body_start;
    if (!travel && (offset + body_end <= span_.first + body_start || offset + visible_top >= span_.last + body_end))
        return ScrollStep::LostOverlap;
    // A bar that only appeared later can hide new rows during a prepend.
    // Keep the existing span until an unobscured frame can supply those pixels.
    if (first < span_.first && visible_top > body_start) {
        lost_.emplace(UnplacedFrame{std::move(frame)});
        return ScrollStep::LostOverlap;
    }
    const bool extends = first != span_.first || last != span_.last;
    if (extends) {
        has_scrolled_ = true;
        undo_.push_back({span_, panels_.snapshot(), last_extension_});
        last_extension_ = first < span_.first ? ScrollEdge::Start : ScrollEdge::End;
    }
    const bool tiled = travel && !travel->extension.empty();
    const auto new_rows = [&](int from, int end) {
        if (tiled) {
            const int start = offset < position_ ? offset : position_ + height_;
            if (from == start && end - from == travel->extension.height()) return std::move(travel->extension);
            return travel->extension.crop({0, from - start, width_, end - start});
        }
        if (!gap || (from >= offset + body_start && end <= offset + body_end))
            return frame.image.crop({0, from - offset, width_, end - offset});
        Image strip(width_, end - from);
        const int gap_start = std::min(offset, position_) + body_end;
        for (int row = from; row < end; ++row) {
            const auto source = row >= offset + body_start && row < offset + body_end
                ? frame.image.row(row - offset) : gap->row(row - gap_start);
            std::copy_n(source, width_, strip.row(row - from));
        }
        return strip;
    };
    if (first < span_.first) {
        strips_.emplace(first + body_start, new_rows(first + body_start, span_.first + body_start));
        remember_strip(offset, first + body_start, span_.first + body_start);
    }
    if (last > span_.last) {
        const int old_end = span_.last + body_end;
        strips_.emplace(old_end, new_rows(old_end, last + body_end));
        remember_strip(offset, old_end, last + body_end);
    }
    scroll_detail::ScrollPanels::BoundaryRows boundary{};
    if (capture && context_ && !fixed_.bottom && !previous_is_reconstructed_) {
        const int row = context_->selection.bottom;
        if (row < capture->height()) {
            const auto width = static_cast<size_t>(width_);
            boundary = {{context_->image.row(row), width}, {capture->row(row), width}};
        }
    }
    if (travel && (travel->panels.left || travel->panels.right)) {
        panels_.observe_context(*previous_, frame, position_, offset, first < span_.first ? std::optional(first) : std::nullopt,
                                travel->panels, boundary);
    } else {
        panels_.observe(*previous_, frame, fixed_, alignment ? alignment->panels : scroll_detail::PanelGaps{}, position_, offset,
                        {0, span_.first + body_start, width_, span_.last + body_end}, {0, first + body_start, width_, last + body_end},
                        strips_, boundary);
    }
    if (extends) {
        // Old directory copies share their pixels until the sidebar in the first viewport changes.
        constexpr size_t panel_undo_budget = 16 * 1024 * 1024;
        auto& saved = undo_.back();
        saved.retained_panel_bytes = panels_.replaced_head_bytes(saved.panels);
        undo_panel_bytes_ += saved.retained_panel_bytes;
        while (undo_.size() > 100 || (undo_.size() > 1 && undo_panel_bytes_ > panel_undo_budget)) {
            undo_panel_bytes_ -= undo_.front().retained_panel_bytes;
            undo_.pop_front();
        }
    }
    if (first != span_.first) reached_start_ = {};
    if (last != span_.last) reached_end_ = {};
    span_ = {first, last};
    if (!fits_output(output_length())) {
        reached_start_ = {};
        reached_end_ = {};
    }
    if (alignment) repair_floating_overlays(frame, offset, visible_top);
    else floating_overlays_.clear();
    if (!tiled) repair_overlap(frame, offset, visible_top);
    if (offset != position_) {
        motion_ = offset - position_;
        ++edge_revision_;
    }
    position_ = offset;
    previous_visible_top_ = visible_top;
    previous_is_reconstructed_ = false;
    previous_.emplace(std::move(frame));
    return extends ? ScrollStep::Extended : ScrollStep::Revisited;
}

void ScrollStitcher::repair_overlap(const Frame& frame, int offset, int visible_top) {
    const int top = offset + visible_top;
    const int bottom = offset + height_ - fixed_.bottom;
    const auto start = strips_.upper_bound(top);
    for (auto it = start == strips_.begin() ? start : std::prev(start); it != strips_.end() && it->first < bottom; ++it) {
        const auto section_top = std::max(top, it->first);
        const auto section_end = std::min(bottom, it->first + it->second.height());
        for (int y = section_top; y < section_end; ++y)
            scroll_detail::clean_scrollbar(it->second.row(y - it->first), frame.image.row(y - offset), width_, polarity_);
    }
}

void ScrollStitcher::remember_strip(int offset, int top, int bottom) {
    if (recent_strips_.size() == 8) recent_strips_.pop_front();
    recent_strips_.push_back({offset, {0, top, width_, bottom}});
}

void ScrollStitcher::repair_floating_overlays(const Frame& frame, int offset, int visible_top) {
    if (previous_is_reconstructed_) return;
    const int bottom = height_ - fixed_.bottom;
    const auto insets = panels_.repair_insets(width_, std::min(position_, offset) + fixed_.top,
                                      std::max(position_, offset) + bottom);
    const Rect body{insets.left, fixed_.top, width_ - insets.right, bottom};
    const Rect before = intersect(body, {0, previous_visible_top_, width_, bottom});
    const Rect after = intersect(body, {0, visible_top, width_, bottom});
    const int dy = offset - position_;
    auto detected = scroll_detail::stationary_overlays(*previous_, frame, dy, intersect(before, after), floating_overlays_);
    auto incoming = detected;
    auto previous = detected;
    bool expanded = false;
    for (const auto area : detected) {
        if (std::none_of(floating_overlays_.begin(), floating_overlays_.end(),
                         [&](Rect old) { return intersect(old, area) == area; })) expanded = true;
    }
    for (const auto area : floating_overlays_) {
        include_overlay(previous, intersect(area, before));
        const auto now = intersect(area, after);
        if (now.empty()) continue;
        if ((insets.left && now.left == body.left) || (insets.right && now.right == body.right)) {
            // Learning a directory can clip an earlier overlay to its vertical
            // divider. A stripe that is identical on every body row hides no rows.
            const auto reference = frame.image.row(after.top) + now.left;
            const auto is_stripe = [&](const Image& image, Rect visible) {
                for (int y = visible.top; y < visible.bottom; ++y)
                    if (!equal_rows(image.row(y) + now.left, reference, now.width())) return false;
                return true;
            };
            if (is_stripe(frame.image, after) && is_stripe(previous_->image, before)) continue;
        }
        const bool has_stationary_detail = std::any_of(detected.begin(), detected.end(),
            [&](Rect found) { return !intersect(now, found).empty(); });
        if (has_stationary_detail || scroll_detail::overlay_still_in_place(previous_->image, frame.image, now, dy != 0))
            include_overlay(incoming, now);
    }

    const Rect canvas{body.left, span_.first + fixed_.top, body.right, span_.last + bottom};
    const auto note = [&](const CapturedStrip& strip, std::span<const Rect> overlays) {
        for (const auto area : overlays) {
            const auto hole = intersect(intersect(area.offset(0, strip.offset), strip.added), canvas);
            if (hole.empty() || std::any_of(obscured_.begin(), obscured_.end(),
                    [&](Rect existing) { return intersect(existing, hole) == hole; })) continue;
            obscured_.push_back(hole);
        }
    };
    if (!incoming.empty() || !previous.empty()) {
        for (const auto& strip : recent_strips_) {
            if (strip.offset == offset) note(strip, incoming);
            if (strip.offset == position_) note(strip, previous);
            // The first few small moves can reveal only part of an outline.
            if (expanded && strip.offset != offset && strip.offset != position_) note(strip, detected);
        }
    }
    const RepairFrame from_previous{*previous_, position_, before, previous};
    const RepairFrame from_current{frame, offset, after, incoming};
    fill_obscured(from_previous, from_current);
    fill_obscured(from_current, from_previous);
    floating_overlays_ = std::move(incoming);
}

void ScrollStitcher::fill_obscured(const RepairFrame& source, const RepairFrame& other) {
    const auto [frame, offset, viewport, overlays] = source;
    if (obscured_.empty() || viewport.empty()) return;
    const int right = std::min(viewport.right, scroll_detail::scrollbar_start(width_));
    std::vector<Rect> unresolved, visible, scratch, remaining;
    for (const auto hole : obscured_) {
        const auto projected = intersect(hole, viewport.offset(0, offset));
        if (projected.empty()) { unresolved.push_back(hole); continue; }
        remaining.assign(1, hole);
        visible.assign(1, projected);
        for (const auto covered : overlays) {
            scratch.clear();
            for (const auto area : visible) scroll_detail::subtract_rect(scratch, area, covered.offset(0, offset));
            visible.swap(scratch);
        }
        const auto erase_repaired = [&](Rect repaired) {
            scratch.clear();
            for (const auto area : remaining) scroll_detail::subtract_rect(scratch, area, repaired);
            remaining.swap(scratch);
        };
        for (const auto area : visible) {
            auto strip = strips_.upper_bound(area.top);
            if (strip != strips_.begin()) --strip;
            for (; strip != strips_.end() && strip->first < area.bottom; ++strip) {
                const int start = std::max(area.top, strip->first);
                const int end = std::min(area.bottom, strip->first + strip->second.height());
                int run = start;
                for (int y = start; y < end; ++y) {
                    auto* stored = strip->second.row(y - strip->first);
                    const int source_y = y - offset;
                    const auto* pixels = frame.image.row(source_y);
                    const int other_y = y - other.offset;
                    const bool other_visible = other_y >= other.viewport.top && other_y < other.viewport.bottom;
                    const bool consistent = !other_visible || visible_pixels_agree(pixels, other.frame.image.row(other_y),
                        area.left, std::min(area.right, right), other_y, other.overlays);
                    // A late translucent header can obscure otherwise usable leading rows.
                    const bool safe_leading = source_y >= height_ / 5 ||
                        (equal_rows(stored + viewport.left, pixels + viewport.left, std::max(0, hole.left - viewport.left)) &&
                         equal_rows(stored + std::min(hole.right, right), pixels + std::min(hole.right, right),
                                    std::max(0, right - hole.right)));
                    if (!consistent || !safe_leading) {
                        if (y > run) erase_repaired({area.left, run, area.right, y});
                        run = y + 1;
                        continue;
                    }
                    std::copy_n(pixels + area.left, area.width(), stored + area.left);
                }
                if (end > run) erase_repaired({area.left, run, area.right, end});
            }
        }
        unresolved.insert(unresolved.end(), remaining.begin(), remaining.end());
    }
    constexpr size_t max_pending = 256;
    if (unresolved.size() > max_pending) unresolved.erase(unresolved.begin(), unresolved.end() - max_pending);
    obscured_ = std::move(unresolved);
}

const uint32_t* ScrollStitcher::body_row(int y) const {
    const auto next = strips_.upper_bound(y);
    if (next == strips_.begin()) return nullptr;
    const auto& [first, strip] = *std::prev(next);
    return y - first < strip.height() ? strip.row(y - first) : nullptr;
}

const uint32_t* ScrollStitcher::output_row(int y) const {
    if (const int length = fragment_length(); length && y >= fragment_begin()) {
        const int local = y - fragment_begin();
        if (local < length) {
            const int row = fragment_->above ? local : local - 2;
            if (row < 0 || row >= length - 2) return fragment_->separator.row(0);
            return fragment_row(row + std::min(0, fragment_->tip));
        }
        y -= length;
    }
    if (y < reached_start_.extra.height()) return reached_start_.extra.row(y);
    y -= reached_start_.extra.height();
    if (y >= content_length()) return reached_end_.extra.row(y - content_length());
    if (y < fixed_.top) return header_.row(y);
    const int body_end = span_.last - span_.first + height_ - fixed_.bottom;
    if (y >= body_end) return footer_.row(y - body_end);
    return body_row(y + span_.first);
}

std::array<scroll_detail::ScrollPanels::Row, 2> ScrollStitcher::output_panels(int y) const {
    if (const int length = fragment_length(); length && y >= fragment_begin()) {
        if (y < fragment_begin() + length) return {};
        y -= length;
    }
    y -= reached_start_.extra.height();
    const int body_end = span_.last - span_.first + height_ - fixed_.bottom;
    return y >= fixed_.top && y < body_end ? panels_.rows(y + span_.first, fixed_.top + span_.first)
                                           : std::array<scroll_detail::ScrollPanels::Row, 2>{};
}

void ScrollStitcher::crop_body(int first, int end) {
    for (auto it = strips_.begin(); it != strips_.end();) {
        const int y = it->first, stop = y + it->second.height();
        if (stop <= first || y >= end) { it = strips_.erase(it); continue; }
        if (y < first || stop > end) {
            const auto start = std::max(y, first);
            auto retained = it->second.crop({0, start - y, width_, std::min(stop, end) - y});
            it = strips_.erase(it);
            strips_.emplace(start, std::move(retained));
        } else ++it;
    }
}

Image ScrollStitcher::known_frame(int offset) const {
    Image output(width_, height_);
    for (int y = 0; y < height_; ++y) {
        const uint32_t* source;
        if (y < fixed_.top) source = header_.row(y);
        else if (y >= height_ - fixed_.bottom) source = footer_.row(y - (height_ - fixed_.bottom));
        else source = body_row(y + offset);
        if (source) std::copy_n(source, width_, output.row(y));
    }
    return output;
}

void ScrollStitcher::retain_body_span() {
    const Rect retained{0, span_.first + fixed_.top, width_, span_.last + height_ - fixed_.bottom};
    crop_body(retained.top, retained.bottom);
    for (auto& hole : obscured_) hole = intersect(hole, retained);
    std::erase_if(obscured_, [](Rect hole) { return hole.empty(); });
    for (auto& strip : recent_strips_) strip.added = intersect(strip.added, retained);
    std::erase_if(recent_strips_, [](const CapturedStrip& strip) { return strip.added.empty(); });
}

bool ScrollStitcher::undo() {
    if (undo_.empty()) return false;
    cancel_edge_push();
    const bool detached = fragment_length() != 0;
    fragment_.reset();
    if (detached) {
        lost_.reset();
        return true;
    }
    const auto retained_span = undo_.back().span;
    if (retained_span.first != span_.first) reached_start_ = {};
    if (retained_span.last != span_.last) reached_end_ = {};
    span_ = retained_span;
    last_extension_ = undo_.back().edge;
    panels_.restore(std::move(undo_.back().panels));
    undo_panel_bytes_ -= undo_.back().retained_panel_bytes;
    undo_.pop_back();
    retain_body_span();
    floating_overlays_.clear();
    position_ = std::clamp(position_, span_.first, span_.last);
    previous_visible_top_ = fixed_.top;
    previous_is_reconstructed_ = true;
    previous_.emplace(known_frame(position_));
    context_.reset();
    if (undo_context_ && undo_context_->position == position_) context_ = std::move(undo_context_);
    undo_context_.reset();
    ++edge_revision_;
    edge_aligned_ = false;
    lost_.reset();
    motion_ = 0;
    return true;
}

Point ScrollStitcher::output_size() const {
    const int length = output_length();
    return axis_ == ScrollAxis::Vertical ? Point{width_, length} : Point{length, width_};
}

Rect ScrollStitcher::viewport_in_output() const {
    int offset = position_ - span_.first + reached_start_.extra.height();
    if (const int extra = fragment_length()) {
        if (fragment_->active) offset = fragment_->above ? 0 : output_length() - height_;
        else if (fragment_->above) offset += extra;
    }
    return {0, offset, width_, offset + height_};
}

ScrollPreview ScrollStitcher::preview(int cross_pixels, int along_pixels) const {
    ScrollPreview result;
    result.output_size = output_size();
    result.last_extension = last_extension_;
    result.has_gap = fragment_length() != 0;
    if (!previous_ || cross_pixels <= 0 || along_pixels <= 0) return result;
    const auto length = output_length();
    const int cross = std::min(width_, cross_pixels);
    const double scale = static_cast<double>(cross) / width_;
    const int rows = std::min(length, std::max(1, static_cast<int>(along_pixels / scale)));
    const Rect view = viewport_in_output();
    const int start = std::clamp(view.top + height_ / 2 - rows / 2, 0, length - rows);
    result.shows_extended_edge = last_extension_ == ScrollEdge::Start ? start == 0 : start + rows == length;
    const int along = std::max(1, std::min(along_pixels, static_cast<int>(std::lround(rows * scale))));
    Image sampled(cross, along);
    for (int y = 0; y < along; ++y) {
        const int source_y = start + static_cast<int>(static_cast<int64_t>(y) * rows / along);
        const auto* read = output_row(source_y);
        if (!read) continue;
        auto* write = sampled.row(y);
        const auto sample_x = [&](int x) { return static_cast<int>(static_cast<int64_t>(x) * width_ / cross); };
        for (int x = 0; x < cross; ++x) write[x] = read[sample_x(x)];
        for (const auto& panel : output_panels(source_y)) {
            if (panel.pixels.empty()) continue;
            const auto left = (static_cast<int64_t>(panel.x) * cross + width_ - 1) / width_;
            const auto right = (static_cast<int64_t>(panel.x + panel.pixels.size()) * cross + width_ - 1) / width_;
            for (int x = static_cast<int>(left); x < right; ++x) write[x] = panel.pixels[sample_x(x) - panel.x];
        }
    }
    const int top = std::clamp(static_cast<int>(std::lround((view.top - start) * scale)), 0, along - 1);
    const int bottom = std::clamp(static_cast<int>(std::lround((view.bottom - start) * scale)), top + 1, along);
    if (axis_ == ScrollAxis::Vertical) {
        result.image = std::move(sampled);
        result.viewport = {0, top, cross, bottom};
    } else {
        result.image = transpose(sampled);
        result.viewport = {top, 0, bottom, cross};
    }
    return result;
}

Image ScrollStitcher::finish() const {
    if (!previous_) return {};
    const int length = output_length();
    if (axis_ == ScrollAxis::Vertical) {
        Image result(width_, length);
        for (int y = 0; y < length; ++y) {
            if (const auto* row = output_row(y)) std::copy_n(row, width_, result.row(y));
            for (const auto& panel : output_panels(y))
                if (!panel.pixels.empty()) std::copy(panel.pixels.begin(), panel.pixels.end(), result.row(y) + panel.x);
        }
        return result;
    }
    Image result(length, width_);
    for (int y = 0; y < length; ++y) {
        if (const auto* row = output_row(y))
            for (int x = 0; x < width_; ++x) result.row(x)[y] = row[x];
        for (const auto& panel : output_panels(y))
            for (size_t x = 0; x < panel.pixels.size(); ++x) result.row(panel.x + static_cast<int>(x))[y] = panel.pixels[x];
    }
    return result;
}

} // namespace wsnip
