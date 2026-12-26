#include "win/selection_view.hpp"

#include <cstdlib>
#include <limits>

namespace wsnip::win {
namespace {
constexpr int padding = 4;
constexpr int button = 25;
constexpr int gap = 8;
constexpr int bar_height = 34;
constexpr int label_height = 22;
constexpr std::array tools{Item::Pointer, Item::ShapeGroup, Item::BrushGroup, Item::Arrow, Item::Text,
                           Item::Number, Item::MaskGroup, Item::Eraser};
constexpr std::array actions{Item::LongShot, Item::Record, Item::Pin, Item::Shelve, Item::Save, Item::Cancel, Item::Copy};
constexpr std::array shapes{Item::Rectangle, Item::Ellipse, Item::Spotlight};
constexpr std::array brushes{Item::Pen, Item::Highlight, Item::Line};
constexpr std::array masks{Item::Mosaic, Item::Blur};

bool is_group(Item item) { return item >= Item::ShapeGroup && item <= Item::MaskGroup; }

size_t group_index(Item group) { return static_cast<size_t>(group) - static_cast<size_t>(Item::ShapeGroup); }

bool wide(Item item, bool pin) {
    return item == Item::Apply || (item == Item::Copy && !pin) || (item == Item::Pin && pin);
}

} // namespace

void draw_tool_icon(Painter& pen, Item item, Point middle, int dpi, D2D1_COLOR_F ink) {
    const float scale = dpi / 96.0f;
    const auto at = [&](int x, int y) { return Point{middle.x + dip(x, dpi), middle.y + dip(y, dpi)}; };
    const auto area = [&](int l, int t, int r, int b) {
        const auto start = at(l, t);
        const auto end = at(r, b);
        return Rect{start.x, start.y, end.x, end.y};
    };
    const auto line = [&](int ax, int ay, int bx, int by) { pen.line(at(ax, ay), at(bx, by), ink, 1.4f * scale); };
    const auto ring = [&](float r) { pen.ring(middle, r * scale, ink, 1.4f * scale); };
    const auto outline = [&](Rect r) { pen.round_border(r, 1.8f * scale, ink, 1.4f * scale); };
    switch (item) {
    case Item::MoveToolbar:
        for (int y : {-4, 0, 4}) for (int x : {-2, 2}) pen.circle(at(x, y), 1.2f * scale, ink);
        break;
    case Item::Pointer:
        line(-5, -7, -5, 6); line(-5, -7, 6, 2); line(-5, 6, -1, 2); line(-1, 2, 6, 2); line(-1, 2, 2, 7);
        break;
    case Item::Rectangle: outline(area(-7, -5, 7, 5)); break;
    case Item::Ellipse:
        pen.target().DrawEllipse(D2D1::Ellipse(vector(middle), 7 * scale, 5.5f * scale), pen.brush(ink), 1.4f * scale);
        break;
    case Item::Arrow: line(-6, 6, 6, -6); line(0, -6, 6, -6); line(6, -6, 6, 0); break;
    case Item::Line: line(-6, 6, 6, -6); break;
    case Item::Pen: line(-6, 6, 5, -5); line(3, -7, 7, -3); line(-6, 6, -5, 1); break;
    case Item::Highlight:
        pen.line(at(-3, 2), at(5, -6), ink, 4 * scale); line(-5, 6, -1, 6); line(-5, 6, -3, 2);
        break;
    case Item::Text: line(-5, -5, 5, -5); line(0, -5, 0, 6); line(-2, 6, 2, 6); break;
    case Item::Number: ring(6.7f); pen.centered(area(-6, -7, 6, 6), L"1", 8 * scale, ink, true); break;
    case Item::Mosaic:
        outline(area(-7, -7, 7, 7));
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x)
                if ((x + y) % 2 == 0) pen.fill(area(-6 + 3*x, -6 + 3*y, -3 + 3*x, -3 + 3*y), ink);
        break;
    case Item::Blur:
        ring(6.4f);
        for (int y : {-3, 0, 3}) for (int x : {-3, 0, 3}) pen.circle(at(x, y), 0.7f * scale, ink);
        break;
    case Item::Spotlight: ring(6.2f); pen.circle(middle, 2 * scale, ink); break;
    case Item::Eraser:
        line(-7, 1, 1, -7); line(1, -7, 7, -1); line(7, -1, 0, 6); line(0, 6, -3, 6);
        line(-3, 6, -7, 1); line(-4, -2, 3, 3); line(0, 6, 7, 6);
        break;
    case Item::Undo:
    case Item::Redo: {
        const int direction = item == Item::Undo ? 1 : -1;
        const auto stroke = [&](int ax, int ay, int bx, int by) { line(ax * direction, ay, bx * direction, by); };
        stroke(-7, -2, -3, -6); stroke(-7, -2, -3, 2); stroke(-7, -2, 1, -2);
        stroke(1, -2, 5, 0); stroke(5, 0, 5, 3); stroke(5, 3, 3, 5); stroke(3, 5, -1, 5);
        break;
    }
    case Item::Pin:
        line(-4, -6, 4, -6); line(-2, -6, -2, 0); line(2, -6, 2, 0); line(-5, 2, 5, 2);
        line(-5, 2, -2, 0); line(5, 2, 2, 0); line(0, 2, 0, 7);
        break;
    case Item::Shelve:
        // Clean bookmark ribbon icon (matches MSnip manual screenshot staging).
        line(-4, -7, 4, -7); line(-4, -7, -4, 6); line(4, -7, 4, 6);
        line(-4, 6, 0, 2); line(0, 2, 4, 6);
        break;
    case Item::Save:
        line(0, -7, 0, 2); line(-3, -1, 0, 2); line(0, 2, 3, -1);
        line(-6, 1, -6, 6); line(-6, 6, 6, 6); line(6, 1, 6, 6);
        break;
    case Item::Cancel: line(-5, -5, 5, 5); line(5, -5, -5, 5); break;
    case Item::Apply: case Item::Copy: line(-6, 0, -2, 4); line(-2, 4, 6, -5); break;
    case Item::Clipboard:
        outline(area(-3, -3, 6, 7)); line(-6, 3, -6, -7); line(-6, -7, 3, -7);
        break;
    case Item::Crop:
        line(-5, -8, -5, 5); line(-5, 5, 8, 5); line(-8, -5, 5, -5); line(5, -5, 5, 8);
        break;
    case Item::Rotate:
        line(-5, 3, -6, -1); line(-6, -1, -3, -6); line(-3, -6, 3, -6); line(3, -6, 6, -2);
        line(6, -2, 6, 3); line(6, 3, 2, 6); line(6, 3, 2, 2); line(6, 3, 7, 7);
        break;
    case Item::Flip:
        line(0, -7, 0, 7); line(-2, -4, -7, 3); line(-7, 3, -2, 3);
        line(2, -4, 7, 3); line(7, 3, 2, 3);
        break;
    case Item::Translate:
        line(-8, 3, -4, -6); line(-4, -6, 0, 3); line(-6, -1, -2, -1);
        line(1, -2, 8, -2); line(4, -5, 4, -2); line(2, 0, 7, 6); line(7, 0, 2, 6);
        break;
    case Item::Formula:
        line(-7, 0, -5, 0); line(-5, 0, -3, 5); line(-3, 5, 0, -6); line(0, -6, 7, -6);
        line(1, 3, 6, -2); line(1, -2, 6, 3);
        break;
    case Item::Ocr:
        line(-7, -3, -7, -7); line(-7, -7, -3, -7); line(3, -7, 7, -7); line(7, -7, 7, -3);
        line(-7, 3, -7, 7); line(-7, 7, -3, 7); line(3, 7, 7, 7); line(7, 7, 7, 3);
        line(-4, -3, 4, -3); line(-4, 0, 4, 0); line(-4, 3, 2, 3);
        break;
    case Item::Radius: pen.round_border(area(-6, -6, 6, 6), 4 * scale, ink, 1.4f * scale); break;
    case Item::Backdrop:
        outline(area(-7, -6, 7, 6));
        pen.round_border(area(-4, -3, 4, 3), 1.4f * scale, ink, 1.2f * scale);
        pen.circle(at(-5, -4), 1.0f * scale, ink);
        pen.circle(at(5, 4), 1.0f * scale, ink);
        break;
    case Item::Watermark:
        // Geometric stamp / watermark emblem instead of raw text glyph.
        outline(area(-7, -6, 7, 6));
        line(-4, 2, -1, -2); line(-1, -2, 1, 1); line(1, 1, 4, -3);
        pen.circle(at(-3, -3), 1.1f * scale, ink);
        break;
    case Item::LongShot:
        outline(area(-7, -7, 7, 7)); line(0, -4, 0, 4);
        line(-2, -2, 0, -4); line(0, -4, 2, -2); line(-2, 2, 0, 4); line(0, 4, 2, 2);
        break;
    case Item::Record:
        outline(area(-7, -5, 3, 5)); line(3, -1, 7, -4); line(7, -4, 7, 4); line(7, 4, 3, 1);
        break;
    case Item::MatchWindow: outline(area(-7, -5, 7, 6)); line(-7, -1, 7, -1); break;
    case Item::Thinner: line(-5, 0, 5, 0); break;
    case Item::Thicker: line(-5, 0, 5, 0); line(0, -5, 0, 5); break;
    case Item::Capsule:
        outline(area(-8, -6, 8, 6)); pen.centered(area(-6, -7, 6, 6), L"T", 9 * scale, ink, true);
        break;
    case Item::ArrowClassic:
        line(-6, 5, 4, -5);
        pen.line(at(0, -6), at(6, -6), ink, 1.5f * scale);
        pen.line(at(6, -6), at(6, 0), ink, 1.5f * scale);
        pen.line(at(0, -6), at(6, 0), ink, 1.4f * scale);
        break;
    case Item::ArrowTapered:
        // Tapered dart arrow emblem.
        pen.line(at(-6, 6), at(5, -5), ink, 2.2f * scale);
        line(-1, -5, 6, -6); line(6, -6, 5, 1); line(2, -2, -1, -5); line(2, -2, 5, 1);
        break;
    case Item::ArrowOpenV:
        line(-6, 6, 6, -6); line(1, -6, 6, -6); line(6, -6, 6, -1);
        break;
    case Item::ArrowDouble:
        line(-5, 5, 5, -5);
        line(-6, 1, -6, 6); line(-6, 6, -1, 6);
        line(1, -6, 6, -6); line(6, -6, 6, -1);
        break;
    case Item::DashedLine:
        line(-7, 0, -3, 0); line(-1, 0, 2, 0); line(4, 0, 7, 0);
        break;
    case Item::ShapeStroke:
        outline(area(-6, -5, 6, 5));
        break;
    case Item::ShapeDashed:
        line(-6, -5, -2, -5); line(2, -5, 6, -5);
        line(-6, 5, -2, 5); line(2, 5, 6, 5);
        line(-6, -5, -6, -1); line(-6, 2, -6, 5);
        line(6, -5, 6, -1); line(6, 2, 6, 5);
        break;
    case Item::ShapeFilled: {
        D2D1_COLOR_F soft = ink;
        soft.a *= 0.30f;
        pen.round(area(-6, -5, 6, 5), 1.8f * scale, soft);
        outline(area(-6, -5, 6, 5));
        break;
    }
    default: break;
    }
}

