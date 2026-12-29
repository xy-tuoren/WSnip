#include "core/scroll_stitcher.hpp"

#include "core/scroll_gutters.hpp"
#include "core/scroll_motion.hpp"
#include "core/scroll_overlays.hpp"

#include <cmath>
#include <cstring>
#include <utility>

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

// A blank patch filling in at the leading corner can look like a newly
// pinned header. Require the extra rows above the crop to scroll with it,
// and every change in the overlap to be confined to one patch of paper.
bool revealed_corner(const scroll_detail::ContextView& prior, const scroll_detail::ContextRows& next,
                     int distance, int header) {
    const auto box = prior.selection;
    const int w = box.width();
    if (box.top < 8 || w < 96 || distance < 1 || distance > box.height() / 3 ||
        header < 4 || header > std::min(96, box.height() / 3) || prior.image.bounds() != next.bounds()) return false;
    const int limit = std::min(96, w / 4);
    int left = w, right = 0;
    uint32_t paper{};
    for (int y = 0; y < prior.image.height() - distance; ++y) {
        const auto* before = prior.image.row(y);
        const auto* after = next.row(y + distance);
        if (equal_rows(before, after, w)) continue;
        if (y < box.top || y >= box.top + header) return false;
        for (int x = 0; x < w; ++x) {
            if (before[x] == after[x]) continue;
            if (!right) paper = before[x];
            if (before[x] != paper) return false;
            left = std::min(left, x);
            right = std::max(right, x + 1);
            if (right - left > limit || (left >= limit && right <= w - limit)) return false;
        }
    }
    return right - left >= 4 && (left <= 2 || right >= w - 2);
}

// A divider may be counted with the toolbar on its first appearance
// and with the article once it stops. Never skip a disputed text row.
int shared_header_rows(const Image& previous, const Image& current, int body_start, int before, int after) {
    const auto [first, last] = std::minmax(before, after);
    if (first <= body_start || last - first > 8 || last >= current.height()) return 0;
    for (int y = first; y < last; ++y) {
        const auto* row = current.row(y);
        if (!std::all_of(row, row + current.width(), [=](uint32_t pixel) { return pixel == row[0]; }) ||
            !equal_rows(row, previous.row(y), current.width())) return 0;
    }
    return last - body_start;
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
    return ingest_view(std::move(pixels), false);
}

std::optional<int> ScrollStitcher::continued_motion(const Image& pixels, const Image* capture, Rect alignment) const {
    if (!motion_ || !edge_aligned_ || !previous_ || previous_is_reconstructed_ || fixed_.top || fixed_.bottom || !corner_notice_.empty() ||
        lost_ || fragment_ || sticky_context_ || !floating_overlays_.empty() || !obscured_.empty() ||
        previous_->image.bounds() != pixels.bounds()) return {};
    const auto panels = panels_.repair_insets(width_, position_, position_ + height_);
    if (panels.left || panels.right) return {};
    if (!capture) {
        if (patterned_window_) return {};
        return scroll_detail::continued_translation(previous_->image, pixels, pixels.bounds(), motion_);
    }
    if (context_->gutters.left || context_->gutters.right) return {};
    const auto anchor = context_->view(alignment);
    const auto step = scroll_detail::continued_translation(anchor.image, {*capture, alignment}, anchor.selection, motion_);
    // An embedded animation can have refreshed just the outer context.
    if (step && !equal_rows(context_->image.row(context_->selection.top), previous_->image.row(0), width_ * height_))
        return {};
    return step;
}

