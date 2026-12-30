#pragma once

#include "core/annotation_edit.hpp"
#include "core/backdrop_beautifier.hpp"
#include "win/annotation_view.hpp"
#include "win/canvas_shortcuts.hpp"
#include "win/ui_theme.hpp"

#include <span>

namespace wsnip::win {

enum class Item {
    Pointer, Rectangle, Ellipse, Arrow, Line, Pen, Highlight, Text, Number, Mosaic, Blur, Spotlight, Eraser, SolidRedaction,
    Undo, Redo, Pin, Shelve, Save, Cancel, Copy, Radius, Backdrop, Watermark, MatchWindow,
    Color0, Color1, Color2, Color3, Color4, Color5, Color6, Black, Thinner, Thicker, Capsule,
    ArrowClassic, ArrowTapered, ArrowOpenV, ArrowDouble, DashedLine, PolylineMode, ShapeStroke, ShapeDashed, ShapeFilled,
    LongShot, Record,
    Apply, Clipboard, Crop, Rotate, Flip, Ocr, Redact, Formula, Translate,
    ShapeGroup, BrushGroup, MaskGroup, MoveToolbar, SaveMenu,
    StrokeSmall, StrokeMedium, StrokeLarge, Thickness, Eyedropper, ClearAnnotations, BarcodeFirst,
};

constexpr bool in_place_tool_enabled(Item item, bool ready) {
    return item == Item::Translate || item == Item::Cancel || item == Item::MoveToolbar ||
           (ready && (item == Item::Pin || item == Item::Shelve || item == Item::Save ||
                      item == Item::SaveMenu || item == Item::Copy));
}

enum class BarcodeButton { Primary, Copy, Dismiss, Count };
inline constexpr size_t barcode_button_count = static_cast<size_t>(BarcodeButton::Count);
constexpr bool is_barcode_item(Item item) { return item >= Item::BarcodeFirst; }
constexpr size_t barcode_slot(Item item) { return static_cast<size_t>(item) - static_cast<size_t>(Item::BarcodeFirst); }
constexpr size_t barcode_index(Item item) { return barcode_slot(item) / barcode_button_count; }
constexpr BarcodeButton barcode_button(Item item) { return static_cast<BarcodeButton>(barcode_slot(item) % barcode_button_count); }
constexpr Item barcode_item(size_t index, BarcodeButton button) {
    return static_cast<Item>(static_cast<size_t>(Item::BarcodeFirst) + index * barcode_button_count + static_cast<size_t>(button));
}

enum class ToolbarUse { Capture, Pin, PinViewport, CollageSource, CollageResult };

inline constexpr std::array annotation_colors{0xfffa414a, 0xffff962e, 0xffffda38, 0xff22c884,
                                               0xff2383ff, 0xffffffff, 0xff1f2633};
constexpr uint32_t annotation_swatch(Item item) {
    return item == Item::Black ? 0xff000000u : annotation_colors[static_cast<size_t>(item) - static_cast<size_t>(Item::Color0)];
}

constexpr int stroke_preset(Item item) {
    return item == Item::StrokeSmall ? 2 : item == Item::StrokeMedium ? 5 : item == Item::StrokeLarge ? 10 : 0;
}
constexpr int toolbar_size_value(Tool tool, int step) {
    if (tool == Tool::Text) return annotation_text_size(step);
    if (pixel_mask_tool(tool) || tool == Tool::Eraser) return annotation_block_size(step);
    return step;
}
int slider_thumb(Rect slider, int dpi, Tool tool, int step);
int slider_step(Rect slider, int dpi, Tool tool, int x);

struct ToolButton {
    Item item;
    Rect frame;
};

struct ToolbarLayout {
    Rect main;
    Rect style;
    Rect side;
    std::vector<ToolButton> buttons;
    int dpi{96};

    std::optional<Item> hit(Point cursor) const;
    Rect frame(Item item) const;
};

struct ToolbarState : AnnotationStyle {
    std::optional<Tool> selected_tool;
    Tool active{Tool::Select};
    bool pin_on_enter{};
    bool undo{};
    bool redo{};
    bool can_clear{};
    bool rounded{};
    BackdropStyle backdrop{BackdropStyle::None};
    bool cropping{};
    bool watermark{};
    bool redacting{};
    bool eyedropper{};
    bool in_place{}, translation_ready{};
    std::optional<Item> hover;
    std::optional<Item> focus;

    Tool style_tool() const { return selected_tool.value_or(active); }
    void select_tool(Tool tool);
    Item displayed_tool(Item item) const;
    bool enabled(Item item) const;

private:
    std::array<Item, 3> recent_tools_{Item::Rectangle, Item::Pen, Item::Mosaic};
};

int dip(int value, int dpi);
std::optional<Tool> tool_for(Item item);
std::optional<Item> tool_group(Tool tool);
std::span<const Item> group_variants(Item item);
std::wstring item_label(Item item, bool chinese, bool redacting, const CanvasKeys* keys, bool review_translation);
ToolbarLayout layout_toolbar(Rect selection, Rect available, int dpi, Tool active, bool pin_on_enter,
                             ToolbarUse use = ToolbarUse::Capture, bool has_history = false,
                             std::optional<Point> manual_top_right = {}, bool show_shelve = false);
void draw_capture_glyph(Painter& pen, Item item, Point center, float scale, D2D1_COLOR_F ink);
enum class SaveSymbol;
void draw_save_glyph(Painter& pen, SaveSymbol symbol, Point center, float scale, D2D1_COLOR_F ink);
void draw_tool_corner(Painter& pen, Point corner, float scale, D2D1_COLOR_F ink);
void draw_tool_icon(Painter& pen, Item item, Point center, int dpi, D2D1_COLOR_F ink);
void paint_toolbar(Painter& pen, const ToolbarLayout& layout, const ToolbarState& state,
                   const Palette& palette, bool chinese, bool editing_pin = false,
                   Appearance appearance = Appearance::System, SurfaceStyle surface = SurfaceStyle::Classic);
Rect selection_label_bounds(Rect selection, Rect available, int dpi, bool tentative);
const wchar_t* backdrop_style_label(BackdropStyle style, bool chinese);
const wchar_t* backdrop_aspect_label(BackdropAspectRatio aspect, bool chinese);
void paint_selection(Painter& pen, Rect selection, Rect available, int dpi, const Palette& palette,
                     bool tentative, bool chinese, Point native_size = {}, const wchar_t* snap_layer = nullptr,
                     int radius = 0, Appearance appearance = Appearance::System, SurfaceStyle surface = SurfaceStyle::Classic,
                     BackdropStyle backdrop = BackdropStyle::None);

} // namespace wsnip::win