int dip(int value, int dpi) { return MulDiv(value, dpi, 96); }

std::optional<Tool> tool_for(Item item) {
    if (item >= Item::Pointer && item <= Item::Eraser)
        return static_cast<Tool>(static_cast<int>(item));
    return std::nullopt;
}

std::optional<Item> tool_group(Tool tool) {
    switch (tool) {
    case Tool::Rectangle: case Tool::Ellipse: case Tool::Spotlight: return Item::ShapeGroup;
    case Tool::Pen: case Tool::Highlight: case Tool::Line: return Item::BrushGroup;
    case Tool::Mosaic: case Tool::Blur: return Item::MaskGroup;
    default: return std::nullopt;
    }
}

std::span<const Item> group_variants(Item item) {
    switch (item) {
    case Item::ShapeGroup: return shapes;
    case Item::BrushGroup: return brushes;
    case Item::MaskGroup: return masks;
    default: return {};
    }
}

void ToolbarState::select_tool(Tool tool) {
    active = tool;
    if (const auto group = tool_group(tool)) recent_tools_[group_index(*group)] = static_cast<Item>(tool);
}

Item ToolbarState::displayed_tool(Item item) const {
    return is_group(item) ? recent_tools_[group_index(item)] : item;
}

bool ToolbarState::enabled(Item item) const {
    if (item == Item::Undo && !undo) return false;
    if (item == Item::Redo && !redo) return false;
    return !in_place || in_place_tool_enabled(item, translation_ready);
}

