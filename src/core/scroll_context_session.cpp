#include "core/scroll_stitcher.hpp"

#include "core/scroll_gutters.hpp"
#include "core/scroll_motion.hpp"

#include <cstdlib>

namespace wsnip {
namespace {
// Desktop Duplication can update the narrow bands around the excluded
// selection border before it delivers the rest of the same scroll. Keep the
// prior reference only if the interior and the rest of the window are exact.
bool partial_border_update(const Image& prior, const Image& incoming, Rect selection) {
    constexpr int radius = 8;
    const int h = prior.height();
    if (selection.height() < 48 || !selection.top || selection.bottom == h) return false;
    const auto same = [&](int begin, int end) {
        if (begin == end) return true;
        const auto* row = prior.row(begin);
        return std::equal(row, row + static_cast<size_t>(end - begin) * prior.width(), incoming.row(begin));
    };
    const int first = std::max(0, selection.top - radius), last = std::min(h, selection.bottom + radius);
    return !same(first, selection.top) && !same(selection.bottom, last) &&
           same(selection.top + radius, selection.bottom - radius) && same(0, first) && same(last, h);
}

// A short crop may cross a toolbar wider than the ordinary frame detector
// allows. Only trim a bar that is identical all the way to the capture edge
// and has a sharp boundary across both frames. A blank paragraph alone
// must not shorten the document.
scroll_detail::Margins context_bar(const scroll_detail::ContextView& prior, const scroll_detail::ContextRows& next) {
    const auto& image = prior.image;
    const auto& selection = prior.selection;
    const int width = image.width(), h = image.height();
    const auto edge = [&](bool bottom) {
        const int outer = bottom ? h - selection.bottom : selection.top;
        const int limit = std::min(selection.height() / 2, selection.height() - 48);
        const auto row = [=](int index) { return bottom ? h - 1 - index : index; };
        int count = 0;
        for (; count <= limit; ++count) {
            const int y = row(outer + count);
            if (!std::equal(image.row(y), image.row(y) + width, next.row(y))) break;
        }
        if (!count || count > limit || count + outer < 9) return 0;
        for (int i = 0; i < outer; ++i) {
            const int y = row(i);
            if (!std::equal(image.row(y), image.row(y) + width, next.row(y))) return 0;
        }
        const auto* bar = image.row(row(outer + count - 1));
        const int y = row(outer + count);
        const auto* first = image.row(y);
        const auto* second = next.row(y);
        int boundary = 0;
        for (int x = 0; x < width; ++x) boundary += first[x] != bar[x] && second[x] != bar[x];
        return boundary * 4 >= width * 3 ? count : 0;
    };
    return {edge(false), edge(true)};
}
} // namespace

ScrollStep ScrollStitcher::ingest_capture(Image capture, Rect selected, Rect alignment) {
    if (alignment.empty()) alignment = capture.bounds();
    if (intersect(alignment, selected) != selected || intersect(capture.bounds(), alignment) != alignment) {
        note_edge_alignment(ScrollStep::LostOverlap);
        return ScrollStep::LostOverlap;
    }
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
    alignment = scroll_axes(alignment, axis_);
    if (alignment.left || alignment.right != capture.width()) alignment = selected;
    auto pixels = capture.crop(selected);
    if (context_ && (context_->selection != selected || context_->image.bounds() != capture.bounds())) reset_context();
    const bool same_geometry = context_ && context_->position == position_;
    const auto prior_position = position_;
    const bool prior_aligned = edge_aligned_;
    const bool can_verify_context = same_geometry && !fixed_.top && !fixed_.bottom && floating_overlays_.empty();
    const bool same_selection = can_verify_context &&
        std::equal(pixels.pixels().begin(), pixels.pixels().end(), context_->image.row(selected.top));
    if (can_verify_context && edge_aligned_ && !fragment_ && !same_selection &&
        partial_border_update(context_->image, capture, selected))
        return ScrollStep::Unchanged;
    // Extra rows can complete a confirmed edge but cannot vote for a displacement.
    std::optional<scroll_detail::ContextTravel> travel;
    scroll_detail::ContextKeyCache keys;
    const scroll_detail::ContextRows incoming(capture, alignment, &keys);
    const bool can_measure = alignment != selected && can_verify_context && !same_selection;
    const auto continued = can_measure ? continued_motion(pixels, &capture, alignment) : std::nullopt;
    if (can_measure && !continued) {
        if (const auto insets = panels_.context_insets(context_->image, selected, position_)) {
            const auto reference = context_->view(alignment);
            bool unresolved = false;
            if (!insets->left && !insets->right)
                travel = scroll_detail::tiled_gutter_travel(reference, incoming, unresolved);
            if (unresolved) {
                note_edge_alignment(ScrollStep::LostOverlap);
                return ScrollStep::LostOverlap;
            }
            if (!travel) travel = scroll_detail::context_travel(reference, incoming, *insets, span_.first == span_.last);
            if (!travel && (insets->left || insets->right))
                travel = scroll_detail::fixed_panel_travel(reference, incoming, *insets);
        }
    }
    const bool at_edge = position_ == span_.first || position_ == span_.last;
    const bool may_stick = at_edge && can_measure && !continued && !fragment_;
    if (may_stick && !travel) travel = join_sticky_context(incoming);
    const auto step = [&] {
        if (continued)
            return commit(Frame(std::move(pixels), *previous_, *continued), position_ + *continued, nullptr, nullptr, &capture);
        if (!travel) return ingest_selection(std::move(pixels), same_geometry ? &incoming : nullptr);
        Frame current(std::move(pixels));
        if (fragment_length()) {
            if (const auto connected = bridge_fragment(current)) return *connected;
        }
        return commit(std::move(current), position_ + travel->dy, nullptr, &*travel, &capture);
    }();
    note_edge_alignment(step);
    sticky_context_.reset();
    if (may_stick && step == ScrollStep::LostOverlap) remember_sticky_context(capture, incoming);
    // On the first wheel, rows outside the selection may repaint first. Keep
    // the starting context until the selected rows confirm an actual move.
    if (same_selection && !has_scrolled_ && (step == ScrollStep::Unchanged || step == ScrollStep::Revisited)) {
        if ((edge_push_ || initial_edge_) && scroll_detail::context_body_changed(context_->image, capture, capture.bounds())) {
            initial_edge_.reset();
            cancel_edge_push();
        }
        return step;
    }
    if (same_geometry && alignment != selected && step == ScrollStep::Unchanged && has_scrolled_ &&
        scroll_detail::context_body_changed(context_->image, capture, alignment) &&
        scroll_detail::measure_motion(context_->view(alignment).image, incoming,
                                      selected.offset(0, -alignment.top)).dy) {
        // The body can cross a blank crop or repeat exactly while the
        // surrounding article scrolls. Keep the last aligned reference.
        ++edge_revision_;
        cancel_edge_push();
        context_->moving_rows = selected;
        context_->edge_body = {};
        return step;
    }
    if (step != ScrollStep::LostOverlap && step != ScrollStep::Limit) {
        if (travel) lost_.reset();
        const auto gutters = travel ? travel->gutters : same_geometry && step == ScrollStep::Unchanged
            ? context_->gutters : scroll_detail::PanelInsets{};
        std::shared_ptr<const scroll_detail::GutterSeed> seed;
        if (same_geometry && (gutters.left || gutters.right)) {
            seed = context_->seed;
            if (!seed && !context_->position) seed = scroll_detail::remember_gutter_seed(context_->view(alignment), gutters);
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
                const auto unchanged = [&](int y) { return std::equal(capture.row(y), capture.row(y) + width_, context_->image.row(y)); };
                while (moving_rows.top > context_->moving_rows.top && unchanged(moving_rows.top - 1)) --moving_rows.top;
                while (moving_rows.bottom < context_->moving_rows.bottom && unchanged(moving_rows.bottom)) ++moving_rows.bottom;
            } else if (position_ != prior_position && (prior_aligned || travel) && floating_overlays_.empty()) {
                const auto panels = panels_.repair_insets(width_, position_ + fixed_.top, position_ + height_ - fixed_.bottom);
                const scroll_detail::PanelInsets excluded{std::max(panels.left, gutters.left), std::max(panels.right, gutters.right)};
                moving_rows = scroll_detail::moving_context_rows(context_->view(), capture, position_ - prior_position, excluded,
                                                                 continued ? alignment : Rect{});
                if (!moving_rows.empty()) {
                    edge_body = {excluded.left, moving_rows.top, width_ - excluded.right, moving_rows.bottom};
                }
            }
        }
        if (initial_edge_ && position_ != prior_position) {
            const bool start = *initial_edge_ == ScrollEdge::Start;
            if (same_geometry && !moving_rows.empty() && start == (position_ > prior_position) &&
                std::abs(position_ - prior_position) >= 3 && std::abs(position_ - prior_position) < capture.height() / 2) {
                const Rect area = start ? Rect{0, moving_rows.top, width_, selected.top}
                                        : Rect{0, selected.bottom, width_, moving_rows.bottom};
                if (!area.empty() && fits_output(output_length() + area.height()))
                    (start ? reached_start_ : reached_end_) = Reached{true, context_->image.crop(area)};
            }
            initial_edge_.reset();
        }
        if (step == ScrollStep::Extended) {
            // The next overshoot strip would replace the undo viewport at the original edge.
            // Keep it until this gesture settles so a clean return can verify the same rows.
            if (edge_push_ && !edge_push_->return_context && undo_context_ && undo_context_->position == edge_push_->extent)
                edge_push_->return_context = std::move(undo_context_);
            // Undo and rebound checks do not need a second motion index.
            if (context_) context_->keys.motion = {};
            undo_context_ = std::move(context_);
        }
        context_ = scroll_detail::ContextSample{std::move(capture), selected, position_, gutters, std::move(seed), moving_rows,
                                                edge_body, std::move(keys)};
        if (travel && travel->original_phase) scroll_detail::refresh_gutter_seed(*context_, alignment);
    }
    return step;
}

