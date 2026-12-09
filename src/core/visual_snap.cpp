#include "core/visual_snap.hpp"

#include <cstdlib>

namespace wsnip {
namespace {

enum class Axis { X, Y }; // Normal to an edge, X for a vertical edge.

constexpr int strong_edge = 18;
constexpr int faint_edge = 6;
constexpr int color_tolerance = 24;
constexpr int max_ray_pixels = 8192;
constexpr size_t max_near_edges = 4;
constexpr size_t max_long_edges = 4;

int rgb_distance(uint32_t a, uint32_t b) {
    const auto difference = [=](int shift) {
        return std::abs(static_cast<int>(a >> shift & 255) - static_cast<int>(b >> shift & 255));
    };
    return difference(0) + difference(8) + difference(16);
}

struct Edges {
    std::array<int, max_near_edges + max_long_edges + 2> coordinates{};
    size_t count{};

    auto begin() const { return coordinates.begin(); }
    auto end() const { return begin() + count; }
    void add(int coordinate) {
        if (std::find(begin(), end(), coordinate) != end()) return;
        coordinates[count++] = coordinate;
    }
};

class VisualProbe {
public:
    VisualProbe(const Image& image, Rect scope, int dpi) : image_(image), scope_(scope), dpi_(dpi) {}
    Rect find(Point p);

private:
    int px(int dip) const { return std::max(1, (dip * dpi_ + 48) / 96); }
    int first(Axis axis) const { return axis == Axis::X ? scope_.left : scope_.top; }
    int last(Axis axis) const { return axis == Axis::X ? scope_.right : scope_.bottom; }
    uint32_t color(Axis axis, int edge, int along) const {
        return axis == Axis::X ? image_.row(along)[edge] : image_.row(edge)[along];
    }
    static Axis tangent(Axis axis) { return axis == Axis::X ? Axis::Y : Axis::X; }
    int contrast(Axis axis, int position, int along) const;
    bool has_edge(Axis axis, int position, int along, int threshold) const;
    bool local_support(Axis axis, int position, int along, int pitch, int threshold) const;
    Edges ray(Axis axis, int cursor, int along, int direction) const;
    bool check_span(Axis axis, int position, int start, int end, int threshold) const;
    bool check_side(Axis axis, int position, int start, int end);
    bool plausible(Rect r) const;