std::wstring item_label(Item item, bool chinese, bool redacting, const CanvasKeys* keys, bool review_translation) {
    const auto key = [&](CanvasAction action) {
        return canvas_key_name((keys ? *keys : default_canvas_keys)[canvas_index(action)]);
    };
    const auto caption = [](const wchar_t* title, const std::wstring& chord) {
        return std::wstring(title) + L" · " + chord;
    };
    switch (item) {
    case Item::Pointer: return chinese ? L"选择" : L"Select";
    case Item::MoveToolbar: return chinese ? L"移动标注栏 · 拖动或按方向键，双击或回车复位"
                                           : L"Move toolbar · Drag or use arrows, double-click or press Enter to reset";
    case Item::ShapeGroup: return chinese ? L"形状" : L"Shapes";
    case Item::BrushGroup: return chinese ? L"笔刷" : L"Brushes";
    case Item::MaskGroup: return chinese ? L"打码" : L"Masking";
    case Item::Rectangle: return caption(chinese ? L"矩形" : L"Rectangle", keys ? key(CanvasAction::Rectangle) + L" / 1" : L"1");
    case Item::Ellipse: return caption(chinese ? L"椭圆" : L"Ellipse", keys ? L"Shift+" + key(CanvasAction::Rectangle) + L" / 2" : L"2");
    case Item::Arrow: return caption(chinese ? L"箭头" : L"Arrow", key(CanvasAction::Arrow));
    case Item::Line: return chinese ? L"直线 · 4" : L"Line · 4";
    case Item::Pen: return caption(chinese ? L"画笔" : L"Pen", key(CanvasAction::Pen));
    case Item::Highlight: return caption(chinese ? L"荧光笔" : L"Highlighter", keys ? L"Shift+" + key(CanvasAction::Pen) + L" / 6" : L"6");
    case Item::Text: return caption(chinese ? L"文字" : L"Text", key(CanvasAction::Text));
    case Item::Number: return caption(chinese ? L"序号" : L"Number", key(CanvasAction::Number));
    case Item::Mosaic: return caption(chinese ? L"马赛克" : L"Mosaic", key(CanvasAction::Mosaic));
    case Item::Blur: return caption(chinese ? L"模糊" : L"Blur", key(CanvasAction::Blur) + (keys ? L" / Shift+" + key(CanvasAction::Mosaic) : L""));
    case Item::Redact:
        return redacting ? (chinese ? L"取消离线扫描" : L"Cancel offline scan")
                         : (chinese ? L"一键隐码 · 自动遮盖敏感信息" : L"Auto-redact sensitive text");
    case Item::Spotlight: return chinese ? L"聚光灯 · 9" : L"Spotlight · 9";
    case Item::Eraser: return caption(chinese ? L"橡皮擦" : L"Eraser", key(CanvasAction::Eraser));
    case Item::Undo: return chinese ? L"撤销 · Ctrl+Z" : L"Undo · Ctrl+Z";
    case Item::Redo: return chinese ? L"重做 · Ctrl+Shift+Z" : L"Redo · Ctrl+Shift+Z";
    case Item::Pin: return caption(chinese ? L"桌面贴图" : L"Pin to desktop", key(CanvasAction::Pin));
    case Item::Save:
        return caption(chinese ? L"保存" : L"Save", key(CanvasAction::Save)) +
            (chinese ? L" / 另存为 · Shift+" : L" / Save as · Shift+") + key(CanvasAction::Save);
    case Item::Cancel: return caption(chinese ? L"取消" : L"Cancel", keys ? key(CanvasAction::Cancel) + L" / Esc" : L"Esc");
    case Item::Copy: return caption(chinese ? L"复制" : L"Copy", keys ? key(CanvasAction::Copy) : L"Enter");
    case Item::Apply: return chinese ? L"应用修改 · Enter" : L"Apply edits · Enter";
    case Item::Clipboard: return chinese ? L"复制拼图 · Ctrl+C" : L"Copy collage · Ctrl+C";
    case Item::Crop: return chinese ? L"裁剪 · K" : L"Crop · K";
    case Item::Rotate: return chinese ? L"顺时针旋转 · R" : L"Rotate right · R";
    case Item::Flip: return chinese ? L"水平翻转 · F" : L"Flip horizontally · F";
    case Item::BarcodeFirst: break;
    case Item::Formula: return caption(chinese ? L"公式转 LaTeX" : L"Formula to LaTeX", L"Shift+" + key(CanvasAction::Ocr));
    case Item::Ocr: return caption(chinese ? L"离线识字" : L"Offline OCR", key(CanvasAction::Ocr));
    case Item::Translate: {
        const auto in_place = chinese ? L"原位翻译" : L"In-place translation";
        const auto review = chinese ? L"双栏翻译" : L"Translation review";
        const auto shortcut = key(CanvasAction::Translate);
        return caption(review_translation ? review : in_place, shortcut) + L" / " +
               caption(review_translation ? in_place : review, L"Alt+" + shortcut);
    }
    case Item::Radius: return caption(chinese ? L"导出圆角" : L"Rounded corners", key(CanvasAction::Radius));
    case Item::Backdrop:
        return chinese ? L"美化衬底 · 点击切换（右键选风格与比例）"
                       : L"Beautify backdrop · Click to cycle (right-click for styles & aspect)";
    case Item::Watermark:
        return caption(chinese ? L"快捷水印" : L"Watermark", key(CanvasAction::Watermark)) +
            L" / Shift+" + key(CanvasAction::Watermark) + (chinese ? L" 设置" : L" settings");
    case Item::LongShot: return caption(chinese ? L"滚动长截图" : L"Scrolling capture", key(CanvasAction::Scroll));
    case Item::Record: return caption(chinese ? L"区域录屏" : L"Region recording", key(CanvasAction::Record));
    case Item::Shelve: return chinese ? L"加入暂存架（不改剪贴板）" : L"Add to shelf (keeps clipboard)";
    case Item::MatchWindow:
        return caption(chinese ? L"对齐窗口" : L"Align window", key(CanvasAction::MatchWindow)) +
            (chinese ? L" / 独立截图 · Alt+" : L" / Capture window · Alt+") + key(CanvasAction::MatchWindow);
    case Item::Thinner: return chinese ? L"减小笔触  [ / -" : L"Thinner  [ / -";
    case Item::Thicker: return chinese ? L"增大笔触  ] / =" : L"Thicker  ] / =";
    case Item::Capsule:
        return keys ? caption(chinese ? L"文字胶囊" : L"Text capsule", key(CanvasAction::Capsule)) :
            chinese ? L"文字胶囊" : L"Text capsule";
    case Item::ArrowClassic: return chinese ? L"经典箭头" : L"Classic arrow";
    case Item::ArrowTapered: return chinese ? L"渐宽燕尾箭头" : L"Tapered arrow";
    case Item::ArrowOpenV: return chinese ? L"开放 V 形箭头" : L"Open V arrow";
    case Item::ArrowDouble: return chinese ? L"双向箭头" : L"Double-headed arrow";
    case Item::DashedLine: return chinese ? L"实线 / 虚线切换" : L"Solid / dashed toggle";
    case Item::ShapeStroke: return chinese ? L"实线空心框" : L"Solid outline";
    case Item::ShapeDashed: return chinese ? L"虚线空心框" : L"Dashed outline";
    case Item::ShapeFilled: return chinese ? L"柔光填充框" : L"Tinted fill";
    case Item::Color0: return chinese ? L"红色" : L"Red";
    case Item::Color1: return chinese ? L"橙色" : L"Orange";
    case Item::Color2: return chinese ? L"黄色" : L"Yellow";
    case Item::Color3: return chinese ? L"绿色" : L"Green";
    case Item::Color4: return chinese ? L"蓝色" : L"Blue";
    case Item::Color5: return chinese ? L"白色" : L"White";
    case Item::Color6: return chinese ? L"深灰色" : L"Charcoal";
    }
    return L"";
}