std::optional<scroll_detail::ContextBarTravel> ScrollStitcher::check_context(
    const Frame& current, const scroll_detail::ContextRows& band, const std::optional<scroll_detail::Match>& next,
    scroll_detail::PanelInsets insets, bool& conflicting) const {
    const auto anchor = context_->view(band.source_band());
    const bool initial = span_.first == span_.last;
    const auto proposed = next ? std::optional{next->displacement} : std::nullopt;
    if (proposed && !*proposed) return {};
    const auto prior = undo_context_ ? &*undo_context_ : nullptr;
    if (floating_overlays_.empty() && !insets.left && !insets.right && (!next || (!next->panels[0] && !next->panels[1]))) {
        auto fixed = fixed_;
        if (initial) fixed = next ? next->fixed : scroll_detail::stationary_margins(*previous_, current);
        if (auto verified = scroll_detail::context_bar_travel(anchor, band, fixed, initial, proposed, conflicting))
            return verified;
        if (proposed && (initial || (!fixed.top && !fixed.bottom)))
            conflicting |= scroll_detail::context_rejects_step(anchor, band, *proposed, prior, lost_.has_value());
    }
    if (proposed && !fixed_.top && !fixed_.bottom && (insets.left || insets.right))
        conflicting |= scroll_detail::context_rejects_step(anchor, band, *proposed, prior, lost_.has_value(), insets);

    auto motion = scroll_detail::measure_motion(anchor.image, band, anchor.selection, proposed.value_or(0));
    if (!motion.dy && !proposed && prior && !initial && !fragment_ && floating_overlays_.empty() &&
        prior->selection == context_->selection && prior->image.bounds() == context_->image.bounds() &&
        position_ - prior->position == motion_ && position_ == (motion_ > 0 ? span_.last : span_.first)) {
        motion.dy = scroll_detail::continued_margin_step(prior->view(band.source_band()).image, anchor.image, band,
                                                        motion_, insets);
        motion.tracked_margin = motion.dy.has_value();
    }
    if (proposed) {
        if (motion.dy && *motion.dy != *proposed && (motion.touches_selection || !motion.proposed_supported))
            conflicting = true;
        if (lost_ && !motion.proposed_supported) conflicting = true;
        // A directory can make a few otherwise blank rows look stationary.
        // Prefer a fully verified, untrimmed body to that first estimate.
        const bool check_bar = initial && (next->panels[0] || next->panels[1]) &&
            (next->fixed.top || next->fixed.bottom) && motion.dy == proposed;
        if (!conflicting && !check_bar) return {};
    }
    if (!motion.dy || !floating_overlays_.empty() || fragment_length()) return {};
    if (!initial && !fixed_.top && !fixed_.bottom && motion.spans_article && motion.spans_overlap && !fragment_) {
        if (auto travel = panels_.released_directories(anchor, band, *motion.dy, position_ == span_.first))
            return scroll_detail::ContextBarTravel{{}, std::move(*travel)};
    }
    const auto verify = [&](Margins fixed) -> std::optional<scroll_detail::ContextBarTravel> {
        auto body = context_->selection;
        body.top += fixed.top;
        body.bottom -= fixed.bottom;
        const auto panels = panels_.context_insets(context_->image, body, position_ + fixed.top);
        if (!panels) return {};
        if (auto travel = scroll_detail::measured_travel(anchor, band, motion, *panels, fixed))
            return scroll_detail::ContextBarTravel{fixed, std::move(*travel)};
        return {};
    };
    if (auto travel = verify(fixed_)) return travel;
    if (!initial && !fixed_.top && !fixed_.bottom && !fragment_ && !previous_is_reconstructed_ &&
        position_ == (*motion.dy > 0 ? span_.last : span_.first)) {
        std::optional<scroll_detail::ContextTravel> travel;
        if (insets.left && insets.right)
            travel = panels_.pinned_fling(anchor, band, motion);
        else if (!insets.left && !insets.right && obscured_.empty())
            travel = scroll_detail::verified_margin_travel(anchor, band, motion);
        if (travel) return scroll_detail::ContextBarTravel{{}, std::move(*travel)};
    }
    if (initial) {
        const auto fixed = context_bar(anchor, band);
        if (fixed.top || fixed.bottom) return verify(fixed);
    }
    return {};
}
} // namespace wsnip