    const Image& image_;
    Rect scope_;
    int dpi_;
    // Limit work even on a grid with many enclosing candidates.
    int checks_left_ = 640;
};

int VisualProbe::contrast(Axis axis, int position, int along) const {
    return rgb_distance(color(axis, position - 1, along), color(axis, position, along));
}

bool VisualProbe::has_edge(Axis axis, int position, int along, int threshold) const {
    if (position <= first(axis) || position >= last(axis) ||
        along < first(tangent(axis)) || along >= last(tangent(axis))) return false;

    if (contrast(axis, position, along) < threshold) return false;
    // A straight edge usually has a locally stable surface on at least one side.
    // This rejects most texture and glyph pixels before they can use a ray slot.
    const int neighbor = along + 1 < last(tangent(axis)) ? along + 1 : along - 1;
    return rgb_distance(color(axis, position - 1, along), color(axis, position - 1, neighbor)) <= color_tolerance ||
           rgb_distance(color(axis, position, along), color(axis, position, neighbor)) <= color_tolerance;
}

bool VisualProbe::local_support(Axis axis, int position, int along, int pitch, int threshold) const {
    int hits = 0, tested = 0;
    for (int offset : {-2, -1, 0, 1, 2}) {
        const int sample = along + offset * pitch;
        if (sample < first(tangent(axis)) || sample >= last(tangent(axis))) continue;
        ++tested;
        if (has_edge(axis, position, sample, threshold)) ++hits;
    }
    return hits >= 3 && hits * 4 >= tested * 3;
}

Edges VisualProbe::ray(Axis axis, int cursor, int along, int direction) const {
    Edges result;
    size_t near_edges = 0, long_edges = 0;
    const int start = cursor + (direction > 0 ? 1 : 0);
    const int limit = direction > 0 ? last(axis) : first(axis);
    int last_edge = start - direction * px(3);
    int far_long = limit;
    for (int i = 0; i < max_ray_pixels; ++i) {
        const int position = start + i * direction;
        if (position <= first(axis) || position >= last(axis)) break;
        if (std::abs(position - last_edge) < px(3) || !has_edge(axis, position, along, faint_edge)) continue;
        const bool long_edge = local_support(axis, position, along, px(10), faint_edge);
        if (long_edge) {
            far_long = position;
            if (long_edges < max_long_edges) {
                result.add(position);
                ++long_edges;
            }
        } else if (near_edges < max_near_edges && local_support(axis, position, along, px(3), strong_edge)) {
            result.add(position);
            ++near_edges;
        } else continue;
        last_edge = position;
    }
    // Preserve the far edge of a panel when its dividers fill the near slots.
    result.add(far_long);
    result.add(limit);
    return result;
}

bool VisualProbe::check_span(Axis axis, int position, int start, int end, int threshold) const {
    if (end <= start) return false;
    const auto visible = [&](int along) {
        return has_edge(axis, position, along, threshold) ||
               has_edge(axis, position - 1, along, threshold) || has_edge(axis, position + 1, along, threshold);
    };
    if (!visible(start + (end - start) / 2) || !visible(start) || !visible(end)) return false;
    const int samples = std::clamp((end - start) / px(5), 13, 29);
    int misses = 0;
    bool previous_missing = false;
    int stable_before = 0, stable_after = 0;
    uint32_t before = color(axis, position - 1, start);
    uint32_t after = color(axis, position, start);
    for (int i = 1; i < samples; ++i) {
        const int along = start + (end - start) * i / (samples - 1);
        if (!visible(along)) {
            if (previous_missing || ++misses > samples / 10) return false;
            previous_missing = true;
            continue;
        }
        previous_missing = false;
        const auto next_before = color(axis, position - 1, along);
        const auto next_after = color(axis, position, along);
        if (rgb_distance(before, next_before) <= color_tolerance) ++stable_before;
        if (rgb_distance(after, next_after) <= color_tolerance) ++stable_after;
        before = next_before;
        after = next_after;
    }
    // Dot patterns and noise can pass an isolated contrast test. At least one
    // surface must also be coherent along most of the span.
    return std::max(stable_before, stable_after) * 4 >= (samples - 1 - misses) * 3;
}

bool VisualProbe::check_side(Axis axis, int position, int start, int end) {
    if (position == first(axis) || position == last(axis)) return true;
    --checks_left_;
    const int length = end - start;
    const int threshold = length >= px(90) ? faint_edge : strong_edge;
    const int inset = std::min(px(3), length / 8);
    if (check_span(axis, position, start + inset, end - inset - 1, threshold)) return true;

    const int radius = std::min(px(22), length / 4);
    if (radius <= inset || length < px(28)) return false;
    const auto rounded_inset = [&](int corner, int boundary) {
        if (corner == boundary) return inset;
        const bool passes_corner = has_edge(tangent(axis), corner, position - px(5), threshold) &&
                                   has_edge(tangent(axis), corner, position + px(5), threshold);
        return passes_corner ? inset : radius;
    };
    return check_span(axis, position,
        start + rounded_inset(start, first(tangent(axis))),
        end - rounded_inset(end, last(tangent(axis))) - 1, threshold);
}

bool VisualProbe::plausible(Rect r) const {
    const int width = r.width(), height = r.height();
    if (width < px(24) || height < px(18) || width > height * 18 || height > width * 14) return false;
    if (scope_.width() - width < px(6) && scope_.height() - height < px(6)) return false;

    const int vertical = (r.left != scope_.left) + (r.right != scope_.right);
    const int horizontal = (r.top != scope_.top) + (r.bottom != scope_.bottom);
    if (vertical + horizontal == 1) {
        // One continuous interior edge may define a docked column or full-width panel.
        if (vertical) return width >= px(80) && height >= px(120) && width * 5 <= scope_.width() * 4;
        return height >= px(48) && width >= px(160) && height * 5 <= scope_.height() * 4;
    }
    return vertical + horizontal >= 2;
}

Rect VisualProbe::find(Point p) {
    const auto lefts = ray(Axis::X, p.x, p.y, -1);
    const auto rights = ray(Axis::X, p.x, p.y, 1);
    const auto tops = ray(Axis::Y, p.y, p.x, -1);
    const auto bottoms = ray(Axis::Y, p.y, p.x, 1);
    Rect best;
    int64_t best_area = static_cast<int64_t>(scope_.width()) * scope_.height();
    for (const int left : lefts) for (const int right : rights) {
        if (right - left < px(24)) continue;
        // Confirm a horizontal edge only once at this width, even if it pairs
        // with several opposite edges.
        Edges checked_tops, checked_bottoms;
        for (const int top : tops) {
            if (checks_left_ <= 0) return best;
            if (check_side(Axis::Y, top, left, right)) checked_tops.add(top);
        }
        if (!checked_tops.count) continue;
        for (const int bottom : bottoms) {
            if (checks_left_ <= 0) return best;
            if (check_side(Axis::Y, bottom, left, right)) checked_bottoms.add(bottom);
        }
        for (const int top : checked_tops) for (const int bottom : checked_bottoms) {
            const Rect region{left, top, right, bottom};
            const auto area = static_cast<int64_t>(region.width()) * region.height();
            if (area >= best_area || !plausible(region)) continue;
            if (checks_left_ <= 0) return best;
            if (!check_side(Axis::X, left, top, bottom) || !check_side(Axis::X, right, top, bottom)) continue;
            best = region;
            best_area = area;
        }
    }
    return best;
}

} // namespace

Rect visual_snap_rect(const Image& image, Rect scope, Point point, int dpi) {
    scope = intersect(scope, image.bounds());
    if (!scope.contains(point) || scope.width() < 24 || scope.height() < 18) return {};
    return VisualProbe(image, scope, std::clamp(dpi, 96, 480)).find(point);
}

Rect VisualSnapTrail::resolve(Rect scope, Point point, Rect verified) {
    if (scope != scope_) {
        scope_ = scope;
        count_ = 0;
    }
    while (count_ && !regions_[count_ - 1].contains(point)) --count_;
    const Rect current = count_ ? regions_[count_ - 1] : scope;
    if (!scope.contains(point)) return {};
    if (!verified.contains(point) || intersect(current, verified) != verified) return current;
    if (count_ && std::abs(verified.left - current.left) <= 2 && std::abs(verified.top - current.top) <= 2 &&
        std::abs(verified.right - current.right) <= 2 && std::abs(verified.bottom - current.bottom) <= 2) return current;
    if (verified != current && count_ < regions_.size()) regions_[count_++] = verified;
    return count_ ? regions_[count_ - 1] : scope;
}

} // namespace wsnip