std::optional<Item> ToolbarLayout::hit(Point cursor) const {
    for (const auto& b : buttons) if (b.frame.contains(cursor)) return b.item;
    return std::nullopt;
}

Rect ToolbarLayout::frame(Item item) const {
    for (const auto& b : buttons) if (b.item == item) return b.frame;
    return {};
}

ToolbarLayout layout_toolbar(Rect selection, Rect available, int dpi, Tool active, bool pin_on_enter,
                             ToolbarUse use, bool has_history, std::optional<Point> manual_top_right, bool show_shelve) {
    ToolbarLayout layout;
    layout.dpi = dpi;
    if (available.empty() || selection.empty()) return layout;
    const bool embedded = use == ToolbarUse::CollageSource || use == ToolbarUse::CollageResult;
    if (embedded) manual_top_right.reset();
    auto include = [use, show_shelve](Item item) {
        if (item == Item::LongShot || item == Item::Record) return use == ToolbarUse::Capture;
        if (item == Item::Shelve) return use == ToolbarUse::Capture && show_shelve;
        if (item == Item::Pin) return use != ToolbarUse::CollageSource && use != ToolbarUse::PinViewport;
        if (item == Item::Save) return use != ToolbarUse::CollageSource;
        return true;
    };
    const auto slots = 2 + static_cast<int>(tools.size() + std::ranges::count_if(actions, include)) +
        (use == ToolbarUse::CollageResult ? 1 : 0);
    const int pad = dip(padding, dpi);
    const int height = dip(bar_height, dpi);
    const int spacing = dip(gap, dpi);
    const int flexible = available.width() - 4 * pad - slots;
    if (flexible < 0 || available.height() < height) return layout;
    constexpr int groups = 3;
    const int grip_width = embedded ? 0 : std::min(dip(18, dpi), flexible / 3);
    const int remaining = flexible - grip_width;
    const int chevron_width = std::min(dip(10, dpi), remaining / (groups * 2));
    const int primary_extra = std::min(dip(40, dpi), remaining - groups * chevron_width);
    const int gap_width = 4 * pad + grip_width + groups * chevron_width + primary_extra;
    const int unit = std::min(dip(button, dpi), (available.width() - gap_width) / slots);
    const int width = unit * slots + gap_width;
    const int history_width = 2 * unit + pad;
    const bool redact = active == Tool::Mosaic || active == Tool::Blur;
    const int style_height = active != Tool::Select && available.height() >= 2 * height + spacing ? height + spacing : 0;
    const int below = selection.bottom + spacing;
    const int above = selection.top - spacing - height - style_height - dip(label_height + 4, dpi);
    const int right = std::clamp(manual_top_right ? manual_top_right->x : selection.right, available.left + width, available.right);
    int top = below;
    bool style_above = false;
    if (manual_top_right) {
        top = std::clamp(manual_top_right->y, available.top, available.bottom - height);
        if (top + height + style_height > available.bottom) {
            if (top - style_height >= available.top) style_above = true;
            else top = available.bottom - height - style_height;
        }
    } else if (below + height + style_height > available.bottom) {
        top = above;
        if (top < available.top) top = std::max(available.top, available.bottom - height - style_height - spacing);
    }
    // Reserve the history prefix when placing the toolbar, even when it is hidden.
    const int main_tools_left = right - width + history_width;
    layout.main = {has_history ? right - width : main_tools_left, top, right, top + height};
    const Rect grip{layout.main.left + pad, top + pad, layout.main.left + pad + grip_width, top + height - pad};
    int x = grip.right;
    const auto add = [&](Item item) {
        int size = unit;
        if (wide(item, pin_on_enter && !embedded && use != ToolbarUse::PinViewport)) size += primary_extra;
        if (is_group(item)) size += chevron_width;
        layout.buttons.push_back({item, {x, top + pad, x + size, top + height - pad}});
        x += size;
    };
    if (has_history) {
        add(Item::Undo);
        add(Item::Redo);
        x += pad;
    }
    for (const auto item : tools) add(item);
    x += pad;
    for (const auto item : actions) {
        if (!include(item)) continue;
        if (embedded && item == Item::Copy) {
            if (use == ToolbarUse::CollageResult) add(Item::Clipboard);
            add(Item::Apply);
        } else add(use == ToolbarUse::PinViewport && item == Item::Copy ? Item::Apply : item);
    }
    if (style_height) {
        const auto group = tool_group(active);
        const auto variants = group ? group_variants(*group) : std::span<const Item>{};
        const bool text = active == Tool::Text;
        const bool arrow = active == Tool::Arrow;
        const bool line = active == Tool::Line;
        const bool shape = active == Tool::Rectangle || active == Tool::Ellipse;
        const int extra_style_buttons = (text ? 1 : 0) + (arrow ? 5 : 0) + (line ? 1 : 0) + (shape ? 3 : 0);
        const int variant_gap = (variants.empty() && extra_style_buttons == 0) ? 0 : pad;
        const int sub_divider_gap = ((shape && !variants.empty()) || arrow) ? pad : 0;
        const int thickness_readout = std::min(dip(22, dpi), available.width() / 6);
        const int redact_gap = redact ? dip(6, dpi) : 0;
        const int redact_button = redact ? std::min(dip(96, dpi), available.width() / 2) : 0;
        const int style_fixed = 2 * pad + thickness_readout + variant_gap + sub_divider_gap + redact_gap + redact_button;
        const bool show_colors = !redact && active != Tool::Spotlight && active != Tool::Eraser;
        const int style_slots = static_cast<int>(variants.size()) + 2 + extra_style_buttons +
            (show_colors ? static_cast<int>(annotation_colors.size()) : 0);
        const int style_unit = std::max(1, std::min(unit, (available.width() - style_fixed) / style_slots));
        const int style_width = style_slots * style_unit + style_fixed;
        const int style_top = style_above ? top - style_height : top + height + spacing;
        const int left = std::clamp(main_tools_left + grip_width, available.left, std::max(available.left, available.right - style_width));
        layout.style = {left, style_top, std::min(left + style_width, available.right), style_top + height};
        x = left + pad;
        const auto add_style = [&](Item item, int width) {
            const auto end = std::min(x + width, layout.style.right - pad);
            if (end > x) layout.buttons.push_back({item, {x, style_top + pad, end, style_top + height - pad}});
            x += width;
        };
        for (const auto item : variants) add_style(item, style_unit);
        if (shape) {
            x += sub_divider_gap;
            add_style(Item::ShapeStroke, style_unit);
            add_style(Item::ShapeDashed, style_unit);
            add_style(Item::ShapeFilled, style_unit);
        } else if (arrow) {
            add_style(Item::ArrowClassic, style_unit);
            add_style(Item::ArrowTapered, style_unit);
            add_style(Item::ArrowOpenV, style_unit);
            add_style(Item::ArrowDouble, style_unit);
            x += sub_divider_gap;
            add_style(Item::DashedLine, style_unit);
        } else if (line) {
            add_style(Item::DashedLine, style_unit);
        } else if (text) {
            add_style(Item::Capsule, style_unit);
        }
        x += variant_gap;
        add_style(Item::Thinner, style_unit);
        x += thickness_readout;
        add_style(Item::Thicker, style_unit);
        if (redact) {
            x += redact_gap;
            add_style(Item::Redact, redact_button);
        } else if (show_colors) {
            for (size_t i = 0; i < annotation_colors.size(); ++i)
                add_style(static_cast<Item>(static_cast<int>(Item::Color0) + i), style_unit);
        }
    }
    const int side_width = dip(30, dpi);
    const int side_slots = embedded ? 5 : use == ToolbarUse::Capture ? 7 : use == ToolbarUse::PinViewport ? 2 : 3;
    const int side_unit = std::min(unit, std::max(1, (available.height() - 2 * pad) / side_slots));
    const int side_height = side_unit * side_slots + 2 * pad;
    x = selection.right + spacing;
    if (x + side_width > available.right) x = selection.left - spacing - side_width;
    int y = std::clamp(selection.top, available.top, std::max(available.top, available.bottom - side_height));
    if (x < available.left) {
        x = std::max(available.left, available.right - side_width - spacing);
        y = std::max(available.top, y + spacing);
    }
    layout.side = {x, y, x + side_width, y + side_height};
    if (manual_top_right) {
        // Keep the selection actions reachable even when the user parks the toolbar over them.
        const Rect reserved = unite({right - width, top, right, top + height}, layout.style);
        if (!intersect(reserved, layout.side).empty()) {
            const auto side = layout.side;
            int distance = std::numeric_limits<int>::max();
            for (Point delta : {Point{0, reserved.top - spacing - side.bottom}, Point{0, reserved.bottom + spacing - side.top},
                                Point{reserved.left - spacing - side.right, 0}, Point{reserved.right + spacing - side.left, 0}}) {
                const Rect candidate = side.offset(delta.x, delta.y);
                const int travel = std::abs(delta.x) + std::abs(delta.y);
                if (intersect(candidate, available) == candidate && travel < distance) {
                    layout.side = candidate;
                    distance = travel;
                }
            }
        }
    }
    x = layout.side.left;
    y = layout.side.top;
    y += pad;
    const auto add_side = [&](Item item) {
        layout.buttons.push_back({item, {x + pad, y, x + side_width - pad, y + side_unit}});
        y += side_unit;
    };
    add_side(Item::Radius);
    if (use == ToolbarUse::Capture) add_side(Item::Backdrop);
    add_side(Item::Watermark);
    if (embedded) {
        for (const auto item : {Item::Crop, Item::Rotate, Item::Flip}) add_side(item);
    } else if (use != ToolbarUse::PinViewport) {
        add_side(Item::MatchWindow);
        if (use == ToolbarUse::Capture) {
            add_side(Item::Ocr);
            add_side(Item::Formula);
            add_side(Item::Translate);
        }
    }
    // Keep the first Tab on the primary actions. Shift+Tab can reach the grip from the canvas.
    if (!grip.empty()) layout.buttons.push_back({Item::MoveToolbar, grip});
    return layout;
}

