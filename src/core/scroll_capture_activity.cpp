#include "core/scroll_stitcher.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <utility>

namespace wsnip {
namespace {
bool same_image(const Image& a, const Image& b) {
    return a.bounds() == b.bounds() && !a.empty() &&
           std::memcmp(a.row(0), b.row(0), a.pixels().size_bytes()) == 0;
}

// Compare the indicated pixels in screen coordinates. The stitcher stores horizontal selections transposed.
bool matching_pixels(const Image& reference, const Image& live, Rect area, Point shift, bool transposed) {
    for (int y = area.top; y < area.bottom; ++y) {
        const auto* row = live.row(y);
        if (transposed) {
            for (int x = area.left; x < area.right; ++x)
                if (reference.row(x + shift.x)[y + shift.y] != row[x]) return false;
        } else if (std::memcmp(reference.row(y + shift.y) + (area.left + shift.x), row + area.left,
                               static_cast<size_t>(area.width()) * sizeof(uint32_t))) return false;
    }
    return true;
}

bool matches(const Image& reference, const Image& live, Rect area, Point shift, bool transposed = false) {
    const Rect source = transposed ? Rect{0, 0, reference.height(), reference.width()} : reference.bounds();
    return source == live.bounds() && !area.empty() && matching_pixels(reference, live, area, shift, transposed);
}

// A unique translation of a narrow probe rules out all other
// translations of the band. When the probe is ambiguous, widen it.
// Callers verify the entire band before rejecting a capture.
template<class Align>
std::optional<int> candidate_offset(Rect band, int reach, const Align& aligned) {
    const int x = band.left + band.width() / 2;
    const Rect seed{x - 8, band.top, x + 8, band.bottom};
    for (const Rect area : {seed, band}) {
        std::optional<int> distance;
        bool ambiguous = false;
        for (int dy = -reach; dy <= reach; ++dy) {
            if (!aligned(area, dy)) continue;
            if (distance) { ambiguous = true; break; }
            distance = dy;
        }
        if (!ambiguous) return distance;
    }
    return {};
}

// While the desktop is repainting, the top of a scan can already
// show the next view. A single discontinuity can look like a failed
// rebound, even when both positions are still close to the last one.
// Work in screen rows here, including for horizontal scrolling.
bool split_scan(const Image& prior, const Image& live, Rect article, ScrollAxis axis) {
    if (article.width() < 96 || article.height() < 144 || intersect(prior.bounds(), article) != article) return false;
    const bool horizontal = axis == ScrollAxis::Horizontal;
    const int reach = std::min(64, article.height() / (horizontal ? 4 : 5));
    article.top += reach;
    article.bottom -= reach;
    auto scan = scroll_axes(article, axis);
    const int side = scan.width() / 5, depth = std::min(40, scan.height() / 4);
    scan.left += side;
    scan.right -= side;
    const auto aligned = [&](Rect area, int dy) {
        return matches(prior, live, area, horizontal ? Point{dy, 0} : Point{0, dy}, horizontal);
    };
    Rect head{scan.left, scan.top, scan.right, scan.top + depth};
    Rect tail{scan.left, scan.bottom - depth, scan.right, scan.bottom};
    // One stationary region can be a real sticky header or split
    // pane. Only two independently moving views can veto a frame.
    if (aligned(head, 0) || aligned(tail, 0)) return false;
    const auto distance = [&](Rect& band, bool leading) -> std::optional<int> {
        if (!horizontal) return candidate_offset(band, reach, aligned);
        // A horizontal scroll can change position after just one screen
        // row. Probe the first changed row, keeping any blank margin in
        // the final comparison. A deeper probe could span both positions.
        for (int i = 0; i < depth; ++i) {
            const int y = leading ? band.top + i : band.bottom - 1 - i;
            const Rect row{band.left, y, band.right, y + 1};
            if (aligned(row, 0)) continue;
            if (leading) band.bottom = y + 1;
            else band.top = y;
            if (const auto offset = candidate_offset(row, reach, aligned)) return offset;
            // Repeated strokes in the center can match multiple offsets.
            // Widen to the full row that is safe at every candidate offset.
            return candidate_offset({article.top, y, article.bottom, y + 1}, reach, aligned);
        }
        return {};
    };
    const auto first = distance(head, true);
    if (!first || !*first) return false;
    const auto last = distance(tail, false);
    if (!last || !*last || *last == *first || !aligned(head, *first) || !aligned(tail, *last)) return false;
    // Require both translations to explain the entire shared strip.
    // The scan can change mid-row, but a second transition or a
    // conflicting block is not evidence of a partial presentation.
    int y = head.bottom;
    while (y < tail.top && aligned({scan.left, y, scan.right, y + 1}, *first)) ++y;
    return y + 1 >= tail.top || aligned({scan.left, y + 1, scan.right, tail.top}, *last);
}

// A shallow selection can contain fewer moving rows than a vertical
// probe needs. Look for an exact translation of the center, then test
// whether the outer strips belong to a different view.
// The search stays inside the previously verified moving article.
bool split_crop(const scroll_detail::ContextSample& previous, const scroll_detail::ContextSample& earlier,
                const Image& live, ScrollAxis axis) {
    const Rect box = previous.selection, body = previous.edge_body;
    const int w = box.width(), h = box.height(), step = previous.position - earlier.position;
    if (h < 48 || w < 64 || !step || body.left || body.right != w ||
        intersect(body, previous.image.bounds()) != body ||
        intersect(box.offset(0, step), earlier.image.bounds()) != box.offset(0, step)) return false;
    const int reach = std::min({64, h / 2, box.top - body.top, body.bottom - box.bottom});
    if (reach < 4) return false;
    const bool horizontal = axis == ScrollAxis::Horizontal;
    const auto aligned = [&](Rect area, int dy) {
        return matches(previous.image, live, scroll_axes(area, axis), horizontal ? Point{dy, 0} : Point{0, dy}, horizontal);
    };
    const int rim = std::min(16, h / 4);
    const Rect center{rim, box.top + rim, w - rim, box.bottom - rim};
    const auto distance = candidate_offset(center, reach, aligned);
    if (!distance) return false;
    const int dy = *distance;
    // Inspect only the perimeter until another displacement can
    // explain every changed rim. A caret or a one-pixel edit must
    // not trigger a full-crop comparison at every possible offset.
    const auto conflict = [&](Rect area) -> std::optional<Point> {
        for (Rect strip : {Rect{area.left, area.top, area.right, center.top},
                           Rect{area.left, center.bottom, area.right, area.bottom},
                           Rect{area.left, center.top, center.left, center.bottom},
                           Rect{center.right, center.top, area.right, center.bottom}}) {
            if (strip.empty() || aligned(strip, dy)) continue;
            for (int y = strip.top; y < strip.bottom; ++y) {
                const auto* ref = previous.image.row(y + dy);
                for (int x = strip.left; x < strip.right; ++x)
                    if (ref[x] != (horizontal ? live.row(x)[y] : live.row(y)[x])) return Point{x, y};
            }
        }
        return {};
    };
    auto pixel = conflict(box);
    if (!pixel) return false;

    // The outline may span two or four sides in a single update.
    // Peel only complete strips which match a single other position.
    // Any unaccounted pixel in the remaining crop vetoes the split.
    for (int other = -reach; other <= reach; ++other) {
        if (other == dy) continue;
        const auto [x, y] = *pixel;
        if (!aligned({x, y, x + 1, y + 1}, other)) continue;
        // Away from the corners the differing pixel can belong to
        // only one strip. Reject a coincidental color match first.
        if (x >= center.left && x < center.right && !aligned({0, y, w, y + 1}, other)) continue;
        if (y >= center.top && y < center.bottom && !aligned({x, center.top, x + 1, center.bottom}, other)) continue;
        Rect inside = box;
        while (inside.top < center.top && aligned({0, inside.top, w, inside.top + 1}, other)) ++inside.top;
        while (inside.bottom > center.bottom && aligned({0, inside.bottom - 1, w, inside.bottom}, other)) --inside.bottom;
        while (inside.left < center.left && aligned({inside.left, inside.top, inside.left + 1, inside.bottom}, other)) ++inside.left;
        while (inside.right > center.right && aligned({inside.right - 1, inside.top, inside.right, inside.bottom}, other)) --inside.right;
        if (inside.contains(*pixel)) continue;
        pixel = conflict(inside);
        if (!pixel) return aligned(center, dy) && matches(earlier.image, previous.image, box, {0, step});
    }
    return false;
}

// During a long vertical repaint, one end of a short crop can still
// belong to the old viewport. Only a previously moving area can rule
// out a fixed bar. On the first read, also recheck a possible new bar.
bool delayed_scan(const scroll_detail::ContextSample& previous, const scroll_detail::ContextSample* earlier,
                  const Image& live, bool first_read = false) {
    const auto& prior = previous.image;
    const auto box = previous.selection;
    const int w = box.width(), h = prior.height();
    if (w < 96 || h < box.height() * 3 || box.height() < 48 ||
        (earlier && (earlier->selection != box || earlier->image.bounds() != prior.bounds() ||
                     earlier->position == previous.position))) return false;

    // Probe away from side panels. Real scrolls usually reject both
    // stationary ends on their first row.
    constexpr int depth = 24;
    const int radius = box.height() * 2;
    const int low = std::max(0, box.top - radius), high = std::min(h, box.bottom + radius);
    const auto band = [&](int first, int end) { return Rect{w * 2 / 5, first, w - w * 2 / 5, end}; };
    const bool upper = matches(prior, live, band(low, low + depth), {});
    const bool lower = matches(prior, live, band(high - depth, high), {});
    if (upper == lower) return false;
    int cut = lower ? high - depth : low + depth;
    if (lower) while (cut > low && matches(prior, live, band(cut - 1, cut), {})) --cut;
    else while (cut < high && matches(prior, live, band(cut, cut + 1), {})) ++cut;
    // On the first gesture a fixed pane is plausible. Defer only a
    // sliver at the edge of the selection. Blank lines may put the
    // last change in the central columns just outside the selection.
    const int overlap = lower ? cut - box.top : box.bottom - cut;
    if (!earlier && !first_read && (std::abs(overlap) > depth / 2 || matches(prior, live, box, {}))) return false;
    // One split scan line may be mixed. All other lines on the moving
    // side must agree on the same non-zero displacement.
    const int first = lower ? low : cut + 1, end = upper ? high : cut - 1;
    if (end - first < depth * 2) return false;
    const int center = std::clamp(box.top + box.height() / 2, first + depth, end - depth);
    const auto probe = band(center - depth, center + depth);
    const auto still = lower ? band(cut, cut + depth) : band(cut - depth, cut);
    // Empty margins stay identical while text scrolls. Collect actual
    // strokes first, before searching the moving side for a translation.
    int rows[depth]{}, count = 0;
    for (int y = still.top; y < still.bottom; ++y) {
        const auto* row = prior.row(y) + still.left;
        if (!std::equal(row + 1, row + still.width(), row)) rows[count++] = y;
    }
    if (count < 6 || matches(prior, live, probe, {})) return false;
    if (earlier) {
        const int step = previous.position - earlier->position;
        const auto shared = unite(still, probe);
        if (intersect(shared, previous.edge_body) != shared || shared.top + step < 0 || shared.bottom + step > h ||
            !matches(earlier->image, prior, shared, {0, step}) || matches(earlier->image, prior, still, {})) return false;
    }
    const auto aligned = [&](Rect area, int dy) { return matches(prior, live, area, {0, dy}); };
    const int reach = std::min({512, h / 2, probe.top, h - probe.bottom});
    const auto dy = candidate_offset(probe, reach, aligned);
    if (!dy || !*dy || !aligned(band(std::max(first, -*dy), std::min(end, h - *dy)), *dy)) return false;
    int conflicts = 0;
    for (int i = 0; i < count; ++i) {
        const int y = rows[i];
        if (y + *dy >= 0 && y + *dy < h && !aligned(band(y, y + 1), *dy) && ++conflicts >= 6) return true;
    }
    return false;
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
// During automatic scrolling the newly exposed corner can be painted
// with only the page background. Check the extra rows beyond the old
// selection before accepting a blank patch in the new strip.
bool blank_corner(const scroll_detail::ContextSample& prior, const Image& frame, ScrollAxis axis) {
    const auto box = prior.selection;
    if (box.width() < 96 || box.height() < 144) return false;
    const bool horizontal = axis == ScrollAxis::Horizontal;
    const auto aligned = [&](Rect area, int dy) {
        return matches(prior.image, frame, scroll_axes(area, axis),
                       horizontal ? Point{dy, 0} : Point{0, dy}, horizontal);
    };
    const auto pixel = [&](int x, int y) { return horizontal ? frame.row(x)[y] : frame.row(y)[x]; };
    const int cx = box.left + box.width() / 2, cy = box.top + box.height() / 2;
    const Rect center{cx - 16, cy - 16, cx + 16, cy + 16};
    constexpr int side = 16;
    for (bool end : {false, true}) {
        const int outside = end ? prior.image.height() - box.bottom : box.top;
        if (outside < 8) continue;
        const int edge = end ? box.bottom - 1 : box.top;
        for (int x : {box.left, box.right - side}) {
            const auto paper = pixel(x, edge);
            const auto blank = [&](int first, int last) {
                for (int y = first; y < last; ++y)
                    for (int i = x; i < x + side; ++i) if (pixel(i, y) != paper) return false;
                return true;
            };
            if (!blank(end ? box.bottom - side : box.top, end ? box.bottom : box.top + side)) continue;
            const auto dy = candidate_offset(center, std::min(96, box.height() / 3), aligned);
            if (!dy || std::abs(*dy) < 8 || !aligned(center, *dy)) return false;
            if (end != (*dy > 0)) break;
            const int first = end ? box.bottom - *dy : box.top;
            const int last = end ? box.bottom : box.top - *dy;
            if (!blank(first, last)) continue;
            const int depth = std::min({side, outside, std::abs(*dy)});
            const int y = end ? box.bottom : box.top - depth;
            if (!aligned({cx - 16, y - *dy, cx + 16, y - *dy + depth}, *dy)) continue;
            int ink = 0;
            for (int row = y; row < y + depth; ++row)
                for (int i = x; i < x + side; ++i) ink += prior.image.row(row)[i] != paper;
            if (ink >= 12 && ink < depth * side / 2) return true;
        }
    }
    return false;
}

// Ignore the fixed pane or notice itself. Two disjoint areas of the
// previously moving article should not stop in different compositions.
// A real change in layout is admitted after the bounded repaint check.
bool split_panel_frame(const scroll_detail::ContextSample& prior, const Image& frame, ScrollAxis axis, Rect notice) {
    auto body = prior.edge_body;
    if (body.left == 0 && body.right == prior.image.width() && notice.empty()) return false;
    auto columns = body;
    if (!notice.empty()) {
        columns.bottom = std::min(columns.bottom, notice.top);
        if (notice.left < body.left + body.width() / 2) body.left = std::max(body.left, notice.right);
        else body.right = std::min(body.right, notice.left);
    }
    if (body.width() < 96 || body.height() < 96 || intersect(prior.image.bounds(), body) != body) return false;
    const auto same = [&](Rect area) {
        return matches(prior.image, frame, scroll_axes(area, axis), {}, axis == ScrollAxis::Horizontal);
    };
    // Compare the first textured line on each side independently so a
    // margin of plain paper, however wide, cannot imply a stationary edge.
    const auto stationary = [&](Rect line, Point step) -> std::optional<bool> {
        for (int depth = 0; depth < 24; ++depth, line = line.offset(step.x, step.y)) {
            if (!same(line)) return false;
            const auto paper = prior.image.row(line.top)[line.left];
            for (int y = line.top; y < line.bottom; ++y) {
                const auto* row = prior.image.row(y);
                if (std::any_of(row + line.left, row + line.right, [paper](auto c) { return c != paper; })) return true;
            }
        }
        return {};
    };
    const auto top = stationary({body.left, body.top, body.right, body.top + 1}, {0, 1});
    const auto bottom = stationary({body.left, body.bottom - 1, body.right, body.bottom}, {0, -1});
    if (top && bottom && *top != *bottom) return true;
    if (columns.height() < 32) return false;
    const auto left = stationary({columns.left, columns.top, columns.left + 1, columns.bottom}, {1, 0});
    const auto right = stationary({columns.right - 1, columns.top, columns.right, columns.bottom}, {-1, 0});
    return left && right && *left != *right;
}

// A short crop can stay unchanged while the surrounding rows move, both
// on the way out and on the return. Verify the overlap through the body
// known before the stretch. The sampler bounds the repaint wait.
bool uncertain_stretch(const scroll_detail::ContextSample& prior, const scroll_detail::ContextSample& origin,
                       const Image& frame, ScrollAxis axis) {
    const auto body = origin.edge_body;
    if (body.width() < 96 || body.height() < std::max(96, 2 * prior.selection.height()) ||
        intersect(body, prior.selection) != prior.selection || intersect(body, prior.image.bounds()) != body) return false;
    const bool horizontal = axis == ScrollAxis::Horizontal;
    const auto aligned = [&](Rect area, int dy) {
        return matches(prior.image, frame, scroll_axes(area, axis),
                       horizontal ? Point{dy, 0} : Point{0, dy}, horizontal);
    };
    if (aligned(body, 0)) return false;
    const int mid = body.top + body.height() / 2;
    const int reach = std::min(192, body.height() / 3);
    const auto dy = candidate_offset({body.left, mid - 12, body.right, mid + 12}, reach, aligned);
    if (!dy) return true;
    const auto overlap = intersect(body, body.offset(0, -*dy));
    if (!aligned(overlap, *dy)) return true;
    // Rows just revealed during the return are outside the previous
    // viewport, but may still be visible in the pre-gesture frame.
    const int shift = prior.position - origin.position + *dy;
    auto exposed = body;
    if (*dy < 0) exposed.bottom = overlap.top;
    else exposed.top = overlap.bottom;
    exposed = intersect(exposed, body.offset(0, -shift));
    return !exposed.empty() && !matches(origin.image, frame, scroll_axes(exposed, axis),
                                        horizontal ? Point{shift, 0} : Point{0, shift}, horizontal);
}
} // namespace

bool ScrollStitcher::uncertain_edge_frame(const Image& frame, Rect selected) const {
    if (!edge_aligned_ || !previous_ || previous_is_reconstructed_ || fragment_ ||
        intersect(frame.bounds(), selected) != selected) return false;
    if (context_) {
        if (!undo_context_ || fixed_.top || fixed_.bottom || context_->position != position_ ||
            context_->selection != scroll_axes(selected, axis_) || context_->image.bounds() != scroll_axes(frame.bounds(), axis_))
            return false;
        if (blank_corner(*context_, frame, axis_) || split_panel_frame(*context_, frame, axis_, corner_notice_)) return true;
        if (!edge_push_ || edge_push_->visual) return false;
        const auto& push = *edge_push_;
        const bool top = push.start.edge == ScrollEdge::Start;
        const int remaining = top ? push.extent - position_ : position_ - push.extent;
        const int retreat = top ? position_ - span_.first : span_.last - position_;
        const auto& origin = push.return_context ? *push.return_context : *undo_context_;
        return remaining > 0 && retreat >= 0 && remaining + retreat <= edge_allowance() &&
               origin.position == push.extent && origin.image.bounds() == context_->image.bounds() &&
               uncertain_stretch(*context_, origin, frame, axis_);
    }
    if (!edge_push_ || !whole_view_ || selected != frame.bounds() ||
        scroll_axes(selected, axis_) != previous_->image.bounds()) return false;
    const auto sides = panels_.repair_insets(width_, position_, position_ + height_);
    // Stay inside the moving body, away from the shadow of a fixed bar.
    const Rect body{sides.left + 4, std::max(previous_visible_top_, fixed_.top) + 4,
                    width_ - sides.right - 4, height_ - fixed_.bottom - 4};
    if (body.width() < 96 || body.height() < 144) return false;
    const bool horizontal = axis_ == ScrollAxis::Horizontal;
    const auto aligned = [&](Rect area, int dy) {
        return matches(previous_->image, frame, scroll_axes(area, axis_),
                       horizontal ? Point{dy, 0} : Point{0, dy}, horizontal);
    };
    // A partial refresh may leave a stationary half or just one stale
    // tile. Find a short, unique displacement and verify its overlap.
    // Stop at the first usable probe, even on a full-screen selection.
    const int reach = std::min(40, body.height() / 5);
    const int inset = std::clamp(body.width() / 8, 12, 24);
    for (int y : {body.top + reach, body.bottom - reach - 24}) {
        for (int x : {body.left + inset, body.right - inset}) {
            const Rect probe{x - 12, y, x + 12, y + 24};
            if (aligned(probe, 0)) continue;
            const auto shift = candidate_offset(probe, reach, aligned);
            if (!shift || !*shift || !aligned(probe, *shift)) continue;
            return !aligned(intersect(body, body.offset(0, -*shift)), *shift);
        }
    }
    return false;
}

// Two different updates can both be newer than the last read. A narrow
// strip that was previously moving with the article must not be processed
// as a fading scrollbar if it now shows a different scroll position.
bool ScrollStitcher::mixed_scroll_positions(const Image& frame, Rect selected) const {
    constexpr int rim = 8;
    if (!edge_aligned_ || !previous_ || previous_is_reconstructed_ || fragment_ || width_ < 64 || height_ < 48) return false;
    const auto box = scroll_axes(selected, axis_);
    const Image* prior = nullptr;
    if (context_ && context_->position == position_ && context_->selection == box) prior = &context_->image;
    else if (!context_ && frame.bounds() == selected) prior = &previous_->image;
    if (!prior || box.left || box.width() != width_ || box.height() != height_ ||
        prior->bounds() != scroll_axes(frame.bounds(), axis_) || intersect(prior->bounds(), box) != box) return false;
    const auto sides = panels_.repair_insets(width_, position_, position_ + height_);
    Rect article{sides.left, box.top + std::max(fixed_.top, previous_visible_top_),
                 width_ - sides.right, box.bottom - fixed_.bottom};
    if (context_ && height_ >= 144 && !fixed_.top && !fixed_.bottom &&
        intersect(context_->edge_body, article) == article) {
        // Look beyond a shallow crop only through previously confirmed
        // article rows. This leaves room to check a scan near either edge.
        article.top = std::max(context_->edge_body.top, article.top - 96);
        article.bottom = std::min(context_->edge_body.bottom, article.bottom + 96);
    }
    if (split_scan(*prior, frame, article, axis_)) return true;
    if (axis_ == ScrollAxis::Vertical && context_ &&
        delayed_scan(*context_, undo_context_ ? &*undo_context_ : nullptr, frame)) return true;
    if (!context_ || !undo_context_ || fixed_.top || fixed_.bottom || undo_context_->position == position_ ||
        box != undo_context_->selection || undo_context_->image.bounds() != prior->bounds()) return false;
    if (!sides.left && !sides.right && obscured_.empty() && floating_overlays_.empty() &&
        split_crop(*context_, *undo_context_, frame, axis_)) return true;
    const int last_step = position_ - undo_context_->position;
    if (height_ < 96 || height_ - std::abs(last_step) < 48) return false;
    const auto& old = previous_->image;
    const auto pair = [](uint32_t a, uint32_t b) { return static_cast<uint64_t>(a) << 32 | b; };
    const auto stored = [&](int x, int y) { return pair(old.row(y)[x], old.row(y)[x + 1]); };
    const auto read = [&](int x, int y) {
        const int at = box.top + y;
        return axis_ == ScrollAxis::Horizontal ? pair(frame.row(x)[at], frame.row(x + 1)[at])
                                               : pair(frame.row(at)[x], frame.row(at)[x + 1]);
    };
    // The article must have a unique displacement. On the rim we only
    // need to know whether that displacement is impossible and another
    // one fits. Repeated glyphs can admit more than one alternative.
    const auto shift = [&](int x, std::optional<int> article_step = {}) -> std::optional<int> {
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
        if (!transitions) return {};
        const auto anchor = read(x, pivot), before = read(x, pivot - 1);
        const auto matches_shift = [&](int dy, bool require_edges = true) {
            const int begin = rim + std::max(0, -dy), end = height_ - rim - std::max(0, dy);
            // Sparse text may supply a pivot but too few transitions in
            // the middle third. Require the same evidence across the
            // exact overlap before accepting a displacement.
            int edges = !require_edges || transitions >= 6 ? 6 : 0;
            uint64_t previous{};
            for (int y = begin; y < end; ++y) {
                const auto value = read(x, y);
                if (stored(x, y + dy) != value) return false;
                if (edges < 6 && y != begin && value != previous) ++edges;
                previous = value;
            }
            return edges >= 6;
        };
        if (article_step && matches_shift(*article_step, false)) return article_step;
        std::optional<int> result;
        int attempts = 0;
        for (int dy = -reach; dy <= reach; ++dy) {
            if (stored(x, pivot + dy) != anchor || stored(x, pivot + dy - 1) != before) continue;
            if (++attempts > 24) return {};
            if (!matches_shift(dy)) continue;
            if (article_step) return dy;
            if (result) return {};
            result = dy;
        }
        return result;
    };
    for (bool right : {false, true}) {
        if ((right ? sides.right : sides.left) > 0) continue;
        const int outer = right ? width_ - 2 : 0;
        const int inner = right ? outer - rim : rim;
        const auto article_shift = shift(inner);
        if (!article_shift) continue;
        const auto edge = shift(outer, article_shift);
        if (!edge || *article_shift == *edge || shift(width_ / 2) != article_shift) continue;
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

// A desktop redraw can leave the first screen rows at the old horizontal
// position for one or two samples. Until they catch up this looks exactly
// like a sticky menu. Reconsider it only when the edge independently moves
// by the whole missing distance and matches the original article.
std::optional<int> ScrollStitcher::repair_delayed_side(const Image& image) {
    if (!motion_ || !edge_aligned_ || previous_is_reconstructed_ || undo_.empty() ||
        width_ < 160 || height_ < 96 || height_ > scroll_detail::ContextKeyCache::max_rows ||
        fixed_.top || fixed_.bottom || fragment_ || lost_ || !obscured_.empty() ||
        !floating_overlays_.empty() || !corner_notice_.empty() || previous_->reflowed) return {};
    const auto side = panels_.repair_insets(width_, position_, position_ + height_);
    if ((side.left > 0) == (side.right > 0)) return {};
    const int columns = side.left + side.right;
    if (columns < 4 || columns > width_ * 2 / 5 || undo_.back().panels[0].anchor || undo_.back().panels[1].anchor)
        return {};
    const bool down = motion_ > 0;
    const auto extent = [down](Span span) { return down ? span.last : span.first; };
    if (extent(span_) != position_ || (down ? reached_end_.confirmed : reached_start_.confirmed)) return {};

    const int outer = side.left ? 0 : width_ - columns;
    const int left = side.left, right = width_ - side.right;
    const auto& partial = previous_->image;
    const auto equal = [](const uint32_t* a, const uint32_t* b, int x, int end) {
        return std::equal(a + x, a + end, b + x);
    };
    int y = 0;
    while (y < height_ && equal(partial.row(y), image.row(y), outer, outer + columns)) ++y;
    if (y == height_) return {};
    const auto total = scroll_detail::column_displacement(partial, image, outer, outer + columns, 0, 8);
    if (!total || !*total || down != (*total > 0) || std::abs(*total) > height_ * 2 / 3) return {};
    const auto advance = scroll_detail::column_displacement(partial, image, left, right, 0, 8);
    if (!advance || (*advance && down != (*advance > 0)) || std::abs(*advance) >= std::abs(*total)) return {};
    const int offset = position_ + *advance, origin = offset - *total;
    if (exceeds_limit(offset)) return {};

    // Only freshly added, unmodified strips can contain the delayed
    // pixels. Verify both the old edge and the new article before writing.
    struct Strip { Image* image; int source; };
    std::array<Strip, 2> affected{};
    int count = 0, end = position_;
    for (auto it = undo_.rbegin(); it != undo_.rend() && end != origin; ++it) {
        if (count == 2 || it->panels[0].anchor || it->panels[1].anchor || !it->previous_picture.empty()) return {};
        const int start = extent(it->span);
        const int top = down ? start + height_ : end;
        const int length = down ? end - start : start - end;
        if (length <= 0 || top < offset || top + length > offset + height_) return {};
        const auto strip = strips_.find(top);
        if (strip == strips_.end() || strip->second.height() != length) return {};
        for (int i = 0; i < length; ++i) {
            const auto* row = strip->second.row(i);
            if (!equal(row, partial.row(top + i - end), outer, outer + columns) ||
                !equal(row, image.row(top + i - offset), left, right)) return {};
        }
        affected[count++] = {&strip->second, top - offset};
        end = start;
    }
    if (end != origin) return {};

    // Compare all three views at both screen and page coordinates.
    // A link update, independent side scroll or one corrupt pixel in
    // the common area must leave the confirmed document untouched.
    const int lag = position_ - origin;
    const auto visible = [&](int row) { return row >= 0 && row < height_; };
    for (int i = 0; i < height_; ++i) {
        const auto* anchor = body_row(origin + i);
        if (!anchor || !equal(anchor, partial.row(i), outer, outer + columns)) return {};
        if (visible(i - lag) && !equal(anchor, partial.row(i - lag), left, right)) return {};
        if (visible(i - *total) && !equal(anchor, image.row(i - *total), 0, width_)) return {};
        if (visible(i - *advance) && !equal(partial.row(i), image.row(i - *advance), left, right)) return {};
    }
    for (int i = 0; i < count; ++i) {
        const auto [strip, source] = affected[i];
        for (int row = 0; row < strip->height(); ++row)
            std::copy_n(image.row(source + row) + outer, columns, strip->row(row) + outer);
    }
    panels_.restore({});
    if (undo_context_ && undo_context_->position != origin) undo_context_.reset();
    ++edge_revision_;
    cancel_edge_push();
    return offset;
}

// Blank paper can travel with the document before the ink is drawn.
// Only fill it where text continues from adjacent columns and all the
// recently added strips still contain the same paper. Check all rows
// before writing any of them, including when undo has shortened a strip.
void ScrollStitcher::repair_corner_text(Rect tile, const scroll_detail::ContextSample& prior,
                                        const scroll_detail::ContextSample& settled, const Image& latest) {
    constexpr int max_rows = 96;
    if (tile.height() > max_rows || (tile.left > 2 && tile.right < width_ - 2)) return;
    const int side = tile.left <= 2 ? tile.right : tile.left - tile.width();
    const auto paper = prior.image.row(prior.selection.top + tile.top)[tile.left];
    const auto clean = [&](int y) {
        return settled.image.row(settled.selection.top + y + prior.position - settled.position);
    };
    std::array<uint32_t*, max_rows> target{};
    int bands = 0, ink = 0;
    bool previous = false;
    for (int y = tile.top; y < tile.bottom; ++y) {
        const int row = prior.position + y;
        const auto strip = strips_.upper_bound(row);
        if (strip == strips_.begin() || !std::ranges::any_of(recent_strips_, [&](const CapturedStrip& s) {
                return s.added.top <= row && row < s.added.bottom;
            })) return;
        auto& [start, pixels] = *std::prev(strip);
        if (row - start >= pixels.height()) return;
        const auto original = prior.image.row(prior.selection.top + y);
        auto* output = pixels.row(row - start);
        target[y - tile.top] = output + tile.left;
        const auto* line = clean(y);
        bool printed = false;
        for (int x = tile.left; x < tile.right; ++x) {
            // A preceding strip may already contain the beginning of
            // this line. Never change a previously printed pixel.
            if (original[x] != paper || (output[x] != paper && output[x] != line[x])) return;
            if (line[x] == paper) continue;
            printed = true;
            ++ink;
        }
        if (printed) {
            const auto* neighbor = line + side;
            if (std::none_of(neighbor, neighbor + tile.width(), [paper](uint32_t pixel) { return pixel != paper; }))
                return;
            if (!previous) ++bands;
        }
        previous = printed;
    }
    int rows = tile.height();
    if (bands == 1 && rows <= 16) {
        // A seam can bisect the first glyph. Follow the continuing strokes
        // beyond the old crop, still requiring two agreeing views, a gap
        // and another band of text. These extra rows are never written.
        const int step = settled.position - prior.position;
        const int direction = step > 0 ? 1 : -1;
        const int last = step > 0 ? tile.bottom - 1 : tile.top;
        if (last != (step > 0 ? height_ - 1 : 0) || ink * 4 > rows * tile.width() * 3) return;
        previous = true;
        for (int i = 1; i <= std::min(32, std::abs(step)); ++i) {
            const int y = last + direction * i;
            const auto* line = clean(y);
            const auto* check = latest.row(prior.selection.top + y + prior.position - position_);
            if (!std::equal(line, line + width_, check)) return;
            if (i == 1 && !std::equal(line + tile.left, line + tile.right, clean(last) + tile.left)) return;
            const auto count = std::count_if(line + tile.left, line + tile.right,
                                             [paper](uint32_t pixel) { return pixel != paper; });
            if (count && !previous) ++bands;
            previous = count != 0;
            ink += static_cast<int>(count);
            ++rows;
        }
    }
    if (bands < 2 || ink * 2 > rows * tile.width()) return;
    for (int y = tile.top; y < tile.bottom; ++y)
        std::copy_n(clean(y) + tile.left, tile.width(), target[y - tile.top]);
}

// Two independently aligned later views must agree on all shared pixels
// before replacing a shifted tile or delayed text near the advancing edge.
void ScrollStitcher::repair_shifted_tile(const Image& latest, Rect crop) {
    if (!undo_context_ || undo_.size() < 3 || fixed_.top || fixed_.bottom || fragment_ ||
        !corner_notice_.empty() || !floating_overlays_.empty() || !obscured_.empty() ||
        width_ < 96 || height_ < 96 || !context_) return;
    const auto& a = *undo_context_;
    const auto& b = *context_;
    const int first = b.position - a.position, total = position_ - a.position;
    const bool down = first > 0;
    if (!first || (down ? total <= first : total >= first) || crop != a.selection || crop != b.selection ||
        a.image.bounds() != latest.bounds() || b.image.bounds() != latest.bounds()) return;
    const auto endpoint = [down](Span span) { return down ? span.last : span.first; };
    const size_t n = undo_.size();
    if (endpoint(span_) != position_ || endpoint(undo_[n - 1].span) != b.position ||
        endpoint(undo_[n - 2].span) != a.position) return;
    const int before = endpoint(undo_[n - 3].span);
    const int length = down ? a.position - before : before - a.position;
    if (length < 4 || length + std::abs(total) > height_ - 48) return;
    const int start = down ? height_ - length : 0;
    const auto line = [&](const Image& frame, int y) { return frame.row(crop.top + y); };
    const auto old = [&](int y) { return line(a.image, y); };
    const auto clean = [&](int y) { return line(b.image, y - first); };
    const auto bytes = static_cast<size_t>(width_) * sizeof(uint32_t);
    constexpr int edge_depth = 24;
    const int edge = down ? height_ - edge_depth : 0;
    const bool edge_changed = std::memcmp(old(edge), clean(edge), edge_depth * bytes) != 0;
    const int top = std::max(0, total), bottom = height_ + std::min(0, total);
    // A late glyph can be several strips behind the leading edge. Check
    // only the outer three columns first. Keep room for an unchanged band
    // and never extend the search beyond the two overlapping viewports.
    const int depth = std::min(bottom - top, std::max({length, 96, std::min(192, bottom - top - 48)}));
    const int begin = down ? height_ - depth : 0;
    if (!edge_changed) {
        bool delayed = false;
        for (int y = begin; y < begin + depth; ++y) {
            const auto* previous = old(y);
            const auto* current = clean(y);
            if (!std::equal(previous, previous + 3, current) ||
                !std::equal(previous + width_ - 3, previous + width_, current + width_ - 3)) {
                delayed = true;
                break;
            }
        }
        if (!delayed) return;
    }

    // Exclude any saved illustration, menu, or scrollbar repairs. Both
    // later views must independently agree on every shared pixel.
    const auto strip = strips_.find(a.position + start);
    if (strip == strips_.end() || strip->second.height() != length ||
        !std::equal(strip->second.pixels().begin(), strip->second.pixels().end(), old(start))) return;
    const auto insets = panels_.repair_insets(width_, a.position, a.position + height_);
    if (insets.left || insets.right) return;
    const int unchanged = down ? top : depth;
    if (std::memcmp(clean(top), line(latest, top - total), (bottom - top) * bytes) ||
        std::memcmp(old(unchanged), clean(unchanged), (bottom - top - depth) * bytes)) return;

    Rect tile{width_, height_, 0, 0};
    int changed = 0;
    for (int y = begin; y < begin + depth; ++y) {
        const auto* original = old(y);
        const auto* newer = clean(y);
        if (!std::memcmp(original, newer, bytes)) continue;
        for (int x = 0; x < width_; ++x) if (original[x] != newer[x]) {
            tile.left = std::min(tile.left, x);
            tile.right = std::max(tile.right, x + 1);
            tile.top = std::min(tile.top, y);
            tile.bottom = y + 1;
            ++changed;
        }
    }
    if (changed < 12 || tile.width() < 4 || tile.height() < 4 || tile.width() > std::min(96, width_ / 4)) return;
    if (tile.left < 4 || tile.right > scroll_detail::scrollbar_start(width_)) {
        repair_corner_text(tile, a, b, latest);
        return;
    }
    if (!edge_changed || tile.top < start || tile.bottom > start + length || tile.height() > std::min(64, height_ / 4)) return;
    // A blinking caret or a new graphic is insufficient. Require exactly
    // one other translation of the entire rectangle, including its paper.
    bool found = false;
    for (int dy = -32; dy <= 32; ++dy) {
        if (!dy || tile.top + dy < std::max(first, total) ||
            tile.bottom + dy > height_ + std::min(first, total)) continue;
        int y = tile.top;
        for (; y < tile.bottom; ++y) {
            const auto* drawn = old(y) + tile.left;
            const auto* source = clean(y + dy) + tile.left;
            if (!std::equal(drawn, drawn + tile.width(), source) ||
                !std::equal(drawn, drawn + tile.width(), line(latest, y + dy - total) + tile.left)) break;
        }
        if (y != tile.bottom) continue;
        if (found) return;
        found = true;
    }
    if (!found) return;
    for (int y = tile.top; y < tile.bottom; ++y)
        std::copy_n(clean(y) + tile.left, tile.width(), strip->second.row(y - start) + tile.left);
}

// A desktop read can present an excluded outline or one side of
// the viewport before the rest. Request a fresh read before committing.
bool ScrollStitcher::needs_border_resample(const Image& frame, Rect selected, bool first_after_wheel) const {
    constexpr int rim = 8;
    const bool horizontal = axis_ == ScrollAxis::Horizontal;
    const Rect box = scroll_axes(selected, axis_);
    // A torn first read can replace the only evidence of a new section.
    // During a gap compare with the latest unplaced viewport, not the old
    // anchor. An identical read must not consume the gesture's resample.
    if (first_after_wheel && previous_ && !selected.empty() && intersect(frame.bounds(), selected) == selected) {
        const auto& last = lost_ ? lost_->frame.image : previous_->image;
        if (last.width() == box.width() && last.height() == box.height() &&
            !matching_pixels(last, frame, selected, {-selected.left, -selected.top}, horizontal)) return true;
    }
    if (!previous_ || previous_is_reconstructed_ || !edge_aligned_ || fragment_ ||
        std::min(box.width(), box.height()) < 48 || intersect(frame.bounds(), selected) != selected) return false;
    const Image* source = nullptr;
    if (context_ && context_->position == position_ && context_->selection == box) source = &context_->image;
    else if (!context_ && frame.bounds() == selected) source = &previous_->image;
    if (!source || source->bounds() != scroll_axes(frame.bounds(), axis_) || box.left || box.right != source->width())
        return false;

    const auto& prior = *source;
    if (!horizontal && context_ && !undo_context_ && delayed_scan(*context_, nullptr, frame, true)) return true;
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
    if (!changed) {
        if (edge_push_) return mixed_scroll_positions(frame, selected);
        return !horizontal && context_ && undo_context_ && delayed_scan(*context_, &*undo_context_, frame);
    }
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
    for (int d = 1; d <= rim; ++d)
        if (aligned(d) || aligned(-d)) return mixed_scroll_positions(frame, selected);
    return true;
}

ScrollStitcher::CaptureReference ScrollStitcher::capture_reference(Rect selected) const {
    if (!previous_ || !edge_aligned_ || previous_is_reconstructed_ || lost_ || fragment_ ||
        edge_push_ || (!whole_view_ && !context_)) return {};
    // An idle candidate must still be cleared if the screen returns to
    // the original window. Use the most recent candidate as the reference.
    if (idle_capture_) {
        if (needs_idle_capture() && idle_capture_->selection == selected) return {&idle_capture_->image, false};
        return {};
    }
    const bool horizontal = axis_ == ScrollAxis::Horizontal;
    const auto area = scroll_axes(selected, axis_);
    if (context_ && context_->position == position_ && context_->selection == area)
        return {&context_->image, horizontal};
    if (whole_view_ && area == previous_->image.bounds()) return {&previous_->image, horizontal};
    return {};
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
