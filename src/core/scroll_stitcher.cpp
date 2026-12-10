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
    context_.reset();
    undo_context_.reset();
    return ingest_selection(std::move(pixels));
}

ScrollStep ScrollStitcher::ingest_capture(Image capture, Rect selected) {
    if (selected.empty() || intersect(capture.bounds(), selected) != selected) return ScrollStep::LostOverlap;
    if (selected == capture.bounds()) return ingest(std::move(capture));
    if (axis_ != ScrollAxis::Vertical || selected.left || selected.right != capture.width())
        return ingest(capture.crop(selected));
    auto pixels = capture.crop(selected);
    const bool same_geometry = context_ && context_->position == position_ && context_->selection == selected &&
        context_->image.bounds() == capture.bounds();
    std::optional<scroll_detail::ContextTravel> travel;
    if (same_geometry && !fixed_.top && !fixed_.bottom && floating_overlays_.empty() &&
        !equal_rows(context_->image.row(selected.top), pixels.row(0), selected.width() * selected.height())) {
        if (const auto insets = panels_.context_insets(context_->image, selected, position_)) {
            bool unresolved = false;
            if (!insets->left && !insets->right)
                travel = scroll_detail::tiled_gutter_travel(*context_, capture, unresolved);
            if (unresolved) return ScrollStep::LostOverlap;
            if (!travel) travel = scroll_detail::context_travel(*context_, capture, *insets, span_.first == span_.last);
        }
    }
    const auto step = travel ? commit(Frame(std::move(pixels)), position_ + travel->dy, nullptr, &*travel)
                             : ingest_selection(std::move(pixels));
    if (step != ScrollStep::LostOverlap && step != ScrollStep::Limit) {
        if (travel) lost_.reset();
        const auto gutters = travel ? travel->gutters : same_geometry && step == ScrollStep::Unchanged
            ? context_->gutters : scroll_detail::PanelInsets{};
        std::shared_ptr<const scroll_detail::GutterSeed> seed;
        if (same_geometry && (gutters.left || gutters.right)) {
            seed = context_->seed;
            if (!seed && !context_->position) seed = scroll_detail::remember_gutter_seed(*context_, gutters);
        }
        if (step == ScrollStep::Extended) undo_context_ = std::move(context_);
        context_ = scroll_detail::ContextSample{std::move(capture), selected, position_, gutters, std::move(seed)};
        if (travel && travel->original_phase) scroll_detail::refresh_gutter_seed(*context_);
    }
    return step;
}

ScrollStep ScrollStitcher::ingest_selection(Image pixels) {
    if (pixels.empty()) return ScrollStep::LostOverlap;
    if (axis_ == ScrollAxis::Horizontal) pixels = transpose(pixels);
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
    if (lost_ && equal_rows(pixels.pixels().data(), lost_->image.pixels().data(), width_ * height_))
        return ScrollStep::LostOverlap;

    Frame current(std::move(pixels));
    const bool initial_span = span_.first == span_.last;
    const auto insets = panels_.insets(width_, position_ + fixed_.top, position_ + height_ - fixed_.bottom);
    const auto next = scroll_detail::match(*previous_, current, fixed_, motion_, initial_span, insets, floating_overlays_);
    if (next) {
        if (next->stationary_page && floating_overlays_.empty()) {
            const bool recovered = lost_.has_value();
            lost_.reset();
            return recovered ? ScrollStep::Revisited : ScrollStep::Unchanged;
        }
        if (initial_span && next->displacement && (next->fixed.top || next->fixed.bottom)) configure_margins(next->fixed);
        const auto offset = position_ + next->displacement;
        lost_.reset();
        return commit(std::move(current), offset, &*next);
    }
    if (const auto known = find_nearby(current)) {
        lost_.reset();
        panels_.clear_candidates();
        return commit(std::move(current), *known);
    }
    if (lost_) {
        const auto stable = scroll_detail::match(*lost_, current, fixed_, motion_, false);
        if (stable && stable->overlap_top <= fixed_.top && std::abs(stable->displacement) >= 6) {
            const int prediction = signed_estimate(motion_, stable->displacement);
            if (const auto blank = scroll_detail::infer_blank_displacement(*previous_, *lost_, fixed_, prediction)) {
                auto gap = std::move(*lost_);
                lost_.reset();
                const auto first = commit(std::move(gap), position_ + *blank);
                if (first == ScrollStep::Limit || first == ScrollStep::LostOverlap) return first;
                const auto second = commit(std::move(current), position_ + stable->displacement, &*stable);
                return second == ScrollStep::Revisited && first == ScrollStep::Extended ? first : second;
            }
        }
    }
    lost_.emplace(std::move(current));
    return ScrollStep::LostOverlap;
}

