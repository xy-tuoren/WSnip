#include "core/scroll_stitcher.hpp"

#include <cstring>
#include <utility>

namespace wsnip {
namespace {
bool same_image(const Image& a, const Image& b) {
    return a.bounds() == b.bounds() && !a.empty() &&
           std::memcmp(a.row(0), b.row(0), a.pixels().size_bytes()) == 0;
}

// Compare the indicated pixels in screen coordinates. The stitcher stores horizontal selections transposed.
bool matches(const Image& reference, const Image& live, Rect area, Point shift, bool transposed = false) {
    const Rect source = transposed ? Rect{0, 0, reference.height(), reference.width()} : reference.bounds();
    if (source != live.bounds() || area.empty()) return false;
    for (int y = area.top; y < area.bottom; ++y) {
        const auto* row = live.row(y);
        if (transposed) {
            for (int x = area.left; x < area.right; ++x)
                if (reference.row(x + shift.x)[y + shift.y] != row[x]) return false;
        } else if (std::memcmp(reference.row(y + shift.y) + area.left + shift.x, row + area.left,
                               static_cast<size_t>(area.width()) * sizeof(uint32_t))) return false;
    }
    return true;
}

// Fixed browser chrome and sidebars can surround a short selection. Exclude only edges that stayed
// pixel-identical on screen. A popup or animation inside the moving article must still match the scroll.
Rect changed_bounds(const Image& a, const Image& b) {
    Rect changed{a.width(), a.height(), 0, 0};
    for (int y = 0; y < a.height(); ++y) {
        const auto first = a.row(y), next = b.row(y);
        if (!std::memcmp(first, next, static_cast<size_t>(a.width()) * sizeof(uint32_t))) continue;
        changed.top = std::min(changed.top, y);
        changed.bottom = y + 1;
        int left = 0, right = a.width();
        while (left < changed.left && first[left] == next[left]) ++left;
        while (right > changed.right && first[right - 1] == next[right - 1]) --right;
        changed.left = left;
        changed.right = right;
    }
    return changed;
}
} // namespace

std::optional<ScrollStep> ScrollStitcher::observe_capture(Image frame, Rect selected, bool active, Rect alignment) {
    if (!previous_ || !needs_idle_capture()) {
        if (previous_ && !active) return {};
        return ingest_capture(std::move(frame), selected, alignment);
    }
    const Image* anchor = nullptr;
    const bool transposed = axis_ == ScrollAxis::Horizontal;
    if (context_ && context_->selection == scroll_axes(selected, axis_)) anchor = &context_->image;
    else if (!context_ && selected == frame.bounds()) anchor = &previous_->image;
    const auto at_anchor = [&] { return anchor && matches(*anchor, frame, frame.bounds(), {}, transposed); };

    if (!active) {
        if (selected.empty() || intersect(selected, frame.bounds()) != selected || at_anchor()) idle_capture_.reset();
        else idle_capture_ = IdleCapture{std::move(frame), selected};
        return {};
    }
    if (idle_capture_ && idle_capture_->selection == selected && idle_capture_->image.bounds() == frame.bounds()) {
        // A wheel or key can arrive before its first repaint. Keep the candidate for that repaint.
        if (same_image(idle_capture_->image, frame)) return {};
        if (!at_anchor()) {
            ScrollStitcher trial(axis_, max_length_, max_pixels_);
            if (trial.ingest_capture(idle_capture_->image, selected, alignment) == ScrollStep::Started &&
                trial.ingest_capture(frame, selected, alignment) == ScrollStep::Extended) {
                const Point shift = axis_ == ScrollAxis::Vertical ? Point{0, trial.position()} : Point{trial.position(), 0};
                const auto moving = changed_bounds(idle_capture_->image, frame);
                const auto overlap = intersect(moving, moving.offset(-shift.x, -shift.y));
                if (matches(idle_capture_->image, frame, overlap, shift) &&
                    !(anchor && matches(*anchor, frame, overlap, shift, transposed))) {
                    *this = std::move(trial);
                    return ScrollStep::Extended;
                }
            }
        }
    }
    idle_capture_.reset();
    return ingest_capture(std::move(frame), selected, alignment);
}
} // namespace wsnip