void paint_toolbar(Painter& pen, const ToolbarLayout& layout, const ToolbarState& state,
                   const Palette& palette, bool chinese, bool editing_pin,
                   Appearance appearance, SurfaceStyle surface) {
    const auto scale = layout.dpi / 96.0f;
    const auto theme = UiTheme::load(appearance, surface);
    for (const auto panel : {layout.main, layout.style, layout.side}) {
        if (panel.empty()) continue;
        if (palette.contrast) {
            pen.round(panel, 8 * scale, palette.panel);
            pen.round_border(panel, 8 * scale, palette.edge);
        } else {
            paint_porcelain_panel(pen, panel, 9.0f * scale, theme, scale, true);
        }
    }
    if (layout.main.empty()) return;
    for (const auto item : {Item::Redo, Item::Eraser}) {
        const auto before_divider = layout.frame(item);
        if (before_divider.empty()) continue;
        const auto x = before_divider.right + dip(2, layout.dpi);
        pen.line({x, layout.main.top + dip(7, layout.dpi)}, {x, layout.main.bottom - dip(7, layout.dpi)},
                 palette.contrast ? palette.edge : theme.divider);
    }
    if (!layout.style.empty()) {
        const auto draw_style_divider = [&](Item before_item, Item after_item) {
            const auto a = layout.frame(before_item);
            const auto b = layout.frame(after_item);
            if (a.empty() || b.empty() || b.left <= a.right + 1) return;
            const int x = (a.right + b.left) / 2;
            pen.line({x, layout.style.top + dip(7, layout.dpi)}, {x, layout.style.bottom - dip(7, layout.dpi)},
                     palette.contrast ? palette.edge : theme.divider);
        };
        draw_style_divider(Item::Spotlight, Item::ShapeStroke);
        draw_style_divider(Item::ArrowDouble, Item::DashedLine);
        draw_style_divider(Item::ShapeFilled, Item::Thinner);
        draw_style_divider(Item::DashedLine, Item::Thinner);
        draw_style_divider(Item::Capsule, Item::Thinner);
    }
    for (const auto& [item, r] : layout.buttons) {
        if (is_barcode_item(item)) continue;
        const bool primary = wide(item, state.pin_on_enter);
        const bool disabled = !state.enabled(item);
        const auto icon = state.displayed_tool(item);
        const auto tool = tool_for(icon);
        const bool active = (tool && *tool == state.active && *tool != Tool::Select) ||
            (item == Item::Radius && state.rounded) || (item == Item::Backdrop && state.backdrop != BackdropStyle::None) ||
            (item == Item::Watermark && state.watermark) || (item == Item::Crop && state.cropping) ||
            (item == Item::Capsule && state.capsule) || (item == Item::Translate && state.in_place) ||
            (item == Item::ArrowClassic && state.arrow_style == ArrowStyle::Classic) ||
            (item == Item::ArrowTapered && state.arrow_style == ArrowStyle::Tapered) ||
            (item == Item::ArrowOpenV && state.arrow_style == ArrowStyle::OpenV) ||
            (item == Item::ArrowDouble && state.arrow_style == ArrowStyle::Double) ||
            (item == Item::DashedLine && state.dashed) ||
            (item == Item::ShapeStroke && state.shape_style == ShapeStyle::Stroke) ||
            (item == Item::ShapeDashed && state.shape_style == ShapeStyle::Dashed) ||
            (item == Item::ShapeFilled && state.shape_style == ShapeStyle::Filled);
        const bool swatch = item >= Item::Color0 && item <= Item::Color6;
        const auto swatch_color = swatch ? annotation_colors[static_cast<size_t>(item) - static_cast<size_t>(Item::Color0)] : 0u;
        const bool selected_swatch = swatch && swatch_color == state.selected_color;
        const bool filled = !disabled && (primary || (palette.contrast && (active || selected_swatch)));
        if (filled && primary && !palette.contrast) {
            paint_primary_cta(pen, r, 6.0f * scale, theme, state.hover == item, false, scale);
        } else if (filled) {
            pen.round(r, 5 * scale, palette.blue_fill);
        } else if (!disabled && active) {
            pen.round(r, 5.5f * scale, palette.contrast ? palette.selected : theme.active_soft_fill);
        } else if (!disabled && !palette.contrast && state.hover == item) {
            pen.round(r, 5.5f * scale, theme.hover_fill);
        }
        auto ink = disabled ? (palette.contrast ? palette.muted : theme.ink_muted)
                 : filled ? (palette.contrast ? palette.on_blue : theme.on_accent)
                 : active ? (palette.contrast ? palette.blue : theme.accent)
                 : (palette.contrast ? palette.ink : theme.ink_primary);
        if (disabled) ink.a = 0.45f;
        if (palette.contrast && !disabled && state.hover == item)
            pen.round_border(r.inflated(-dip(2, layout.dpi)), 4 * scale, ink, 1.25f * scale);
        if (state.focus == item) {
            if (palette.contrast) pen.round_border(r.inflated(1), 5 * scale, palette.panel, 3 * scale);
            pen.round_border(r.inflated(1), 5.5f * scale, palette.contrast ? palette.ink : theme.accent, 1.5f * scale);
        }
        const Point center{r.left + r.width() / 2, r.top + r.height() / 2};
        if (swatch) {
            pen.circle(center, 6 * scale, color(swatch_color));
            const bool very_light = ((swatch_color >> 16) & 0xff) > 220 && ((swatch_color >> 8) & 0xff) > 220 && (swatch_color & 0xff) > 220;
            const auto swatch_ring = filled ? palette.on_blue
                : palette.contrast ? palette.edge
                : (very_light && !theme.dark) ? color(0x661e293bu)
                : theme.border_strong;
            pen.ring(center, 6 * scale, swatch_ring, std::max(1.0f, 1.1f * scale));
            if (selected_swatch) pen.ring(center, 8 * scale, filled ? palette.on_blue : (palette.contrast ? palette.blue : theme.accent), 1.4f * scale);
        } else if (item == Item::Redact) {
            const auto caption = state.redacting ? (chinese ? L"取消扫描" : L"Cancel scan")
                                                 : (chinese ? L"一键隐码" : L"Auto-redact");
            pen.centered(r, caption, 11.5f * scale, ink, true);
        } else if (primary) {
            const auto caption = editing_pin ? (chinese ? L"应用" : L"Apply") :
                item == Item::Copy ? (chinese ? L"复制" : L"Copy") : (chinese ? L"贴图" : L"Pin");
            draw_tool_icon(pen, item, {r.left + dip(13, layout.dpi), center.y}, layout.dpi, ink);
            pen.centered({r.left + dip(22, layout.dpi), r.top, r.right - dip(3, layout.dpi), r.bottom},
                         caption, 11.5f * scale, ink, true);
        } else if (is_group(item) && r.width() >= dip(22, layout.dpi)) {
            const auto px = [&](int value) { return dip(value, layout.dpi); };
            draw_tool_icon(pen, icon, {center.x - px(4), center.y}, layout.dpi, ink);
            const int arrow = r.right - px(6);
            pen.line({arrow - px(3), center.y - px(1)}, {arrow, center.y + px(2)}, ink, 1.2f * scale);
            pen.line({arrow, center.y + px(2)}, {arrow + px(3), center.y - px(1)}, ink, 1.2f * scale);
        } else if (item == Item::Backdrop && state.backdrop != BackdropStyle::None && !palette.contrast) {
            const auto stops = backdrop_gradient_stops(state.backdrop);
            const auto pill = r.inflated(-dip(4, layout.dpi));
            pen.round(pill, 4.0f * scale, color(0xff000000u | stops.rgb[0]));
            pen.round_border(pill, 4.0f * scale, color(0x88ffffffu), 1.0f * scale);
            pen.round_border(pill.inflated(-dip(3, layout.dpi)), 1.5f * scale,
                             backdrop_is_light(state.backdrop) ? color(0xcc1f2937u) : color(0xeeffffffu), 1.1f * scale);
        } else {
            draw_tool_icon(pen, icon, center, layout.dpi, ink);
        }
    }
    if (!layout.style.empty()) {
        const auto left = layout.frame(Item::Thinner);
        const auto right = layout.frame(Item::Thicker);
        pen.centered({left.right, left.top, right.left, left.bottom}, std::to_wstring(state.thickness), 11 * scale,
                     palette.contrast ? palette.muted : theme.ink_secondary);
    }
}

