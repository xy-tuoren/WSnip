#pragma once

#include "core/document.hpp"

namespace wsnip {

constexpr bool line_tool(Tool tool) { return tool == Tool::Line || tool == Tool::Arrow; }
constexpr bool pixel_mask_tool(Tool tool) { return tool == Tool::Mosaic || tool == Tool::Blur; }
constexpr bool mask_tool(Tool tool) { return pixel_mask_tool(tool) || tool == Tool::SolidRedaction; }

// These are MSnip's stable captureTool values, independent of Windows' Tool
// numbering and the menu order. Eraser (10) has no use on an empty canvas.
inline constexpr int no_capture_tool = -1, last_capture_tool = -2;
struct CaptureToolChoice {
    int id;
    Tool tool;
};
inline constexpr CaptureToolChoice capture_tool_choices[]{
    {no_capture_tool, Tool::Select}, {last_capture_tool, Tool::Select},
    {1, Tool::Rectangle}, {2, Tool::Ellipse}, {3, Tool::Arrow}, {4, Tool::Line},
    {5, Tool::Pen}, {6, Tool::Highlight}, {7, Tool::Number}, {8, Tool::Mosaic},
    {9, Tool::Blur}, {0, Tool::Text}, {11, Tool::Spotlight}, {12, Tool::SolidRedaction},
};
constexpr const CaptureToolChoice* capture_tool_choice(int id) {
    for (const auto& choice : capture_tool_choices)
        if (choice.id == id) return &choice;
    return nullptr;
}
constexpr Tool resolve_capture_tool(int id, Tool last) {
    if (id == last_capture_tool) {
        for (const auto& choice : capture_tool_choices)
            if (choice.tool == last) return last;
        return Tool::Select;
    }
    const auto choice = capture_tool_choice(id);
    return choice ? choice->tool : Tool::Select;
}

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
    uint32_t redaction_color{0xff000000};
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

// Preserve the 24 steps of existing pens. Text, erasers and pixel masks use 18.
constexpr int max_annotation_step(Tool tool) {
    return tool == Tool::Text || tool == Tool::Eraser || pixel_mask_tool(tool) ? 18 : 24;
}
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