ScrollStep ScrollStitcher::ingest_selection(Image pixels, ContextProbe* probe) {
    const auto* band = probe ? &probe->band : nullptr;
    const bool narrow = band && band->source_band() != context_->selection;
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
        restored_sides_ = {};
        if (lost_) { lost_.reset(); return ScrollStep::Revisited; }
        return ScrollStep::Unchanged;
    }
    if (!band) {
        if (auto continued = continued_motion(pixels, nullptr, {}))
            return commit(Frame(std::move(pixels), *previous_, *continued), position_ + *continued);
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
                if (textured && ++textured_rows == 4)
                    return footer_rule_ && settle_footer(pixels) ? ScrollStep::Revisited : ScrollStep::Unchanged;
            }
        }
    }
    // The selection can be unchanged while the pixels needed to verify it reappear outside it.
    if ((!band || fragment_) && lost_ && equal_rows(pixels.pixels().data(), lost_->frame.image.pixels().data(), width_ * height_))
        return ScrollStep::LostOverlap;

    Frame current(std::move(pixels));
    if (const auto offset = repair_delayed_side(current.image)) {
        if (probe) probe->partial_previous = true;
        if (*offset != position_) return commit(std::move(current), *offset, nullptr, nullptr, band);
        previous_.emplace(std::move(current));
        return ScrollStep::Revisited;
    }
    const bool initial_span = span_.first == span_.last;
    const auto insets = panels_.insets(width_, position_ + fixed_.top, position_ + height_ - fixed_.bottom);
    auto next = scroll_detail::match(*previous_, current, fixed_, motion_, initial_span, insets, floating_overlays_);
    if (narrow && !next && !fixed_.top && !previous_is_reconstructed_ && !fragment_ && !initial_span &&
        position_ == span_.last && edge_aligned_ && !lost_ && motion_ > 0 && (insets.left > 0) != (insets.right > 0) &&
        floating_overlays_.empty() && obscured_.empty() && corner_notice_.empty()) {
        const auto prior = context_->view(band->source_band());
        if (auto jump = past_sidebar(prior, *band, insets))
            return commit(std::move(current), position_ + jump->dy, nullptr, &*jump, band);
    }
    if (narrow && !fixed_.top && !fragment_ && (initial_span || fixed_.bottom * 2 >= height_) &&
        floating_overlays_.empty() && obscured_.empty() && corner_notice_.empty()) {
        if (auto result = follow_banner(current, *band, next, insets)) return *result;
    }
    if (whole_view_ && !narrow && !fixed_.bottom && !fragment_ && !insets.left && !insets.right &&
        (!corner_notice_.empty() || (initial_span && (!next || next->displacement)))) {
        if (auto result = follow_notice(current, next)) return *result;
    }
    if (narrow && !fixed_.bottom && !fragment_ && !insets.left && !insets.right &&
        (initial_span || !corner_notice_.empty())) {
        if (auto result = follow_cropped_notice(current, *band, next)) return *result;
    }
    // Undo can restore the original complete capture even when the
    // selected strip has been rebuilt from several earlier viewports.
    const bool centered = narrow && !fixed_.top && context_->position == position_ &&
        corner_notice_.empty() && floating_overlays_.empty() && obscured_.empty();
    if (((whole_view_ && !narrow) || centered) && !fragment_ && !fixed_.bottom && position_ == span_.last &&
        (previous_is_reconstructed_ ? centered || !restored_sides_.empty() : motion_ > 0) &&
        insets.left && insets.right && (!next || next->displacement > 0)) {
        const auto proposed = next ? std::optional(next->displacement) : std::nullopt;
        const auto* sides = previous_is_reconstructed_ ? &restored_sides_ : nullptr;
        auto paper = centered
            ? panels_.moving_background({context_->image, band->source_band()}, *band, position_, fixed_, proposed,
                                        nullptr, context_->selection.offset(0, -band->top))
            : panels_.moving_background(previous_->image, current.image, position_, fixed_, proposed, sides);
        if (paper) {
            if (exceeds_limit(position_ + paper->dy)) return ScrollStep::Limit;
            lost_.reset();
            return commit(std::move(current), position_ + paper->dy, nullptr, &*paper, band);
        }
    }
    if (!next && previous_is_reconstructed_ && whole_view_ && !narrow && position_ == span_.last &&
        !fragment_ && previous_visible_top_ > fixed_.top && (insets.left || insets.right))
        next = panels_.resume_sidebar(previous_->image, current.image, position_, fixed_, previous_visible_top_);
    if (whole_view_ && next && next->incoming_top && !initial_span && clipped_by_scrollbar(current, *next))
        next->incoming_top = next->overlap_top = 0;
    if ((!next || !next->displacement || previous_->reflowed) && edge_aligned_ && !initial_span &&
        !previous_is_reconstructed_ && !lost_ && !fragment_ && floating_overlays_.empty() && obscured_.empty() &&
        (!narrow || (!fixed_.top && !fixed_.bottom && context_->position == position_))) {
        const Rect body{0, fixed_.top, width_, height_ - fixed_.bottom};
        const auto prior = narrow ? context_->view(band->source_band())
            : scroll_detail::ContextView{{previous_->image, body}, {0, 0, width_, body.height()}, position_};
        const auto incoming = narrow ? *band : scroll_detail::ContextRows(current.image, body);
        if (const auto layout = scroll_detail::layout_motion(prior, incoming, insets, previous_->reflowed)) {
            if (!layout->step) {
                // Keep the sampled article and its context in sync even
                // when GDI supplies the identical rewrapped frame again.
                // The committed strips and the undo stack are unchanged.
                if (layout->reflowed) {
                    current.reflowed = true;
                    previous_.emplace(std::move(current));
                }
                return ScrollStep::Unchanged;
            }
            // Rewrapped lines must not become floating overlays that
            // erase the old article. Keep the verified overlap intact.
            if (!next || (next->displacement == layout->step && !next->panels[0] && !next->panels[1] &&
                          next->incoming_top <= fixed_.top)) {
                current.reflowed = true;
                return commit(std::move(current), position_ + layout->step, nullptr, nullptr, band);
            }
        }
    }
    if (!narrow && (!next || lost_)) {
        if (auto adopted = attach_footer(current, band, next)) return *adopted;
    }
    if (!next && !narrow && motion_ > 0 && position_ == span_.last && !fixed_.top && !fixed_.bottom &&
        !previous_is_reconstructed_ && !fragment_ && floating_overlays_.empty()) {
        if (insets.left && insets.right)
            next = scroll_detail::stopped_header_match(previous_->image, current.image, insets);
        else if (!insets.left && !insets.right && obscured_.empty())
            next = scroll_detail::late_header_match(previous_->image, current.image);
    }
    bool conflicting = false;
    if (narrow) {
        auto verified = check_context(current, *probe, next, insets, conflicting);
        // Search a clipped article only after the normal selection and
        // window checks fail. A valid step never pays for a second search.
        if (!verified && (!next || conflicting) && (insets.left || insets.right) && !fixed_.top && !fixed_.bottom &&
            edge_aligned_ && !fragment_ && !previous_is_reconstructed_ && !lost_ &&
            floating_overlays_.empty() && obscured_.empty() &&
            panels_.context_insets(context_->image, context_->selection, position_)) {
            if (auto travel = panels_.beside_fixed_pane(*context_, *band, insets))
                verified = scroll_detail::ContextBarTravel{{}, std::move(*travel)};
        }
        if (verified) {
            const int offset = position_ + verified->travel.dy;
            if (exceeds_limit(offset)) return ScrollStep::Limit;
            if (initial_span && (verified->fixed.top || verified->fixed.bottom)) configure_margins(verified->fixed);
            lost_.reset();
            return commit(std::move(current), offset, nullptr, &verified->travel, band);
        }
    } else if (!next && motion_ && !previous_is_reconstructed_ && !fragment_ && floating_overlays_.empty() &&
               obscured_.empty() && position_ == (motion_ > 0 ? span_.last : span_.first)) {
        const Rect body{0, fixed_.top, width_, height_ - fixed_.bottom};
        Rect patch{};
        if (const auto step = scroll_detail::illustrated_step({previous_->image, body}, {current.image, body},
                                                               insets, motion_, &patch)) {
            if (exceeds_limit(position_ + *step)) return ScrollStep::Limit;
            lost_.reset();
            scroll_detail::ContextTravel travel{*step, {}, {}, {}};
            travel.illustration = patch.offset(0, body.top);
            return commit(std::move(current), position_ + *step, nullptr, &travel, band);
        }
    } else if (next && next->displacement && (lost_ || std::abs(next->displacement) * 2 > height_)) {
        const auto proposed = next->displacement;
        const auto check = scroll_detail::measure_motion(previous_->image, current.image, current.image.bounds(), proposed);
        conflicting = (check.dy && *check.dy != proposed) || (lost_ && !check.proposed_supported);
    }
    // The article can already be aligned while a changing link makes a
    // partially scrolled directory look stationary. Verify both boundaries.
    if ((!next || conflicting || (next->panels[0] && next->panels[1])) &&
        !fixed_.top && !fixed_.bottom && (motion_ > 0 || (initial_span && next && !conflicting)) && position_ == span_.last &&
        !previous_is_reconstructed_ && !fragment_ && !insets.left && !insets.right && floating_overlays_.empty()) {
        const auto prior = narrow ? context_->view(band->source_band())
                                  : scroll_detail::ContextView{previous_->image, previous_->image.bounds(), position_};
        const auto rejected = next && conflicting ? std::optional{next->displacement} : std::nullopt;
        const auto header = scroll_detail::sticking_header_match(prior.image, narrow ? *band : current.image,
                                                                 prior.selection, rejected);
        if (header && (!next || conflicting || next->displacement == header->displacement)) {
            next = header;
            conflicting = false;
        }
    }
    if ((!next || next->displacement) && !conflicting && !narrow && !fragment_ &&
        !insets.left && !insets.right && floating_overlays_.empty() && obscured_.empty() &&
        (patterned_window_ || position_ == span_.first || position_ == span_.last)) {
        const auto bars = initial_span ? std::nullopt : std::optional(fixed_);
        const int continuing = position_ == (motion_ > 0 ? span_.last : span_.first) ? motion_ : 0;
        if (auto tiled = scroll_detail::tiled_window_travel(*previous_, current, bars, position_, continuing,
                                                            previous_is_reconstructed_, next ? &*next : nullptr)) {
            const int offset = position_ + tiled->travel.dy;
            const auto patch = tiled->travel.illustration;
            if (!patch.empty() && static_cast<size_t>(patch.width()) * patch.height() > undo_pixel_budget / sizeof(uint32_t))
                return ScrollStep::LostOverlap;
            if (patterned_window_ || (tiled->travel.dy > 0 ? position_ == span_.last : position_ == span_.first)) {
                if (exceeds_limit(offset)) return ScrollStep::Limit;
                if (initial_span && tiled->fixed.top) configure_margins(tiled->fixed);
                lost_.reset();
                patterned_window_ = true;
                return commit(std::move(current), offset, nullptr, &tiled->travel, band);
            }
        }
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
        if (narrow && next->incoming_top && next->displacement < 0 && motion_ < 0 && position_ == span_.first &&
            edge_aligned_ && !lost_ && !fragment_ && !previous_is_reconstructed_ && !fixed_.top && !fixed_.bottom &&
            !insets.left && !insets.right && !next->panels[0] && !next->panels[1] &&
            floating_overlays_.empty() && obscured_.empty() && corner_notice_.empty() &&
            probe->motion.dy == next->displacement && probe->motion.spans_article && probe->motion.spans_overlap &&
            probe->motion.touches_selection && revealed_corner(context_->view(band->source_band()), *band,
                                                              -next->displacement, next->incoming_top))
            next->incoming_top = 0;
        if (initial_span && next->displacement && (next->fixed.top || next->fixed.bottom)) configure_margins(next->fixed);
        const auto offset = position_ + next->displacement;
        lost_.reset();
        return commit(std::move(current), offset, &*next, nullptr, band);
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
    if (!conflicting && !known.unresolved && lost_ && !lost_->ambiguous) {
        // One delayed frame can bridge two known movements. Check the
        // combined output size before adding either strip to the undo stack.
        const auto reconnect = [&](int step, const scroll_detail::Match* pending, const scroll_detail::Match& final,
                                   scroll_detail::ContextTravel* travel = nullptr) {
            const int middle = position_ + step;
            const int end = middle + final.displacement;
            if (exceeds_limit(end)) return ScrollStep::Limit;
            auto gap = std::move(lost_->frame);
            lost_.reset();
            const auto first = commit(std::move(gap), middle, pending, travel);
            if (first == ScrollStep::Limit || first == ScrollStep::LostOverlap) return first;
            const auto last = commit(std::move(current), end, &final);
            return last == ScrollStep::Revisited && first == ScrollStep::Extended ? first : last;
        };
        const auto stable = scroll_detail::match(lost_->frame, current, fixed_, motion_, false);
        if (stable && !narrow && !fragment_ && !fixed_.top && !previous_is_reconstructed_ && !initial_span &&
            position_ == span_.last && motion_ > 0 && !insets.left && !insets.right &&
            floating_overlays_.empty() && obscured_.empty()) {
            if (auto first = scroll_detail::stopping_sidebar(previous_->image, lost_->frame.image, current.image, *stable)) {
                const int top = first->header.covered;
                const scroll_detail::Match joined{first->dy, fixed_, {}, top, top};
                return reconnect(first->dy, &joined, *stable, &*first);
            }
        }
        if (initial_span && !narrow && !fragment_ && !fixed_.top && !fixed_.bottom && stable && stable->displacement > 0) {
            const auto first = scroll_detail::sticking_header_match(previous_->image, lost_->frame.image, current.image.bounds());
            if (first) {
                const scroll_detail::PanelInsets sides{first->panels[0]->first, width_ - first->panels[1]->first};
                const auto second = scroll_detail::stopped_header_match(lost_->frame.image, current.image, sides,
                                                                        stable->displacement);
                if (second && second->overlap_top == first->overlap_top)
                    return reconnect(first->displacement, &*first, *second);
            }
        }
        if (stable && !narrow && !fragment_ && !fixed_.top && !fixed_.bottom && !previous_is_reconstructed_ &&
            position_ == span_.last && (initial_span || motion_ > 0) && !insets.left && !insets.right &&
            floating_overlays_.empty() && obscured_.empty()) {
            if (auto first = scroll_detail::stopping_directories(previous_->image, lost_->frame.image,
                                                                  current.image, *stable))
                return reconnect(first->dy, nullptr, *stable, &*first);
        }
        if (stable && stable->overlap_top <= fixed_.top && std::abs(stable->displacement) >= 6) {
            const int prediction = signed_estimate(motion_, stable->displacement);
            const bool continuing = stable->displacement > 0 ? motion_ > 0 && position_ == span_.last
                                                             : motion_ < 0 && position_ == span_.first;
            // A uniform seam in a short selection can hide a much larger
            // jump. When a wider band was available, only its measured
            // displacement can bridge the gap. Keep the unplaced frame.
            const auto blank = !narrow && !fragment_ ? scroll_detail::infer_blank_displacement(
                *previous_, lost_->frame, fixed_, prediction, insets, continuing) : std::nullopt;
            if (blank) return reconnect(*blank, nullptr, *stable);
            if ((continuing || (fragment_ && (fragment_->following || fragment_->candidate))) &&
                !insets.left && !insets.right && !stable->stationary_page && !stable->panels[0] && !stable->panels[1]) {
                if (const auto detached = extend_fragment(current, stable->displacement)) {
                    if (*detached != ScrollStep::Limit) lost_.emplace(UnplacedFrame{std::move(current)});
                    return *detached;
                }
            }
        }
    }
    if (fragment_) leave_fragment(!known.unresolved && !conflicting);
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
    if (step != ScrollStep::LostOverlap) sidebar_fling_.reset();
    const bool aligned = step != ScrollStep::LostOverlap && step != ScrollStep::Limit;
    if (aligned && fragment_) leave_fragment(false);
    if (aligned != edge_aligned_) ++edge_revision_;
    if (!aligned) {
        scrollbar_edge_.reset();
        initial_edge_.reset();
        // A read during a whole-window repaint can be unplaceable even
        // though the next frame returns to the original edge. Preserve
        // only the manual mark, never treat this frame as aligned.
        if (step != ScrollStep::LostOverlap || !whole_view_ || !lost_ || fragment_ ||
            !edge_push_ || edge_push_->visual) cancel_edge_push();
    }
    edge_aligned_ = aligned;
}

