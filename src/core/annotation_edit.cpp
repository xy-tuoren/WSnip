#include "core/annotation_edit.hpp"

#include <cmath>

namespace wsnip {

bool AnnotationDefaults::valid() const {
    return (stroke.selected_color >> 24) == 0xff && (redaction_color >> 24) == 0xff &&
        stroke.thickness >= 1 && stroke.thickness <= max_annotation_step(Tool::Line) &&
        text_step >= 1 && text_step <= max_annotation_step(Tool::Text) &&
        mask_step >= 1 && mask_step <= max_annotation_step(Tool::Mosaic) &&
        stroke.arrow_style <= ArrowStyle::Double && stroke.shape_style <= ShapeStyle::Filled &&
        last_tool >= Tool::Select && last_tool <= Tool::SolidRedaction &&
        (shape == Tool::Rectangle || shape == Tool::Ellipse || shape == Tool::Spotlight) &&
        (brush == Tool::Pen || brush == Tool::Highlight || brush == Tool::Line) && mask_tool(mask);
}

void AnnotationDefaults::select(Tool tool) {
    if (tool == Tool::Select) return;
    last_tool = tool;
    switch (tool) {
    case Tool::Rectangle: case Tool::Ellipse: case Tool::Spotlight: shape = tool; break;
    case Tool::Pen: case Tool::Highlight: case Tool::Line: brush = tool; break;
    case Tool::Mosaic: case Tool::Blur: case Tool::SolidRedaction: mask = tool; break;
    default: break;
    }
}

AnnotationStyle AnnotationDefaults::style_for(Tool tool) const {
    auto result = stroke;
    if (tool == Tool::Text) result.thickness = text_step;
    if (pixel_mask_tool(tool)) result.thickness = mask_step;
    if (tool == Tool::Eraser) result.thickness = std::min(result.thickness, max_annotation_step(tool));
    if (tool == Tool::SolidRedaction) result.selected_color = redaction_color;
    return result;
}

void AnnotationDefaults::change(StyleField field, Tool tool, const AnnotationStyle& shown) {
    switch (field) {
    case StyleField::Color:
        if (tool == Tool::SolidRedaction) redaction_color = shown.selected_color | 0xff000000u;
        else stroke.selected_color = shown.selected_color;
        break;
    case StyleField::Size: {
        if (tool == Tool::SolidRedaction) break;
        const int step = std::clamp(shown.thickness, 1, max_annotation_step(tool));
        if (tool == Tool::Text) text_step = step;
        else if (pixel_mask_tool(tool)) mask_step = step;
        else stroke.thickness = step;
        break;
    }
    case StyleField::Capsule: stroke.capsule = shown.capsule; break;
    case StyleField::Arrow: stroke.arrow_style = shown.arrow_style; break;
    case StyleField::Shape: stroke.shape_style = shown.shape_style; break;
    case StyleField::Dashed: stroke.dashed = shown.dashed; break;
    case StyleField::Polyline: stroke.polyline = shown.polyline; break;
    }
}

Point snap_45_degrees(Point origin, Point target, Rect bounds) {
    if (bounds.empty()) return origin;
    const double dx = static_cast<double>(target.x) - origin.x;
    const double dy = static_cast<double>(target.y) - origin.y;
    constexpr double quarter_pi = 0.7853981633974483;
    const double angle = std::round(std::atan2(dy, dx) / quarter_pi) * quarter_pi;
    const int sx = static_cast<int>(std::round(std::cos(angle)));
    const int sy = static_cast<int>(std::round(std::sin(angle)));
    // Limit a single distance along the ray. Clamping axes independently bends diagonals.
    double distance = std::round(std::hypot(dx, dy) / (sx && sy ? std::sqrt(2.0) : 1.0));
    if (sx) distance = std::min(distance, sx > 0 ? double(bounds.right) - 1 - origin.x : double(origin.x) - bounds.left);
    if (sy) distance = std::min(distance, sy > 0 ? double(bounds.bottom) - 1 - origin.y : double(origin.y) - bounds.top);
    distance = std::max(0.0, distance);
    return {static_cast<int>(origin.x + sx * distance), static_cast<int>(origin.y + sy * distance)};
}

void PolylineDraft::begin(Tool tool, Point start) {
    if (!line_tool(tool)) return;
    tool_ = tool;
    points_.assign(1, start);
}

std::optional<Point> PolylineDraft::endpoint(Point point, bool shift, Rect bounds, int minimum) const {
    if (!active() || bounds.empty()) return {};
    const auto start = last();
    if (shift) point = snap_45_degrees(start, point, bounds);
    point.x = std::clamp(point.x, bounds.left, bounds.right - 1);
    point.y = std::clamp(point.y, bounds.top, bounds.bottom - 1);
    if (std::hypot(double(point.x) - start.x, double(point.y) - start.y) < std::max(1, minimum)) return {};
    return point;
}

void PolylineDraft::add(Point point, bool shift, Rect bounds, int minimum) {
    if (const auto next = endpoint(point, shift, bounds, minimum)) points_.push_back(*next);
}

void PolylineDraft::undo_vertex() {
    if (active()) points_.pop_back();
}

std::optional<Mark> PolylineDraft::annotation(Mark style, std::optional<Point> preview, bool shift,
                                               Rect bounds, int minimum) const {
    if (!active()) return {};
    const auto next = preview ? endpoint(*preview, shift, bounds, minimum) : std::nullopt;
    if (points_.size() < 2 && !next) return {};
    style.tool = tool_;
    style.polyline = true;
    style.from = points_.front();
    style.to = next.value_or(last());
    style.anchors.assign(points_.begin() + 1, points_.end() - (next ? 0 : 1));
    return style;
}

} // namespace wsnip
