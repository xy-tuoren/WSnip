#include "core/scroll_stitcher.hpp"

#include <cstdlib>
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

// Two different updates can both be newer than the last read. A narrow
// strip that was previously moving with the article must not be processed
// as a fading scrollbar if it now shows a different scroll position.
bool ScrollStitcher::mixed_scroll_positions(const Image& frame, Rect selected) const {
    constexpr int rim = 8;
    if (!edge_aligned_ || !previous_ || previous_is_reconstructed_ || !context_ || !undo_context_ ||
        fixed_.top || fixed_.bottom || fragment_ || width_ < 64 || height_ < 96 ||
        context_->position != position_ || undo_context_->position == position_) return false;
    const auto box = scroll_axes(selected, axis_);
    if (box != context_->selection || box != undo_context_->selection || box.left || box.width() != width_ ||
        box.height() != height_ || scroll_axes(frame.bounds(), axis_) != context_->image.bounds() ||
        undo_context_->image.bounds() != context_->image.bounds()) return false;
    const int last_step = position_ - undo_context_->position;
    if (height_ - std::abs(last_step) < 48) return false;
    const auto sides = panels_.repair_insets(width_, position_, position_ + height_);
    const auto& old = previous_->image;
    const auto pair = [](uint32_t a, uint32_t b) { return static_cast<uint64_t>(a) << 32 | b; };
    const auto stored = [&](int x, int y) { return pair(old.row(y)[x], old.row(y)[x + 1]); };
    const auto read = [&](int x, int y) {
        const int at = box.top + y;
        return axis_ == ScrollAxis::Horizontal ? pair(frame.row(x)[at], frame.row(x + 1)[at])
                                               : pair(frame.row(at)[x], frame.row(at)[x + 1]);
    };
    // Each probe must identify a unique translation across the whole
    // shared column. Bound repeated-pattern candidates on uniform pages.
    const auto shift = [&](int x) -> std::optional<int> {
        const int reach = (height_ - 2 * rim) / 3;
        const int first = rim + reach, last = height_ - first;
        int pivot = first, transitions = 0;
        auto prior = read(x, first);
        for (int y = first + 1; y < last; ++y) {
            const auto p = read(x, y);
            if (p != prior) {
                pivot = y;
                if (++transitions >= 6) break;
            }
            prior = p;
        }
        if (transitions < 6) return {};
        const auto anchor = read(x, pivot);
        const auto matches_shift = [&](int dy) {
            const int begin = rim + std::max(0, -dy), end = height_ - rim - std::max(0, dy);
            for (int y = begin; y < end; ++y) if (stored(x, y + dy) != read(x, y)) return false;
            return true;
        };
        std::optional<int> result;
        int attempts = 0;
        for (int dy = -reach; dy <= reach; ++dy) {
            if (stored(x, pivot + dy) != anchor || stored(x, pivot + dy - 1) != prior) continue;
            if (++attempts > 24) return {};
            if (!matches_shift(dy)) continue;
            if (result) return {};
            result = dy;
        }
        return result;
    };
    for (bool right : {false, true}) {
        if ((right ? sides.right : sides.left) > 0) continue;
        const int outer = right ? width_ - 2 : 0;
        const int inner = right ? outer - rim : rim;
        const auto edge = shift(outer);
        if (!edge) continue;
        const auto article = shift(inner);
        if (!article || *article == *edge || shift(width_ / 2) != article) continue;
        const int start = rim + std::max(0, -last_step), end = height_ - rim - std::max(0, last_step);
        bool moved = true;
        for (int y = start; y < end && moved; ++y) {
            const auto* row = undo_context_->image.row(box.top + y + last_step);
            moved = pair(row[outer], row[outer + 1]) == stored(outer, y) &&
                    pair(row[inner], row[inner + 1]) == stored(inner, y);
        }
        if (moved) return true;
    }
    return false;
}