const wchar_t* backdrop_style_label(BackdropStyle style, bool chinese) {
    switch (style) {
    case BackdropStyle::OceanAurora: return chinese ? L"极光蓝紫" : L"Ocean Aurora";
    case BackdropStyle::WarmSunset:  return chinese ? L"落日暖橙" : L"Warm Sunset";
    case BackdropStyle::EmeraldMist: return chinese ? L"森系青翠" : L"Emerald Mist";
    case BackdropStyle::CleanStudio: return chinese ? L"极简银灰" : L"Clean Studio";
    case BackdropStyle::NoirCarbon:  return chinese ? L"暗夜深空" : L"Noir Carbon";
    case BackdropStyle::None:
    default:                         return chinese ? L"无衬底" : L"No backdrop";
    }
}

const wchar_t* backdrop_aspect_label(BackdropAspectRatio aspect, bool chinese) {
    switch (aspect) {
    case BackdropAspectRatio::Ratio16x9: return L"16:9";
    case BackdropAspectRatio::Ratio4x3:  return L"4:3";
    case BackdropAspectRatio::Ratio1x1:  return L"1:1";
    case BackdropAspectRatio::Auto:
    default:                             return chinese ? L"自动比例" : L"Auto aspect";
    }
}

Rect selection_label_bounds(Rect selection, Rect available, int dpi, bool tentative) {
    if (selection.empty()) return {};
    const int width = dip(tentative ? 148 : 105, dpi);
    const int x = std::clamp(selection.left, available.left, std::max(available.left, available.right - width));
    const int height = dip(label_height, dpi);
    int top = selection.top - height - dip(6, dpi);
    if (top < available.top) top = selection.top + dip(6, dpi);
    return {x, top, x + width, top + height};
}

