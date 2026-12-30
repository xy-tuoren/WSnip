#include "win/settings.hpp"
#include "win/settings_control_ids.hpp"

#include <commctrl.h>

namespace wsnip::win {

bool Settings::draw_switch(const NMCUSTOMDRAW& draw) const {
    const auto control = draw.hdr.hwndFrom;
    const auto& theme = colors_;
    RECT r{};
    GetClientRect(control, &r);
    const auto width = static_cast<int>(r.right), height = static_cast<int>(r.bottom);
    const auto top = (height - units(22)) / 2;
    const bool on = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
    const bool focused = GetFocus() == control && !(SendMessageW(control, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
    const auto scale = dpi_ / 96.0f;
    const auto dc = draw.hdc;
    auto* target = ui_painter_.begin(dc, r);
    if (!target) return false;
    target->Clear(theme.card_bg);
    Painter pen(*target, graphics_);
    paint_toggle_switch(pen, {width - units(40), top, width - units(2), top + units(22)}, on,
                        (draw.uItemState & (CDIS_HOT | CDIS_SELECTED)) != 0, focused, theme, scale);
    ui_painter_.end();
    const int saved = SaveDC(dc);
    SelectObject(dc, label_font_);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, to_colorref(IsWindowEnabled(control) ? theme.ink_primary : theme.ink_muted));
    wchar_t caption[160]{};
    GetWindowTextW(control, caption, static_cast<int>(std::size(caption)));
    r.right -= units(52);
    DrawTextW(dc, caption, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    RestoreDC(dc, saved);
    return true;
}

// Painting and hit testing must agree, even when a short label gives up
// some of its width. Measure using one weight for every selection state.
std::array<Settings::Segment, 3> Settings::measure_segments(HWND control, HDC dc, int count) const {
    std::array<Segment, 3> items{};
    const int pad = units(3);
    RECT client{};
    GetClientRect(control, &client);
    const auto width = static_cast<int>(client.right) - 2 * pad;
    const auto saved = SaveDC(dc);
    const auto selected = header_.navigation.selected;
    std::array<int, 3> minimum{};
    for (int i = 0; i < count; ++i) {
        const auto length = SendMessageW(control, CB_GETLBTEXTLEN, i, 0);
        if (length < 0 || length > 256) continue;
        auto& name = items[i].name;
        name.resize(static_cast<size_t>(length) + 1);
        SendMessageW(control, CB_GETLBTEXT, i, reinterpret_cast<LPARAM>(name.data()));
        name.resize(static_cast<size_t>(length));
    }
    const auto measure = [&](HFONT font) {
        SelectObject(dc, font);
        int total = 0;
        for (int i = 0; i < count; ++i) {
            const auto& name = items[i].name;
            SIZE size{};
            GetTextExtentPoint32W(dc, name.c_str(), static_cast<int>(name.size()), &size);
            minimum[i] = std::max(units(36), static_cast<int>(size.cx) + units(12));
            total += minimum[i];
        }
        return total;
    };
    int total = measure(selected);
    if (total > width && GetDlgCtrlID(control) == GifRecordingPresetId) {
        // Keep the full unit in the native list and its accessibility value.
        // On the compact strip the row title already identifies size and FPS.
        for (auto& item : items) {
            const auto unit = item.name.find(L" px");
            if (unit != std::wstring::npos) item.name.erase(unit, 3);
        }
        total = measure(selected);
    }
    const bool detail = total > width;
    if (detail) total = measure(detail_font_);
    RestoreDC(dc, saved);
    const bool even = *std::max_element(minimum.begin(), minimum.end()) <= width / count;
    const int current = static_cast<int>(SendMessageW(control, CB_GETCURSEL, 0, 0));
    const auto cursor = client_cursor(control);
    int used = 0, left = pad;
    for (int i = 0; i < count; ++i) {
        used += minimum[i];
        const int end = even ? width * (i + 1) / count :
                        total <= width ? used + (width - total) * (i + 1) / count : MulDiv(used, width, total);
        auto& item = items[i];
        item.area = {left, 0, pad + end, client.bottom};
        item.hot = cursor.x >= left && cursor.x < item.area.right && cursor.y >= 0 && cursor.y < client.bottom;
        item.font = detail ? detail_font_ : i == current ? selected : font_;
        item.icon = GetDlgCtrlID(control) == AppearanceId && item.area.right - left >= minimum[i] + units(12);
        left = static_cast<int>(item.area.right);
    }
    return items;
}

// A segmented setting keeps the Win32 combo as its only focus stop, value and
// accessibility object. Alt+Down and F4 can still open its native list.
void Settings::draw_segments(HWND control, HDC dc) const {
    const int count = static_cast<int>(SendMessageW(control, CB_GETCOUNT, 0, 0));
    const int selected = static_cast<int>(SendMessageW(control, CB_GETCURSEL, 0, 0));
    RECT client{};
    GetClientRect(control, &client);
    const int width = static_cast<int>(client.right), height = static_cast<int>(client.bottom);
    if (count < 2 || count > 3 || width <= 0 || height <= 0) {
        draw_themed_combo(control, dc, font_, colors_, dpi_, colors_.card_bg, &ui_painter_);
        return;
    }
    const auto scale = dpi_ / 96.0f;
    constexpr UiGlyph symbols[]{UiGlyph::SystemTheme, UiGlyph::Sun, UiGlyph::Moon};
    const bool focus = GetFocus() == control && !(SendMessageW(control, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
    const auto& t = colors_;
    auto items = measure_segments(control, dc, count);
    const auto saved = SaveDC(dc);
    const int pad = units(3);
    if (auto* target = ui_painter_.begin(dc, client)) {
        target->Clear(t.card_bg);
        const auto strip = D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, width - 0.5f, height - 0.5f), 8 * scale, 8 * scale);
        target->FillRoundedRectangle(strip, ui_painter_.brush(t.seg_track_bg));
        target->DrawRoundedRectangle(strip, ui_painter_.brush(focus ? t.accent : t.border_hairline), std::max(1.0f, scale));
        for (int i = 0; i < count; ++i) {
            const auto& item = items[i];
            const float left = static_cast<float>(item.area.left);
            const float right = static_cast<float>(item.area.right);
            if (selected == i || item.hot) {
                const auto area = D2D1::RectF(left, static_cast<float>(pad), right, static_cast<float>(height - pad));
                const auto fill = D2D1::RoundedRect(area, 5 * scale, 5 * scale);
                target->FillRoundedRectangle(fill, ui_painter_.brush(i == selected ? t.seg_active_bg : t.hover_fill));
                if (selected == i) {
                    const auto line = D2D1::Point2F(left + 5 * scale, pad + .5f);
                    target->DrawLine(line, {right - 5 * scale, line.y}, ui_painter_.brush(t.porcelain_specular), 1);
                }
            }
            if (item.icon) {
                SelectObject(dc, item.font);
                SIZE sz{};
                GetTextExtentPoint32W(dc, item.name.c_str(), static_cast<int>(item.name.size()), &sz);
                const float x = (left + right - sz.cx - units(16)) * 0.5f;
                const float y = (height - units(12)) * 0.5f;
                draw_ui_glyph(*target, ui_painter_.brush(t.ink_secondary), ui_painter_.round_stroke(), symbols[i],
                              D2D1::RectF(x, y, x + units(12), y + units(12)),
                              i == selected ? t.accent : t.ink_secondary, std::max(1.1f, scale * 1.25f));
            }
        }
        ui_painter_.end();
    } else {
        RestoreDC(dc, saved);
        draw_themed_combo(control, dc, font_, t, dpi_, t.card_bg, &ui_painter_);
        return;
    }
    SetBkMode(dc, TRANSPARENT);
    for (int i = 0; i < count; ++i) {
        auto& item = items[i];
        SelectObject(dc, item.font);
        SetTextColor(dc, to_colorref(i == selected || item.hot ? t.ink_primary : t.ink_secondary));
        if (item.icon) item.area.left += units(16);
        DrawTextW(dc, item.name.c_str(), -1, &item.area, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    RestoreDC(dc, saved);
}

} // namespace wsnip::win