// A desktop read can present an excluded outline or one side of
// the viewport before the rest. Request a fresh read before committing.
bool ScrollStitcher::needs_border_resample(const Image& frame, Rect selected) const {
    constexpr int rim = 8;
    const bool horizontal = axis_ == ScrollAxis::Horizontal;
    const Rect box = scroll_axes(selected, axis_);
    if (!previous_ || previous_is_reconstructed_ || !edge_aligned_ || fragment_ ||
        std::min(box.width(), box.height()) < 48 || intersect(frame.bounds(), selected) != selected) return false;
    const Image* source = nullptr;
    if (context_ && context_->position == position_ && context_->selection == box) source = &context_->image;
    else if (!context_ && frame.bounds() == selected) source = &previous_->image;
    if (!source || source->bounds() != scroll_axes(frame.bounds(), axis_) || box.left || box.right != source->width())
        return false;

    const auto& prior = *source;
    const int w = box.width(), h = box.height();
    const auto pixel = [&](int x, int y) {
        return horizontal ? frame.row(x)[box.top + y] : frame.row(box.top + y)[x];
    };
    // A blank edge next to ink is often normal line spacing. Check that
    // the blank continues outside the crop and look for the same transition
    // in the previous article before requesting an extra read.
    const auto clipped_line = [&](int depth, bool end) {
        const int available = end ? prior.height() - box.bottom : box.top;
        if (available < 2) return false;
        const int sign = end ? -1 : 1, outer = end ? h - 1 : 0;
        const int left = w / 3, right = w - left;
        const int outside = std::min(available, depth <= 2 ? 2 : rim);
        for (int k = 1; k <= outside; ++k) {
            const int y = outer - k * sign;
            for (int x = left; x < right; ++x) if (pixel(x, y) != prior.row(box.top + y)[x]) return false;
        }
        constexpr int reach = 24;
        // The first difference can be a stroke turning into paper. Find
        // a textured row first, then verify every intervening row.
        int mark = depth;
        for (; mark <= reach; ++mark) {
            const int row = outer + mark * sign;
            const auto color = pixel(left, row);
            int x = left + 1;
            while (x < right && pixel(x, row) == color) ++x;
            if (x < right) break;
        }
        if (mark > reach) return false;
        const int step = std::max(1, (right - left) / 24);
        for (int y = 0; y < prior.height(); ++y) {
            if (y + sign * reach < 0 || y + sign * reach >= prior.height()) continue;
            const auto same = [&](int offset) {
                const auto* old = prior.row(y + offset * sign);
                for (int x = left; x < right; x += step)
                    if (pixel(x, outer + offset * sign) != old[x]) return false;
                return true;
            };
            if (!same(mark) || !same(0) || !same(reach)) continue;
            int offset = 1;
            while (offset < reach && same(offset)) ++offset;
            if (offset == reach) return false;
        }
        return true;
    };
    enum class Edge { Flat, Still, Changed, Split };
    const auto inspect = [&](bool columns, bool end) {
        const int length = columns ? h : w, depth = columns ? w : h;
        // The center is less likely to contain a fixed directory.
        const int inset = columns ? rim : w / 4;
        int transitions = 0;
        for (int i = 0; i <= rim; ++i) {
            const int side = end ? depth - 1 - i : i;
            auto color = columns ? prior.row(box.top + inset)[side] : prior.row(box.top + side)[inset];
            int edges = 0;
            for (int j = inset; j < length - inset; ++j) {
                const int x = columns ? side : j, y = columns ? j : side;
                const auto old = prior.row(box.top + y)[x];
                if (old != pixel(x, y)) {
                    // One or two dividers can cross every blank line in a document.
                    if (transitions >= 8 || (!transitions && i && !columns && clipped_line(i, end))) return Edge::Split;
                    return Edge::Changed;
                }
                edges += old != color;
                color = old;
            }
            transitions = std::max(transitions, edges);
        }
        return transitions >= 8 ? Edge::Still : Edge::Flat;
    };
    // A rim that stayed in place throughout the previous verified
    // movement can belong to a toolbar or a directory.
    const auto stationary = [&](bool columns, bool end) {
        if (!columns && (end ? fixed_.bottom : std::max(fixed_.top, previous_visible_top_)) > rim) return true;
        if (columns) {
            const auto sides = panels_.insets(w, position_, position_ + h);
            if ((end ? sides.right : sides.left) > rim) return true;
        }
        if (!undo_context_ || !context_ || undo_context_->position == position_ ||
            undo_context_->selection != box || undo_context_->image.bounds() != prior.bounds()) return false;
        const int top = box.top, bottom = box.bottom;
        const Rect area = columns
            ? Rect{end ? w - rim - 1 : 0, top + rim, end ? w : rim + 1, bottom - rim}
            : Rect{w / 4, end ? bottom - rim - 1 : top, w - w / 4, end ? bottom : top + rim + 1};
        return matches(undo_context_->image, prior, area, {});
    };
    bool changed = false;
    const auto split = [&](bool columns) {
        const auto a = inspect(columns, false), b = inspect(columns, true);
        changed |= a >= Edge::Changed || b >= Edge::Changed;
        return a == Edge::Split || b == Edge::Split ||
               (a == Edge::Still && b == Edge::Changed && !stationary(columns, false)) ||
               (b == Edge::Still && a == Edge::Changed && !stationary(columns, true));
    };
    const bool rows_split = split(false), columns_split = split(true);
    if (!changed) return false;
    const Rect middle{w / 4, box.top + rim, w - w / 4, box.bottom - rim};
    if (matches(prior, frame, scroll_axes(middle, axis_), {}, horizontal)) return true;
    if (!rows_split && !columns_split) return mixed_scroll_positions(frame, selected);
    const auto aligned = [&](int dy) {
        const Rect overlap{columns_split ? 0 : middle.left, rows_split ? std::max(box.top, -dy) : middle.top,
                           columns_split ? w : middle.right, rows_split ? std::min(box.bottom, prior.height() - dy) : middle.bottom};
        return matches(prior, frame, scroll_axes(overlap, axis_), horizontal ? Point{dy, 0} : Point{0, dy}, horizontal);
    };
    // A tiny real movement can leave part of a glyph identical. Its
    // translation must also account for the suspect edge.
    for (int d = 1; d <= rim; ++d) if (aligned(d) || aligned(-d)) return false;
    return true;
}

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