ScrollStep ScrollStitcher::commit(Frame frame, int offset, const scroll_detail::Match* alignment,
                                  scroll_detail::ContextTravel* travel, const scroll_detail::ContextRows* band, int previous_extra) {
    const Image* capture = band ? &band->source : nullptr;
    const Image* gap = travel && !travel->gap.empty() ? &travel->gap : nullptr;
    const int first = std::min(span_.first, offset), last = std::max(span_.last, offset);
    if (exceeds_limit(offset)) return ScrollStep::Limit;
    const int body_start = fixed_.top, body_end = height_ - fixed_.bottom;
    const int old_body_end = body_end + previous_extra;
    int visible_top = alignment ? std::max(body_start, alignment->incoming_top) : body_start;
    if (whole_view_ && travel) visible_top = std::max(visible_top, travel->header.covered);
    Rect revealed{};
    if (whole_view_ && body_start && first < span_.first && position_ == span_.first && has_scrolled_ &&
        alignment && alignment->displacement == offset - position_ && alignment->fixed.top == body_start &&
        !travel && !previous_is_reconstructed_ && !fragment_ && (edge_aligned_ || visible_top == body_start) &&
        floating_overlays_.empty() && obscured_.empty()) {
        const auto insets = panels_.insets(width_, position_ + body_start, position_ + body_end);
        revealed = scroll_detail::revealed_header_rows(*previous_, frame, *alignment, insets);
        if (!revealed.empty()) visible_top = body_start;
    }
    if (!travel && (offset + body_end <= span_.first + body_start || offset + visible_top >= span_.last + old_body_end))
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
        // The reconstructed viewport ends at the restored boundary. Only
        // reuse a heading measured at precisely that previous position.
        const int prior_top = position_ == span_.last && last > span_.last ? previous_visible_top_ : body_start;
        undo_.push_back({span_, panels_.snapshot(), last_extension_, prior_top});
        if (travel && travel->visible_suffix && position_ == span_.last && offset > position_)
            undo_.back().suffix = {offset - position_, travel->panels, travel->directory_end};
        undo_.back().corner_notice = corner_notice_;
        last_extension_ = first < span_.first ? ScrollEdge::Start : ScrollEdge::End;
    }
    const bool assembled = travel && !travel->extension.empty();
    const auto new_rows = [&](int from, int end) {
        if (assembled) {
            const int start = offset < position_ ? offset + travel->extension_top : position_ + body_end;
            if (end - from == travel->extension.height() && from == start) return std::move(travel->extension);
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
        // The former fixed prefix now shows the start of the document.
        if (travel && fixed_.top && travel->directory_heads[0] && travel->directory_heads[1]) {
            undo_.back().previous_header = std::exchange(header_, frame.image.crop({0, 0, width_, fixed_.top}));
        }
        strips_.emplace(first + body_start, new_rows(first + body_start, span_.first + body_start));
        remember_strip(offset, first + body_start, span_.first + body_start);
    }
    if (last > span_.last) {
        const int old_end = span_.last + old_body_end;
        if (!travel) refresh_footer(frame.image, undo_.back());
        const int new_end = last + height_ - fixed_.bottom;
        strips_.emplace(old_end, new_rows(old_end, new_end));
        remember_strip(offset, old_end, new_end);
    }
    scroll_detail::ScrollPanels::BoundaryRows boundary{};
    if (capture && context_ && fixed_.bottom && travel && travel->header.travel > body_end) {
        // The footer leaves a shorter piece of the menu than its travel.
        // The aligned window above it still contains the whole prefix.
        const int row = context_->selection.top + body_end - travel->header.travel;
        if (row >= 0) boundary.original = {capture->row(row), static_cast<size_t>(width_) * travel->header.travel};
    }
    if (capture && context_ && !fixed_.bottom && !previous_is_reconstructed_) {
        if (extends && !fixed_.top && !fragment_ && !lost_ && context_->position == position_ &&
            edge_aligned_ && obscured_.empty() && floating_overlays_.empty())
            panels_.reveal_article(context_->view(band->source_band()), *band, offset - position_);
        const int row = context_->selection.bottom;
        if (row < capture->height()) {
            const auto width = static_cast<size_t>(width_);
            boundary = {{context_->image.row(row), width}, {capture->row(row), width}};
            if (!fixed_.top && context_->position == position_ && edge_aligned_ && !fragment_) {
                boundary.prior = &*context_;
                boundary.next = band;
            }
            if (travel && travel->header.original_rows > 0 && travel->header.original_rows <= context_->image.height() - row)
                boundary.original = {context_->image.row(row), width * travel->header.original_rows};
        }
    }
    if (travel && travel->moving_background) {
        panels_.extend_background(span_.last + body_end, last + body_end);
    } else if (travel && (travel->panels.left || travel->panels.right)) {
        panels_.observe_context(*previous_, frame, fixed_, position_, offset, first < span_.first ? std::optional(first) : std::nullopt,
                                *travel, boundary);
    } else {
        const int hidden = alignment && alignment->incoming_top == alignment->overlap_top && !previous_is_reconstructed_
            ? shared_header_rows(previous_->image, frame.image, body_start, previous_visible_top_, visible_top) : 0;
        panels_.observe(*previous_, frame, fixed_, alignment ? alignment->panels : scroll_detail::PanelGaps{}, position_, offset,
                        {0, span_.first + body_start, width_, span_.last + old_body_end}, {0, first + body_start, width_, last + height_ - fixed_.bottom},
                        strips_, boundary, hidden);
    }
    if (extends) {
        // Save only the overwritten pixels. Directory and animation repairs
        // share one undo budget, independent of the number of captured rows.
        if (travel && !travel->corner_patch.empty())
            repaint_illustration(travel->corner_patch, capture ? *capture : frame.image,
                                 capture ? context_->selection.top : 0, offset, false);
        else if (!revealed.empty()) repaint_illustration(revealed, frame.image, 0, offset, false);
        else repair_illustration(frame, offset, travel, capture, alignment && visible_top == body_start);
        remember_scrollbar(frame, offset);
        account_latest_undo();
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
    if (!assembled && !frame.reflowed && !previous_extra) repair_overlap(frame, offset, visible_top);
    if (whole_view_ && edge_push_ && !extends && offset != position_ &&
        (edge_push_->start.edge == ScrollEdge::End ? offset < position_ : offset > position_))
        restore_rebound_margin(frame.image, previous_->image, 0, offset, offset - position_);
    if (offset != position_) {
        motion_ = offset - position_;
        ++edge_revision_;
    }
    position_ = offset;
    previous_visible_top_ = visible_top;
    previous_is_reconstructed_ = false;
    restored_sides_ = {};
    previous_.emplace(std::move(frame));
    return extends ? ScrollStep::Extended : ScrollStep::Revisited;
}

void ScrollStitcher::account_latest_undo() {
    auto& saved = undo_.back();
    undo_pixel_bytes_ -= saved.retained_bytes;
    saved.retained_bytes = panels_.replaced_bytes(saved.panels) + saved.previous_picture.pixels().size_bytes()
                         + saved.previous_header.pixels().size_bytes() + saved.previous_footer.pixels().size_bytes();
    undo_pixel_bytes_ += saved.retained_bytes;
    limit_undo();
}

void ScrollStitcher::limit_undo() {
    // A stretch can arrive one physical pixel at a time. Temporarily
    // reserve one entry per possible overshoot row while the gesture
    // settles, still charging all saved pixels to the same budget.
    const size_t limit = 100u + (edge_push_ ? static_cast<size_t>(edge_allowance()) : 0u);
    while (undo_.size() > limit || (undo_.size() > 1 && undo_pixel_bytes_ > undo_pixel_budget)) {
        undo_pixel_bytes_ -= undo_.front().retained_bytes;
        undo_.pop_front();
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
            if (hole.empty() || panels_.retains_button(previous_->image, frame.image, strip.offset + fixed_.top, body, area) ||
                std::any_of(obscured_.begin(), obscured_.end(),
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
        // The composite holds one notice in the bottom viewport. At a
        // restored earlier position the real window still shows it too.
        if (whole_view_ && offset != span_.last && y >= corner_notice_.top && y < corner_notice_.bottom) {
            if (const auto* tail = body_row(y + span_.last))
                std::copy_n(tail + corner_notice_.left, corner_notice_.width(), output.row(y) + corner_notice_.left);
        }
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
    removed_view_.reset();
    sticky_context_.reset();
    sidebar_fling_.reset();
    scrollbar_edge_.reset();
    cancel_edge_push();
    if (fragment_length()) {
        undo_fragment();
        lost_.reset();
        return true;
    }
    fragment_.reset();
    const auto retained_span = undo_.back().span;
    retain_removed_view(undo_.back());
    if (whole_view_ && !previous_is_reconstructed_ && previous_ && position_ == span_.last &&
        retained_span.last < span_.last && motion_ > 0) {
        const size_t retained = undo_pixel_bytes_ - undo_.back().retained_bytes;
        const size_t available = undo_pixel_budget - std::min(retained, undo_pixel_budget);
        restored_sides_ = panels_.background_sides(previous_->image, position_, available);
    }
    if (retained_span.first != span_.first) reached_start_ = {};
    if (retained_span.last != span_.last) reached_end_ = {};
    span_ = retained_span;
    last_extension_ = undo_.back().edge;
    corner_notice_ = undo_.back().corner_notice;
    restore_illustration(undo_.back());
    restore_bars(undo_.back());
    previous_visible_top_ = std::max(fixed_.top, undo_.back().previous_visible_top);
    panels_.restore(std::move(undo_.back().panels));
    undo_pixel_bytes_ -= undo_.back().retained_bytes;
    undo_.pop_back();
    retain_body_span();
    floating_overlays_.clear();
    position_ = std::clamp(position_, span_.first, span_.last);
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

} // namespace wsnip
