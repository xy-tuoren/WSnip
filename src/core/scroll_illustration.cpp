#include "core/scroll_stitcher.hpp"

#include "core/scroll_motion.hpp"

#include <algorithm>
#include <cstdlib>
#include <iterator>

namespace wsnip {

void ScrollStitcher::repair_illustration(const Frame& frame, int offset, const scroll_detail::ContextTravel* travel,
                                         const Image* capture, bool aligned) {
    if (previous_is_reconstructed_ || position_ != (offset > span_.last ? span_.last : span_.first)) return;
    const int dy = offset - position_;
    if (travel && !travel->illustration.empty()) {
        // Convert selection-relative rows to the source that saw the whole
        // picture. In the previous capture these rows are displaced by dy.
        const bool prior = travel->use_previous_picture;
        if (prior && !context_) return;
        const bool full_capture = context_ && (prior || capture);
        const Image& source = prior ? context_->image : full_capture ? *capture : frame.image;
        const int top = full_capture ? context_->selection.top : 0;
        repaint_illustration(travel->illustration, source, prior ? top + dy : top, offset, prior);
        return;
    }

    // Normal matches already have enough text to establish the displacement.
    // Only inspect a possible animation if the center changed right at the cut.
    const Rect body{0, fixed_.top, width_, height_ - fixed_.bottom};
    if (!aligned || !floating_overlays_.empty() || !obscured_.empty() || std::abs(dy) >= body.height()) return;
    const int y = dy > 0 ? body.bottom - 1 : body.top;
    const auto* middle = previous_->image.row(y) + width_ / 4;
    if (std::equal(middle, middle + width_ / 2, frame.image.row(y - dy) + width_ / 4)) return;
    const auto panels = panels_.insets(width_, position_ + body.top, position_ + body.bottom);
    Rect patch{};
    const auto verified = scroll_detail::illustrated_step({previous_->image, body}, {frame.image, body}, panels, dy, &patch);
    if (verified == dy && !patch.empty()) repaint_illustration(patch.offset(0, body.top), frame.image, 0, offset, false);
}

void ScrollStitcher::repaint_illustration(Rect area, const Image& source, int source_top, int offset, bool keep_previous) {
    const auto pixels = area.offset(0, source_top);
    if (intersect(source.bounds(), pixels) != pixels) return;
    const bool append = offset > span_.last;
    // The verified rectangle can continue into a gap between selections.
    // Use the incoming frame there as well, without retaining the gap for undo.
    const auto patch = area.offset(0, offset);
    const Rect old{0, span_.first + fixed_.top, width_, span_.last + height_ - fixed_.bottom};
    if (append ? patch.bottom < old.bottom : patch.top > old.top) return;
    const auto changed = intersect(old, patch);
    const Rect document{0, std::min(span_.first, offset) + fixed_.top, width_,
                        std::max(span_.last, offset) + height_ - fixed_.bottom};
    auto write = intersect(document, patch);
    auto& saved = undo_.back();
    if (keep_previous) {
        // The old capture also sees the far edge. Complete that frame only
        // if its portion of the illustration still matches the canvas.
        for (int y = changed.top; y < changed.bottom; ++y) {
            const auto* row = body_row(y);
            const auto* first = source.row(y - offset + source_top) + changed.left;
            if (!row || !std::equal(first, first + changed.width(), row + changed.left)) return;
        }
        if (append) write.top = std::max(write.top, old.bottom);
        else write.bottom = std::min(write.bottom, old.top);
    } else if (!changed.empty()) {
        if (static_cast<size_t>(changed.width()) * changed.height() > undo_pixel_budget / sizeof(uint32_t)) return;
        saved.picture_origin = {changed.left, changed.top};
        saved.previous_picture = Image(changed.width(), changed.height());
    }
    for (int y = write.top; y < write.bottom; ++y) {
        auto& [first, strip] = *std::prev(strips_.upper_bound(y));
        auto* row = strip.row(y - first) + write.left;
        if (y >= changed.top && y < changed.bottom) std::copy_n(row, changed.width(), saved.previous_picture.row(y - changed.top));
        std::copy_n(source.row(y - offset + source_top) + write.left, write.width(), row);
    }
}

void ScrollStitcher::restore_illustration(const UndoStep& step) {
    if (step.previous_picture.empty()) return;
    for (int i = 0; i < step.previous_picture.height(); ++i) {
        const int y = step.picture_origin.y + i;
        auto& [first, strip] = *std::prev(strips_.upper_bound(y));
        std::copy_n(step.previous_picture.row(i), step.previous_picture.width(), strip.row(y - first) + step.picture_origin.x);
    }
}

} // namespace wsnip
