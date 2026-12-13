#include "core/scroll_stitcher.hpp"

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
    return ingest_view(std::move(pixels), false);
}

std::optional<int> ScrollStitcher::continued_motion(const Image& pixels, const Image* capture, Rect alignment) const {
    if (!motion_ || !edge_aligned_ || !previous_ || previous_is_reconstructed_ || fixed_.top || fixed_.bottom ||
        lost_ || fragment_ || sticky_context_ || !floating_overlays_.empty() || !obscured_.empty() ||
        previous_->image.bounds() != pixels.bounds()) return {};
    const auto panels = panels_.repair_insets(width_, position_, position_ + height_);
    if (panels.left || panels.right) return {};
    if (!capture) return scroll_detail::continued_translation(previous_->image, pixels, pixels.bounds(), motion_);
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
    const bool initial_span = span_.first == span_.last;
    const auto insets = panels_.insets(width_, position_ + fixed_.top, position_ + height_ - fixed_.bottom);
    auto next = scroll_detail::match(*previous_, current, fixed_, motion_, initial_span, insets, floating_overlays_);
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
        if (auto verified = check_context(current, *probe, next, insets, conflicting)) {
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
    bool advanced = false;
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
    if (!aligned) {
        scrollbar_edge_.reset();
        initial_edge_.reset();
        cancel_edge_push();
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
    const int visible_top = alignment ? std::max(body_start, alignment->incoming_top) : body_start;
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
        undo_.push_back({span_, panels_.snapshot(), last_extension_});
        last_extension_ = first < span_.first ? ScrollEdge::Start : ScrollEdge::End;
    }
    const bool assembled = travel && !travel->extension.empty();
    const auto new_rows = [&](int from, int end) {
        if (assembled) {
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
    if (capture && context_ && !fixed_.bottom && !previous_is_reconstructed_) {
        if (extends && !fixed_.top && !fragment_ && !lost_ && context_->position == position_ &&
            edge_aligned_ && obscured_.empty() && floating_overlays_.empty())
            panels_.reveal_article(context_->view(band->source_band()), *band, offset - position_);
        const int row = context_->selection.bottom;
        if (row < capture->height()) {
            const auto width = static_cast<size_t>(width_);
            boundary = {{context_->image.row(row), width}, {capture->row(row), width}};
            if (travel && travel->header.original_rows > 0 && travel->header.original_rows <= context_->image.height() - row)
                boundary.original = {context_->image.row(row), width * travel->header.original_rows};
        }
    }
    if (travel && (travel->panels.left || travel->panels.right)) {
        panels_.observe_context(*previous_, frame, fixed_, position_, offset, first < span_.first ? std::optional(first) : std::nullopt,
                                *travel, boundary);
    } else {
        panels_.observe(*previous_, frame, fixed_, alignment ? alignment->panels : scroll_detail::PanelGaps{}, position_, offset,
                        {0, span_.first + body_start, width_, span_.last + old_body_end}, {0, first + body_start, width_, last + height_ - fixed_.bottom},
                        strips_, boundary);
    }
    if (extends) {
        // Save only the overwritten pixels. Directory and animation repairs
        // share one undo budget, independent of the number of captured rows.
        repair_illustration(frame, offset, travel, capture, alignment && visible_top == body_start);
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

void ScrollStitcher::repair_overlap(const Frame& frame, int offset, int visible_top) {
    const int top = offset + visible_top;
    const int bottom = offset + height_ - fixed_.bottom;
    // A pinned menu covers the right edge of earlier document rows.
    // Treating its letters as a fading thumb corrupts the pixels needed
    // when the user undoes the step that first pinned this directory.
    const int rail = width_ - scroll_detail::scrollbar_start(width_);
    const bool has_menu = panels_.repair_insets(width_, top, bottom).right >= rail;
    const auto start = strips_.upper_bound(top);
    for (auto it = start == strips_.begin() ? start : std::prev(start); it != strips_.end() && it->first < bottom; ++it) {
        const auto section_top = std::max(top, it->first);
        const auto section_end = std::min(bottom, it->first + it->second.height());
        for (int y = section_top; y < section_end; ++y) {
            if (has_menu && panels_.repair_insets(width_, y, y + 1).right >= rail) continue;
            scroll_detail::clean_scrollbar(it->second.row(y - it->first), frame.image.row(y - offset), width_, polarity_);
        }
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
    scrollbar_edge_.reset();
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
    restore_illustration(undo_.back());
    restore_bars(undo_.back());
    panels_.restore(std::move(undo_.back().panels));
    undo_pixel_bytes_ -= undo_.back().retained_bytes;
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
        std::vector<uint32_t> pixels;
        pixels.reserve(static_cast<size_t>(width_) * length);
        for (int y = 0; y < length; ++y) {
            const auto start = pixels.size();
            if (const auto* row = output_row(y)) pixels.insert(pixels.end(), row, row + width_);
            else pixels.insert(pixels.end(), width_, 0xff000000u);
            for (const auto& panel : output_panels(y))
                if (!panel.pixels.empty()) std::copy(panel.pixels.begin(), panel.pixels.end(), pixels.data() + start + panel.x);
        }
        return Image::from_pixels(width_, length, std::move(pixels));
    }

    // Transpose directly into the final image. Write adjacent output pixels
    // together instead of walking the entire destination column by column.
    Image result(length, width_);
    constexpr int tile = 32;
    std::array<const uint32_t*, tile> rows{};
    for (int y = 0; y < length; y += tile) {
        const int count = std::min(length - y, tile);
        for (int i = 0; i < count; ++i) rows[i] = output_row(y + i);
        for (int x = 0; x < width_; ++x) {
            auto* destination = result.row(x) + y;
            for (int i = 0; i < count; ++i)
                if (rows[i]) destination[i] = rows[i][x];
        }
        for (int i = 0; i < count; ++i) {
            for (const auto& panel : output_panels(y + i))
                for (size_t x = 0; x < panel.pixels.size(); ++x)
                    result.row(panel.x + static_cast<int>(x))[y + i] = panel.pixels[x];
        }
    }
    return result;
}

} // namespace wsnip