ScrollStep ScrollStitcher::commit(Frame frame, int offset, const scroll_detail::Match* alignment,
                                  scroll_detail::ContextTravel* travel) {
    const Image* gap = travel ? &travel->gap : nullptr;
    const int first = std::min(span_.first, offset), last = std::max(span_.last, offset);
    const auto candidate = static_cast<uint64_t>(last - first) + height_;
    if (candidate > static_cast<uint64_t>(max_length_) || candidate * width_ > max_pixels_) return ScrollStep::Limit;
    const int body_start = fixed_.top, body_end = height_ - fixed_.bottom;
    const int visible_top = alignment ? std::max(body_start, alignment->incoming_top) : body_start;
    if (!gap && (offset + body_end <= span_.first + body_start || offset + visible_top >= span_.last + body_end))
        return ScrollStep::LostOverlap;
    // A bar that only appeared later can hide new rows during a prepend.
    // Keep the existing span until an unobscured frame can supply those pixels.
    if (first < span_.first && visible_top > body_start) {
        lost_.emplace(std::move(frame));
        return ScrollStep::LostOverlap;
    }
    const bool extends = first != span_.first || last != span_.last;
    if (extends) {
        undo_.push_back({span_, panels_.snapshot()});
        if (undo_.size() > 100) undo_.pop_front();
    }
    const bool tiled = travel && !travel->extension.empty();
    const auto new_rows = [&](int from, int end) {
        if (tiled) {
            const int start = offset < position_ ? offset : position_ + height_;
            if (from == start && end - from == travel->extension.height()) return std::move(travel->extension);
            return travel->extension.crop({0, from - start, width_, end - start});
        }
        if (!gap || (from >= offset && end <= offset + height_))
            return frame.image.crop({0, from - offset, width_, end - offset});
        Image strip(width_, end - from);
        const int gap_start = std::min(offset, position_) + height_;
        for (int row = from; row < end; ++row) {
            const auto source = row >= offset && row < offset + height_ ? frame.image.row(row - offset) : gap->row(row - gap_start);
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
    if (travel && (travel->panels.left || travel->panels.right)) {
        panels_.observe_context(*previous_, position_, offset, travel->panels);
    } else {
        panels_.observe(*previous_, frame, fixed_, alignment ? alignment->panels : scroll_detail::PanelGaps{}, position_, offset,
                        {0, span_.first + body_start, width_, span_.last + body_end}, {0, first + body_start, width_, last + body_end});
    }
    span_ = {first, last};
    if (alignment) repair_floating_overlays(frame, offset, visible_top);
    else floating_overlays_.clear();
    if (!tiled) repair_overlap(frame, offset, visible_top);
    if (offset != position_) motion_ = offset - position_;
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
    const auto insets = panels_.insets(width_, std::min(position_, offset) + fixed_.top,
                                      std::max(position_, offset) + bottom);
    const Rect body{insets.left, fixed_.top, width_ - insets.right, bottom};
    const Rect before = intersect(body, {0, previous_visible_top_, width_, bottom});
    const Rect after = intersect(body, {0, visible_top, width_, bottom});
    const int dy = offset - position_;
    auto detected = scroll_detail::stationary_overlays(*previous_, frame, dy, intersect(before, after));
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
    if (y < fixed_.top) return header_.row(y);
    const int body_end = span_.last - span_.first + height_ - fixed_.bottom;
    if (y >= body_end) return footer_.row(y - body_end);
    return body_row(y + span_.first);
}

std::array<scroll_detail::ScrollPanels::Row, 2> ScrollStitcher::output_panels(int y) const {
    const int body_end = span_.last - span_.first + height_ - fixed_.bottom;
    return y >= fixed_.top && y < body_end ? panels_.rows(y + span_.first)
                                           : std::array<scroll_detail::ScrollPanels::Row, 2>{};
}

std::optional<int> ScrollStitcher::find_nearby(const Frame& frame) const {
    if (span_.first >= span_.last) return {};
    const int w = scroll_detail::scrollbar_start(width_);
    int probe = -1, diversity = 0;
    const auto frame_top = fixed_.top;
    const auto frame_end = height_ - fixed_.bottom;
    const auto insets = panels_.insets(width_, span_.first + frame_top, span_.last + frame_end);
    const auto mask = scroll_detail::document_bands(width_, insets);
    for (int y = frame_top; y < frame_end; ++y) {
        int detail = 0;
        for (int band = 0; band < scroll_detail::bands; ++band)
            if (!mask || (mask & (1u << band))) detail += frame.rows[y][band].range;
        if (detail > diversity) { probe = y; diversity = detail; }
    }
    if (probe < 0 || diversity < 28) return {};
    const auto already_stored = [&](int doc_y, int frame_y) {
        const auto read = body_row(doc_y);
        if (!read) return false;
        const auto panels = panels_.insets(width_, doc_y, doc_y + 1);
        const int end = std::min(w, width_ - panels.right);
        const auto incoming = frame.image.row(frame_y);
        if (end - panels.left < width_ * 3 / 10) return equal_rows(read, incoming, w);
        return equal_rows(read + panels.left, incoming + panels.left, end - panels.left);
    };
    const int look = height_ * 2;
    const int low = std::max(span_.first, position_ - look);
    const int high = std::min(span_.last, position_ + look);
    const int expect = std::clamp(position_ + motion_, low, high);
    for (int deviation = 0; deviation <= std::max(expect - low, high - expect); ++deviation) {
        for (const int candidate : {expect - deviation, expect + deviation}) {
            if (candidate < low || candidate > high) continue;
            if (!already_stored(candidate + probe, probe)) continue;
            int differences = 0;
            for (int y = frame_top; y < frame_end; ++y) {
                if (!already_stored(candidate + y, y)) {
                    if (++differences > 1) break;
                }
            }
            if (differences <= 1) return candidate;
        }
    }
    return {};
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

bool ScrollStitcher::undo() {
    if (undo_.empty()) return false;
    span_ = undo_.back().span;
    panels_.restore(std::move(undo_.back().panels));
    undo_.pop_back();
    const Rect retained{0, span_.first + fixed_.top, width_, span_.last + height_ - fixed_.bottom};
    crop_body(retained.top, retained.bottom);
    for (auto& hole : obscured_) hole = intersect(hole, retained);
    std::erase_if(obscured_, [](Rect hole) { return hole.empty(); });
    for (auto& strip : recent_strips_) strip.added = intersect(strip.added, retained);
    std::erase_if(recent_strips_, [](const CapturedStrip& strip) { return strip.added.empty(); });
    floating_overlays_.clear();
    position_ = std::clamp(position_, span_.first, span_.last);
    previous_visible_top_ = fixed_.top;
    previous_is_reconstructed_ = true;
    previous_.emplace(known_frame(position_));
    context_.reset();
    if (undo_context_ && undo_context_->position == position_) context_ = std::move(undo_context_);
    undo_context_.reset();
    lost_.reset();
    motion_ = 0;
    return true;
}

Point ScrollStitcher::output_size() const {
    const int length = height_ + span_.last - span_.first;
    return axis_ == ScrollAxis::Vertical ? Point{width_, length} : Point{length, width_};
}

Rect ScrollStitcher::viewport_in_output() const {
    const int offset = position_ - span_.first;
    return {0, offset, width_, offset + height_};
}

ScrollPreview ScrollStitcher::preview(int cross_pixels, int along_pixels) const {
    ScrollPreview result;
    result.output_size = output_size();
    if (!previous_ || cross_pixels <= 0 || along_pixels <= 0) return result;
    const auto length = height_ + span_.last - span_.first;
    const int cross = std::min(width_, cross_pixels);
    const double scale = static_cast<double>(cross) / width_;
    const int rows = std::min(length, std::max(1, static_cast<int>(along_pixels / scale)));
    const Rect view = viewport_in_output();
    const int start = std::clamp(view.top + height_ / 2 - rows / 2, 0, length - rows);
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
    const int length = height_ + span_.last - span_.first;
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
