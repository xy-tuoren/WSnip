#include "win/overlay.hpp"
#include "win/shelf_items.hpp"

#include <cmath>
#include <cwchar>

namespace wsnip::win {
namespace {
constexpr uint32_t ruler_color = 0xffed4768;
constexpr int loupe_columns = 15, loupe_rows = 9;

bool alt_down() { return GetKeyState(VK_MENU) < 0; }

Rect placed_card(Rect limit, Point origin, Point size) {
    if (limit.width() < size.x || limit.height() < size.y) return {};
    const auto x = std::clamp(origin.x, limit.left, limit.right - size.x);
    const auto y = std::clamp(origin.y, limit.top, limit.bottom - size.y);
    return {x, y, x + size.x, y + size.y};
}

Rect near_cursor(Rect available, Point cursor, Point size, int gap, const ToolbarLayout& toolbar) {
    for (const int y : {cursor.y + gap, cursor.y - gap - size.y}) {
        for (const int x : {cursor.x + gap, cursor.x - gap - size.x}) {
            const auto card = placed_card(available, {x, y}, size);
            if (card.empty() || card.inflated(gap / 2).contains(cursor)) continue;
            if (!intersect(card, toolbar.main).empty() || !intersect(card, toolbar.style).empty() ||
                !intersect(card, toolbar.side).empty()) continue;
            return card;
        }
    }
    return {};
}

std::wstring format_color(uint32_t pixel, unsigned format) {
    const auto red = (pixel >> 16) & 255, green = (pixel >> 8) & 255, blue = pixel & 255;
    wchar_t text[48]{};
    if (format == 0) swprintf_s(text, L"#%06X", pixel & 0xffffff);
    else if (format == 1) swprintf_s(text, L"rgb(%u, %u, %u)", red, green, blue);
    else {
        const double r = red / 255.0, g = green / 255.0, b = blue / 255.0;
        const double high = std::max({r, g, b}), low = std::min({r, g, b});
        const double chroma = high - low;
        double hue = 0;
        if (chroma > 0) {
            if (high == r) hue = (g - b) / chroma;
            else if (high == g) hue = (b - r) / chroma + 2;
            else hue = (r - g) / chroma + 4;
            if (hue < 0) hue += 6;
        }
        const auto angle = static_cast<int>(std::lround(hue * 60)) % 360;
        if (format == 2) {
            const auto lightness = (high + low) / 2;
            const auto saturation = chroma == 0 ? 0.0 : chroma / (1 - std::abs(2 * lightness - 1));
            swprintf_s(text, L"hsl(%d, %ld%%, %ld%%)", angle, std::lround(saturation * 100), std::lround(lightness * 100));
        } else {
            const auto saturation = high == 0 ? 0.0 : chroma / high;
            swprintf_s(text, L"hsv(%d, %ld%%, %ld%%)", angle, std::lround(saturation * 100), std::lround(high * 100));
        }
    }
    return text;
}

std::array<Rect, 2> ruler_badges(const PixelMeasure& measure, Rect display, Rect loupe, int dpi) {
    const auto c = measure.origin;
    const auto r = measure.bounds;
    const int wide = c.x - r.left >= r.right - c.x ? r.left : r.right;
    const int tall = c.y - r.top >= r.bottom - c.y ? r.top : r.bottom;
    const Point size{dip(66, dpi), dip(20, dpi)};
    const int gap = dip(7, dpi);
    const auto place = [&](Point anchor, Rect prior = {}) {
        for (const int y : {anchor.y, c.y + gap, c.y - size.y - gap}) {
            for (const int x : {anchor.x, c.x - size.x - gap, c.x + gap}) {
                const auto tag = placed_card(display, {x, y}, size);
                if (!tag.empty() && !tag.contains(c) && intersect(tag, loupe).empty() && intersect(tag, prior).empty()) return tag;
            }
        }
        return Rect{};
    };
    const auto width = place({(c.x + wide - size.x) / 2, c.y - size.y - gap});
    const auto height = place({c.x + gap, (c.y + tall - size.y) / 2}, width);
    return {width, height};
}

void ruler_badge(Painter& pen, Rect tag, int dpi, int pixels) {
    if (tag.empty()) return;
    const auto text = std::to_wstring(pixels) + L" px";
    pen.round(tag, static_cast<float>(dip(5, dpi)), color(0xe6221922));
    pen.centered(tag, text, static_cast<float>(dip(12, dpi)), color(0xffffdce6), true);
}

void paint_ruler(Painter& pen, const PixelMeasure& measure, Rect display, const std::array<Rect, 2>& badges, int dpi) {
    const auto c = measure.origin;
    const auto r = measure.bounds;
    const int cap = dip(4, dpi);
    // Integer-filled strips keep the ruler aligned to one physical pixel.
    const auto rays = [&](D2D1_COLOR_F ink, int margin) {
        const auto horizontal = [&](int left, int right, int y) { pen.fill({left, y - margin, right, y + margin + 1}, ink); };
        const auto vertical = [&](int top, int bottom, int x) { pen.fill({x - margin, top, x + margin + 1, bottom}, ink); };
        horizontal(r.left, r.right, c.y);
        vertical(r.top, r.bottom, c.x);
        if (measure.hit_left) vertical(c.y - cap, c.y + cap + 1, r.left);
        if (measure.hit_right) vertical(c.y - cap, c.y + cap + 1, r.right - 1);
        if (measure.hit_top) horizontal(c.x - cap, c.x + cap + 1, r.top);
        if (measure.hit_bottom) horizontal(c.x - cap, c.x + cap + 1, r.bottom - 1);
    };
    pen.target().PushAxisAlignedClip(box(display), D2D1_ANTIALIAS_MODE_ALIASED);
    rays(color(0xb0000000), 1);
    rays(color(ruler_color), 0);
    pen.circle(c, static_cast<float>(dip(2, dpi)), color(ruler_color));
    ruler_badge(pen, badges[0], dpi, r.width());
    ruler_badge(pen, badges[1], dpi, r.height());
    pen.target().PopAxisAlignedClip();
}

} // namespace

void Overlay::refresh_inspection(bool content_changed) {
    if (!inspection_enabled() || ended_) return;
    const auto old_loupe = magnifier_;
    const auto old_ruler = ruler_;
    const auto old_ruler_dirty = ruler_dirty_;
    const bool cursor_changed = inspected_cursor_ != cursor_;
    inspected_cursor_ = cursor_;
    const bool available = pointer_on_canvas_ && frozen_->bounds().contains(cursor_) && !editor_ && !tools_.in_place;
    if (available && !inspection_screen_.contains(cursor_)) {
        inspection_screen_ = intersect(frozen_->bounds(), local(monitor_bounds(global(cursor_))));
        inspection_dpi_ = monitor_dpi(global(cursor_));
        ruler_.reset();
    }
    magnifier_ = {};
    const bool inspect = available && inspection_screen_.contains(cursor_) && !layout_.hit(cursor_);
    if (inspect) {
        const bool selecting = drag_ == Drag::MakeSelection || drag_ == Drag::ResizeSelection;
        const bool show = eyedropper_ || alt_down() || magnifier_override_.value_or(selection_.empty() || selecting || measuring_);
        if (show && (drag_ == Drag::None || selecting || alt_down())) {
            const auto limit = inspection_screen_.inflated(-dip(8, inspection_dpi_));
            magnifier_ = near_cursor(limit, cursor_, {dip(206, inspection_dpi_), dip(168, inspection_dpi_)},
                dip(17, inspection_dpi_), layout_);
        }
    }
    if (!measuring_ || !inspect || drag_ != Drag::None) ruler_.reset();
    else if (!ruler_ || cursor_changed) ruler_ = measure_pixels(*frozen_, inspection_screen_, cursor_);
    if (old_loupe != magnifier_ || cursor_changed || content_changed) invalidate(unite(old_loupe, magnifier_));
    if (old_ruler != ruler_ || (old_loupe != magnifier_ && ruler_)) {
        ruler_dirty_ = {};
        if (ruler_) {
            ruler_badges_ = ruler_badges(*ruler_, inspection_screen_, magnifier_, inspection_dpi_);
            ruler_dirty_ = unite(ruler_->bounds.inflated(dip(8, inspection_dpi_)), unite(ruler_badges_[0], ruler_badges_[1]));
        }
        invalidate(unite(old_ruler_dirty, ruler_dirty_));
    }
}

void Overlay::paint_inspection(Painter& pen, Rect clip) {
    if (ruler_ && !intersect(ruler_dirty_, clip).empty()) paint_ruler(pen, *ruler_, inspection_screen_, ruler_badges_, inspection_dpi_);
    if (magnifier_.empty() || intersect(magnifier_, clip).empty()) return;
    const auto units = [this](int value) { return dip(value, inspection_dpi_); };
    const auto l = magnifier_;
    const int cell = units(11);
    const int grid_x = l.left + (l.width() - cell * loupe_columns) / 2;
    const int grid_y = l.top + units(8);
    const Rect grid{grid_x, grid_y, grid_x + cell * loupe_columns, grid_y + cell * loupe_rows};
    pen.round(l, static_cast<float>(units(8)), palette_.panel);
    pen.round_border(l, static_cast<float>(units(8)), palette_.edge);
    pen.fill(grid, palette_.edge);
    const Rect patch{cursor_.x - loupe_columns / 2, cursor_.y - loupe_rows / 2,
        cursor_.x - loupe_columns / 2 + loupe_columns, cursor_.y - loupe_rows / 2 + loupe_rows};
    const auto visible = intersect(patch, inspection_screen_);
    if (!visible.empty()) {
        const auto x = [=](int p) { return grid_x + (p - patch.left) * cell; };
        const auto y = [=](int p) { return grid_y + (p - patch.top) * cell; };
        const auto source = box(visible);
        pen.target().DrawBitmap(surface_.bitmap.Get(), box({x(visible.left), y(visible.top), x(visible.right), y(visible.bottom)}),
            1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR, &source);
    }
    const int cx = grid_x + (loupe_columns / 2) * cell, cy = grid_y + (loupe_rows / 2) * cell;
    const Rect reticle{cx, cy, cx + cell, cy + cell};
    pen.border(reticle, color(0xda000000), 3);
    pen.border(reticle, eyedropper_ ? color(ruler_color) : color(0xfff4f8ff));
    const float size = static_cast<float>(units(12));
    const auto pixel = frozen_->row(cursor_.y)[cursor_.x];
    const int left = l.left + units(12), first_y = grid.bottom + units(5), second_y = first_y + units(18);
    const Rect swatch{left, first_y + units(2), left + units(13), first_y + units(15)};
    pen.fill(swatch, color(pixel | 0xff000000u));
    pen.border(swatch, palette_.edge);
    pen.text({left + units(20), first_y}, format_color(pixel, color_format_), size, palette_.ink, true);
    const auto coordinate = inspected_coordinates();
    const auto prefix = relative_position_ ? prefs_.label(L"相对 ", L"Relative ") : prefs_.label(L"绝对 ", L"Screen ");
    const auto position = std::wstring(prefix) + L"(" + std::to_wstring(coordinate.x) + L", " + std::to_wstring(coordinate.y) + L")";
    pen.text({left, second_y}, position, size, palette_.muted);
    const auto draw_key = [&](CanvasAction action, int top) {
        const Rect frame{l.right - units(28), top, l.right - units(11), top + units(16)};
        pen.round(frame, static_cast<float>(units(3)), palette_.hover);
        pen.centered(frame, canvas_key_name(canvas_keys()[canvas_index(action)]), size, palette_.ink, true);
    };
    draw_key(CanvasAction::CopyColor, first_y);
    draw_key(CanvasAction::CopyPosition, second_y);
    const auto key = [this](CanvasAction action) { return canvas_key_name(canvas_keys()[canvas_index(action)]); };
    const auto legend = eyedropper_ ? std::wstring(prefs_.label(L"点击画面取作标注颜色", L"Click a pixel to set the mark color"))
        : key(CanvasAction::ToggleMagnifier) + prefs_.label(L" 放大镜  ·  ", L" Loupe  ·  ") +
          key(CanvasAction::Caliper) + prefs_.label(L" 卡尺  ·  ", L" Measure  ·  ") +
          key(CanvasAction::RelativePosition) + prefs_.label(L" 相对坐标", L" Relative");
    pen.text({left, second_y + units(19)}, legend, static_cast<float>(units(11)), palette_.muted);
}

bool Overlay::inspection_key(CanvasAction action, bool shift, bool repeated) {
    if (!inspection_enabled()) return false;
    switch (action) {
    case CanvasAction::ToggleMagnifier:
        if (!repeated) magnifier_override_ = magnifier_.empty();
        break;
    case CanvasAction::Caliper:
        if (!repeated) measuring_ = !measuring_;
        break;
    case CanvasAction::RelativePosition:
        if (!repeated) relative_position_ = !relative_position_;
        break;
    case CanvasAction::CopyColor:
        if (!shift) return false;
        if (!repeated) eyedropper_ = !eyedropper_;
        break;
    case CanvasAction::CopyPosition:
        if (!shift) return false;
        if (!repeated) relative_position_ = !relative_position_;
        break;
    default: return false;
    }
    if (!repeated) {
        refresh_inspection(true);
        announce_description();
        SendMessageW(hwnd_, WM_SETCURSOR, reinterpret_cast<WPARAM>(hwnd_), HTCLIENT);
    }
    return true;
}

bool Overlay::escape_inspection() {
    if (measuring_) measuring_ = false;
    else if (eyedropper_) eyedropper_ = false;
    else return false;
    refresh_inspection(true);
    announce_description();
    SendMessageW(hwnd_, WM_SETCURSOR, reinterpret_cast<WPARAM>(hwnd_), HTCLIENT);
    return true;
}

bool Overlay::select_caliper_region() {
    if (!measuring_ || !inspection_enabled()) return false;
    const auto measure = measure_pixels(*frozen_, inspection_screen_, cursor_);
    if (!measure || measure->bounds.width() < dip(8, inspection_dpi_) || measure->bounds.height() < dip(8, inspection_dpi_)) return false;
    update_selection(measure->bounds);
    return true;
}

bool Overlay::pick_annotation_color() {
    if (!inspection_enabled() || (!eyedropper_ && (selection_.empty() || !alt_down())) ||
        !frozen_->bounds().contains(cursor_)) return false;
    const auto pixel = frozen_->row(cursor_.y)[cursor_.x] | 0xff000000u;
    tools_.selected_color = pixel;
    eyedropper_ = false;
    announce_description();
    if (selected_ && *selected_ < document_.marks().size()) {
        auto mark = *document_.marks()[*selected_];
        mark.color = pixel;
        document_.replace(*selected_, std::move(mark));
    }
    invalidate(unite(selection_, ui_bounds()));
    return true;
}

Point Overlay::inspected_coordinates() const {
    if (!relative_position_) return global(cursor_);
    const auto ref = !selection_.empty() ? selection_ : !tentative_.empty() ? tentative_ : inspection_screen_;
    return {cursor_.x - ref.left, cursor_.y - ref.top};
}

void Overlay::copy_inspection(bool coordinate) {
    if (!frozen_->bounds().contains(cursor_)) return;
    if (coordinate) {
        const auto p = inspected_coordinates();
        copy_text(hwnd_, std::to_wstring(p.x) + L", " + std::to_wstring(p.y));
    } else copy_text(hwnd_, format_color(frozen_->row(cursor_.y)[cursor_.x], color_format_));
}

void Overlay::cycle_inspected_color() {
    if (!inspection_enabled()) return;
    color_format_ = (color_format_ + 1) % 4;
    refresh_inspection(true);
}

} // namespace wsnip::win