void paint_selection(Painter& pen, Rect selection, Rect available, int dpi, const Palette& palette,
                     bool tentative, bool chinese, Point native_size, const wchar_t* snap_layer, int radius,
                     Appearance appearance, SurfaceStyle surface, BackdropStyle backdrop) {
    if (selection.empty()) return;
    const auto scale = dpi / 96.0f;
    const auto theme = UiTheme::load(appearance, surface);
    const auto outline = palette.contrast ? palette.panel : color(0xaa14274e);
    const auto accent = palette.contrast ? palette.ink : theme.accent;
    if (!tentative && !palette.contrast && backdrop != BackdropStyle::None) {
        const auto stops = backdrop_gradient_stops(backdrop);
        const auto halo = selection.inflated(dip(5, dpi));
        const float halo_r = static_cast<float>(radius > 0 ? radius + dip(5, dpi) : dip(10, dpi));
        pen.round_border(halo, halo_r, color(0xd8000000u | stops.rgb[0]), 4.5f * scale);
        pen.round_border(halo.inflated(dip(1, dpi)), halo_r + 1.0f * scale, color(0x88000000u | stops.rgb[2]), 1.8f * scale);
    }
    const float outline_width = (palette.contrast ? 4.0f : 3.0f) * scale;
    if (radius > 0) {
        pen.round_border(selection, static_cast<float>(radius), outline, outline_width);
        pen.round_border(selection, static_cast<float>(radius), accent, 1.6f * scale);
    } else {
        pen.border(selection, outline, outline_width);
        pen.border(selection, accent, 1.6f * scale);
    }
    if (!tentative) {
        for (const auto handle : handles) {
            const auto center = handle_point(selection, handle, radius);
            pen.circle(center, 4.3f * scale, palette.contrast ? palette.panel : color(0xffffffff));
            pen.circle(center, 2.7f * scale, accent);
        }
    }
    if (native_size == Point{}) native_size = {selection.width(), selection.height()};
    auto dimensions = std::to_wstring(native_size.x) + L" × " + std::to_wstring(native_size.y);
    if (tentative && (!snap_layer || *snap_layer)) {
        dimensions += L" · ";
        dimensions += snap_layer ? snap_layer : (chinese ? L"吸附" : L"Snap");
    }
    const auto label = selection_label_bounds(selection, available, dpi, tentative);
    if (palette.contrast) {
        pen.round(label, 5 * scale, palette.panel);
        pen.round_border(label, 5 * scale, palette.edge);
    } else {
        paint_porcelain_panel(pen, label, 6.0f * scale, theme, scale, true);
    }
    pen.centered(label, dimensions, 11.5f * scale, palette.contrast ? palette.ink : theme.ink_primary, true);
}

} // namespace wsnip::win
