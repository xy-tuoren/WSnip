#pragma once

#include "core/document.hpp"

namespace wsnip {

constexpr bool line_tool(Tool tool) { return tool == Tool::Line || tool == Tool::Arrow; }
constexpr bool mask_tool(Tool tool) { return tool == Tool::Mosaic || tool == Tool::Blur; }

enum class StyleField { Color, Size, Capsule, Arrow, Shape, Dashed, Polyline };

// A toolbar shows the current selection. Only an explicit edit to a field changes defaults.
struct AnnotationStyle {
    uint32_t selected_color{0xfffa414a};
    int thickness{3};
    bool capsule{};
    ArrowStyle arrow_style{ArrowStyle::Classic};
    ShapeStyle shape_style{ShapeStyle::Stroke};
    bool dashed{};
    bool polyline{};
    bool operator==(const AnnotationStyle&) const = default;
};

struct AnnotationDefaults {
    AnnotationStyle stroke;
    int text_step{3};
    int mask_step{3};
    Tool last_tool{Tool::Select};
    Tool shape{Tool::Rectangle};
    Tool brush{Tool::Pen};
    Tool mask{Tool::Mosaic};

    bool operator==(const AnnotationDefaults&) const = default;
    bool valid() const;
    void select(Tool tool);
    AnnotationStyle style_for(Tool tool) const;
    void change(StyleField field, Tool tool, const AnnotationStyle& shown);
};

// Older Windows releases allowed up to 24 for strokes. Text and masking use MSnip's 18 steps.
constexpr int max_annotation_step(Tool tool) { return tool == Tool::Text || mask_tool(tool) ? 18 : 24; }
constexpr int annotation_text_size(int step) { return 10 + 3 * step; }
constexpr int annotation_block_size(int step) { return 4 + (step * 9 + 2) / 5; }

Point snap_45_degrees(Point origin, Point target, Rect bounds);

// Store only clicks. The preview endpoint must never become a vertex on export or a tool switch.
class PolylineDraft {
public:
    bool active() const { return !points_.empty(); }
    Point last() const { return points_.back(); }
    void begin(Tool tool, Point start);
    void add(Point point, bool shift, Rect bounds, int minimum = 2);
    void undo_vertex();
    void cancel() { points_.clear(); }
    std::optional<Mark> annotation(Mark style, std::optional<Point> preview = {}, bool shift = false,
                                  Rect bounds = {}, int minimum = 2) const;

private:
    std::optional<Point> endpoint(Point point, bool shift, Rect bounds, int minimum) const;
    Tool tool_{Tool::Line};
    std::vector<Point> points_;
};

} // namespace wsnip
