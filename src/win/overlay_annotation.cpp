#include "win/overlay.hpp"

#include <cmath>

namespace wsnip::win {

float Overlay::mark_size(Tool tool, int step) const {
    if (tool == Tool::Text) return static_cast<float>(image_units(annotation_text_size(step)));
    // Mark::size stores a third of the physical mosaic block width, including in existing pin documents.
    if (pixel_mask_tool(tool)) return image_units(annotation_block_size(step)) / 3.0f;
    if (tool == Tool::SolidRedaction) return 1;
    const float width = static_cast<float>(image_units(step));
    if (tool == Tool::Highlight) return width * 4;
    if (tool == Tool::Number) return width * 4.5f;
    return width;
}

Mark Overlay::new_mark(Point origin) const {
    Mark mark;
    mark.tool = tools_.active;
    mark.color = tools_.selected_color;
    mark.from = mark.to = origin;
    mark.size = mark_size(mark.tool, tools_.thickness);
    mark.capsule = tools_.capsule;
    mark.arrow_style = tools_.arrow_style;
    mark.shape_style = tools_.shape_style;
    mark.dashed = tools_.dashed;
    mark.polyline = line_tool(mark.tool) && tools_.polyline;
    if (mark.tool == Tool::Number) mark.number = document_.next_number();
    if (mark.tool == Tool::Pen || mark.tool == Tool::Highlight) mark.path.push_back(origin);
    return mark;
}

void Overlay::select_mark(std::optional<size_t> index) {
    if (index && *index >= document_.marks().size()) index.reset();
    selected_ = index;
    tools_.selected_tool = index ? std::optional{document_.marks()[*index]->tool} : std::nullopt;
    auto& style = static_cast<AnnotationStyle&>(tools_);
    style = prefs_.annotations.style_for(tools_.style_tool());
    if (!index) return;

    const auto& mark = *document_.marks()[*index];
    if (!pixel_mask_tool(mark.tool) && mark.tool != Tool::Spotlight) style.selected_color = mark.color;
    if (mark.tool == Tool::SolidRedaction) return;
    if (mark.tool == Tool::Text) style.capsule = mark.capsule;
    if (mark.tool == Tool::Arrow) style.arrow_style = mark.arrow_style;
    if (line_tool(mark.tool)) {
        style.dashed = mark.dashed;
        style.polyline = mark.polyline;
    }
    if (mark.tool == Tool::Rectangle || mark.tool == Tool::Ellipse) style.shape_style = mark.shape_style;

    // Match the nearest displayed step after a resize or a DPI/zoom change, without rescaling the mark.
    float best = std::abs(mark_size(mark.tool, style.thickness) - mark.size);
    for (int step = 1; step <= max_annotation_step(mark.tool) && best > 0; ++step) {
        const auto error = std::abs(mark_size(mark.tool, step) - mark.size);
        if (error < best) {
            style.thickness = step;
            best = error;
        }
    }
}

void Overlay::activate_capture_tool() {
    if (!regular_capture() || tools_.active != Tool::Select || selection_.empty()) return;
    const auto tool = resolve_capture_tool(prefs_.capture_tool_id, prefs_.annotations.last_tool);
    if (tool == Tool::Select) return;
    // Preselection changes this canvas only. A canceled selection must leave the
    // last tool and the shared shape, brush and redaction groups untouched.
    tools_.select_tool(tool);
    select_mark({});
}

void Overlay::remember_tool(Tool tool) {
    if (tool == Tool::Select) return;
    auto defaults = prefs_.annotations;
    defaults.select(tool);
    prefs_.remember_annotations(defaults);
}

void Overlay::commit_mark(Mark mark, bool select) {
    const size_t before = document_.marks().size();
    const auto tool = mark.tool;
    document_.push(std::move(mark));
    if (document_.marks().size() == before) return;
    if (regular_capture()) remember_tool(tool);
    if (select) select_mark(before);
}

void Overlay::switch_tool(Tool tool) {
    finish_polyline();
    thickness_wheel_ = 0;
    if (tools_.eyedropper) escape_inspection();
    const auto focus = tools_.focus;
    const auto old_icon = focus ? tools_.displayed_tool(*focus) : Item::Pointer;
    if (tools_.redacting && tools_.active != tool) cancel_redaction();
    remember_tool(tool);
    tools_.select_tool(tool);
    select_mark(tool == Tool::Select ? selected_ : std::nullopt);
    refresh_layout();
    if (focus && tools_.focus == focus && tools_.displayed_tool(*focus) != old_icon) announce_focus();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void Overlay::adjust_thickness(int delta) {
    if (tools_.style_tool() == Tool::SolidRedaction || !tools_.enabled(Item::Thickness)) return;
    const auto next = std::clamp(tools_.thickness + delta, 1, max_annotation_step(tools_.style_tool()));
    if (next == tools_.thickness) return;
    tools_.thickness = next;
    change_style(StyleField::Size);
    if (tools_.focus == Item::Thickness) announce_focus();
    invalidate(unite(selection_, ui_bounds()));
}

void Overlay::preview_thickness(int x) {
    const auto slider = layout_.frame(Item::Thickness);
    if (slider.empty()) return;
    const auto next = slider_step(slider, dpi(), tools_.style_tool(), x);
    if (tools_.thickness == next) return;
    tools_.thickness = next;
    if (polyline_.active()) {
        update_polyline();
    } else if (selected_) {
        if (!draft_) draft_ = *document_.marks()[*selected_];
        draft_->size = mark_size(draft_->tool, next);
        if (draft_->tool == Tool::Text) measure_text_mark(*draft_);
    }
    invalidate(unite(selection_, ui_bounds()));
}

void Overlay::finish_thickness(bool commit) {
    // A continuous drag is one edit. Leave the original mark and the
    // remembered tool preference untouched until the pointer is released.
    const int delta = tools_.thickness - thickness_before_drag_;
    tools_.thickness = thickness_before_drag_;
    if (!polyline_.active()) draft_.reset();
    if (commit && delta) adjust_thickness(delta);
    else if (polyline_.active()) update_polyline();
    invalidate(unite(selection_, ui_bounds()));
}

void Overlay::measure_text_mark(Mark& mark) const {
    mark.measured_text = {};
    const auto layout = graphics_.layout(mark.text, mark.size, true);
    DWRITE_TEXT_METRICS metrics{};
    if (!layout || FAILED(layout->GetMetrics(&metrics))) return;
    mark.measured_text = {
        std::max(20, static_cast<int>(std::ceil(metrics.widthIncludingTrailingWhitespace)) + (mark.capsule ? 16 : 4)),
        std::max(20, static_cast<int>(std::ceil(metrics.height)) + (mark.capsule ? 8 : 4)),
    };
}

void Overlay::change_style(StyleField field) {
    const auto tool = tools_.style_tool();
    auto defaults = prefs_.annotations;
    defaults.change(field, tool, tools_);
    prefs_.remember_annotations(defaults);
    if (polyline_.active()) update_polyline();
    if (!selected_) return;
    auto mark = *document_.marks()[*selected_];
    switch (field) {
    case StyleField::Color:
        if (pixel_mask_tool(tool) || tool == Tool::Spotlight || mark.color == tools_.selected_color) return;
        mark.color = tools_.selected_color;
        break;
    case StyleField::Size: {
        const auto next = mark_size(tool, tools_.thickness);
        if (mark.size == next) return;
        mark.size = next;
        if (tool == Tool::Text) measure_text_mark(mark);
        break;
    }
    case StyleField::Capsule:
        if (tool != Tool::Text || mark.capsule == tools_.capsule) return;
        mark.capsule = tools_.capsule;
        measure_text_mark(mark);
        break;
    case StyleField::Arrow:
        if (tool != Tool::Arrow || mark.arrow_style == tools_.arrow_style) return;
        mark.arrow_style = tools_.arrow_style;
        break;
    case StyleField::Shape:
        if ((tool != Tool::Rectangle && tool != Tool::Ellipse) || mark.shape_style == tools_.shape_style) return;
        mark.shape_style = tools_.shape_style;
        break;
    case StyleField::Dashed:
        if (!line_tool(tool) || mark.dashed == tools_.dashed) return;
        mark.dashed = tools_.dashed;
        break;
    case StyleField::Polyline:
        if (!line_tool(tool) || mark.polyline == tools_.polyline) return;
        mark.polyline = tools_.polyline;
        break;
    }
    document_.replace(*selected_, std::move(mark));
    annotation_changed();
}

void Overlay::update_polyline(std::optional<Point> preview, bool shift) {
    const auto before = draft_ ? draft_->bounds() : Rect{};
    draft_ = polyline_.annotation(new_mark({}), preview, shift, selection_, image_units(2));
    const auto after = draft_ ? draft_->bounds() : Rect{};
    const auto damage = unite(before, after);
    if (!damage.empty()) invalidate(damage.inflated(image_units(tools_.thickness * 5 + 12)));
}

void Overlay::finish_polyline(bool select, bool cancel) {
    if (!polyline_.active()) return;
    selection_click_ = {};
    if (!cancel) {
        if (auto mark = polyline_.annotation(new_mark({}))) commit_mark(std::move(*mark), select);
    }
    polyline_.cancel();
    draft_.reset();
    annotation_changed();
    announce_description();
}

void Overlay::undo_vertex() {
    polyline_.undo_vertex();
    update_polyline();
    annotation_changed();
    if (!polyline_.active()) announce_description();
}

} // namespace wsnip::win
