#include "win/settings.hpp"
#include "win/settings_control_ids.hpp"

#include <commctrl.h>

namespace wsnip::win {
namespace {

COLORREF rgb(D2D1_COLOR_F value) {
    return RGB(value.r * 255 + 0.5f, value.g * 255 + 0.5f, value.b * 255 + 0.5f);
}

bool class_is(HWND control, const wchar_t* type) {
    wchar_t name[32]{};
    GetClassNameW(control, name, static_cast<int>(std::size(name)));
    return _wcsicmp(name, type) == 0;
}

struct ControlDC {
    HDC dc;
    int saved;
    ControlDC(HDC target, HFONT font) : dc(target), saved(SaveDC(dc)) {
        SelectObject(dc, font);
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SelectObject(dc, GetStockObject(DC_PEN));
        SetBkMode(dc, TRANSPARENT);
    }
    ~ControlDC() { RestoreDC(dc, saved); }

    void fill(RECT r, D2D1_COLOR_F color) const {
        SetDCBrushColor(dc, rgb(color));
        FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }
    void box(RECT r, int radius, D2D1_COLOR_F color, D2D1_COLOR_F border) const {
        SetDCPenColor(dc, rgb(border));
        SetDCBrushColor(dc, rgb(color));
        RoundRect(dc, r.left, r.top, r.right, r.bottom, radius * 2, radius * 2);
    }
    void text(RECT r, const wchar_t* value, D2D1_COLOR_F color, UINT align = DT_LEFT) const {
        SetTextColor(dc, rgb(color));
        DrawTextW(dc, value, -1, &r, DT_SINGLELINE | DT_NOPREFIX | DT_VCENTER | DT_END_ELLIPSIS | align);
    }
    void stroke(POINT a, POINT b, POINT c, int thickness, D2D1_COLOR_F color) const {
        const POINT points[]{a, b, c};
        const auto pen = CreatePen(PS_SOLID, thickness, rgb(color));
        if (!pen) return;
        const auto old = SelectObject(dc, pen);
        Polyline(dc, points, 3);
        SelectObject(dc, old);
        DeleteObject(pen);
    }
};

D2D1_COLOR_F field_background(const Palette& palette) {
    return palette.panel.r < 0.5f ? color(0xff323946) : color(0xffffffff);
}

bool show_focus(HWND control) {
    return GetFocus() == control && !(SendMessageW(control, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
}

} // namespace

LRESULT Settings::control_colors(HWND control, HDC dc, bool input) const {
    // Read-only edits ask for the static brush too.
    const auto background = (input || class_is(control, WC_EDITW)) ? field_background(colors_) : colors_.panel;
    SetTextColor(dc, rgb(IsWindowEnabled(control) ? colors_.ink : colors_.muted));
    SetBkColor(dc, rgb(background));
    SetDCBrushColor(dc, rgb(background));
    return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
}

bool Settings::draw_button(HWND control, HDC dc, UINT state) const {
    if (!class_is(control, WC_BUTTONW)) return false;
    const auto type = GetWindowLongPtrW(control, GWL_STYLE) & BS_TYPEMASK;
    if (type != BS_AUTOCHECKBOX && type != BS_PUSHBUTTON && type != BS_DEFPUSHBUTTON) return false;

    const bool disabled = (state & CDIS_DISABLED) || !IsWindowEnabled(control);
    const bool hot = !disabled && (state & CDIS_HOT);
    const bool pressed = !disabled && (state & CDIS_SELECTED);
    const bool focus = show_focus(control);
    const auto& p = colors_;
    const auto ink = disabled ? p.muted : p.ink;
    wchar_t label[256]{};
    GetWindowTextW(control, label, static_cast<int>(std::size(label)));
    RECT r{};
    GetClientRect(control, &r);
    ControlDC view(dc, font_);
    view.fill(r, p.panel);
    if (type == BS_AUTOCHECKBOX) {
        const bool on = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
        const int size = units(16);
        const LONG top = (r.bottom - size) / 2;
        const RECT box{0, top, size, top + size};
        view.box(box, units(4), on ? (disabled ? p.muted : p.blue_fill) :
                 (pressed || hot ? p.selected : field_background(p)),
                 on || hot || focus ? p.blue : p.muted);
        if (on) view.stroke({units(3), top + units(8)}, {units(7), top + units(12)}, {units(13), top + units(5)},
                            units(2), p.on_blue);
        r.left = units(22);
        view.text(r, label, ink);
        if (focus) {
            SIZE size_text{};
            GetTextExtentPoint32W(dc, label, lstrlenW(label), &size_text);
            r.left -= units(2);
            r.right = std::min(r.right, r.left + size_text.cx + units(4));
            InflateRect(&r, 0, -units(2));
            DrawFocusRect(dc, &r);
        }
    } else {
        const auto id = GetDlgCtrlID(control);
        const bool primary = !disabled && (id == CloseId || id == SaveTranslation);
        const auto fill = primary ? (pressed ? p.blue : p.blue_fill) :
                          disabled ? p.panel : pressed ? p.selected : hot ? p.hover : field_background(p);
        const auto text = primary ? (pressed ? p.panel : p.on_blue) : ink;
        view.box(r, units(5), fill, focus || hot ? p.blue : primary ? fill : p.edge);
        view.text(r, label, text, DT_CENTER);
        if (focus) {
            InflateRect(&r, -units(3), -units(3));
            DrawFocusRect(dc, &r);
        }
    }
    return true;
}

void Settings::draw_navigation(HWND control, HDC dc) const {
    const auto& p = colors_;
    RECT area{};
    GetClientRect(control, &area);
    ControlDC view(dc, font_);
    view.fill(area, p.panel);
    view.fill({0, area.bottom - 1, area.right, area.bottom}, p.edge);
    const int selected = TabCtrl_GetCurSel(control);
    for (int i = 0; i < TabCtrl_GetItemCount(control); ++i) {
        RECT r{};
        wchar_t label[64]{};
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = label;
        item.cchTextMax = static_cast<int>(std::size(label));
        if (!TabCtrl_GetItemRect(control, i, &r) || !TabCtrl_GetItem(control, i, &item)) continue;
        r.top = 0;
        r.bottom = area.bottom - units(4);
        view.text(r, label, i == selected ? p.blue : p.ink, DT_CENTER);
        if (i != selected) continue;
        view.fill({r.left + units(10), area.bottom - units(3), r.right - units(10), area.bottom}, p.blue);
        if (show_focus(control)) {
            InflateRect(&r, -units(10), -units(3));
            DrawFocusRect(dc, &r);
        }
    }
}

void Settings::draw_option(HWND control, HDC dc) const {
    const auto& p = colors_;
    RECT r{};
    GetClientRect(control, &r);
    ControlDC view(dc, font_);
    view.fill(r, p.panel);
    const bool enabled = IsWindowEnabled(control) != FALSE;
    const bool open = SendMessageW(control, CB_GETDROPPEDSTATE, 0, 0) != 0;
    const bool editable = (GetWindowLongPtrW(control, GWL_STYLE) & CBS_DROPDOWNLIST) == CBS_DROPDOWN;
    const bool focus = GetFocus() == control || (editable && IsChild(control, GetFocus()));
    view.box(r, units(4), open ? p.selected : enabled ? field_background(p) : p.panel, focus ? p.blue : p.edge);
    if (focus) view.fill({units(4), r.bottom - units(2), r.right - units(4), r.bottom}, p.blue);
    const LONG x = r.right - units(12), y = r.bottom / 2;
    view.stroke({x - units(4), y - units(2)}, {x, y + units(2)}, {x + units(4), y - units(2)}, units(1), p.muted);
    if (editable) return; // The combo's edit child paints its selection and caret.
    wchar_t label[512]{};
    GetWindowTextW(control, label, static_cast<int>(std::size(label)));
    r.left += units(8);
    r.right -= units(23);
    view.text(r, label, enabled ? p.ink : p.muted);
}

void Settings::draw_field_frame(HWND control) const {
    const auto dc = GetWindowDC(control);
    if (!dc) return;
    {
        RECT frame{}, client{};
        GetWindowRect(control, &frame);
        GetClientRect(control, &client);
        MapWindowPoints(control, nullptr, reinterpret_cast<POINT*>(&client), 2);
        OffsetRect(&client, -frame.left, -frame.top);
        OffsetRect(&frame, -frame.left, -frame.top);
        ControlDC view(dc, font_);
        ExcludeClipRect(dc, client.left, client.top, client.right, client.bottom);
        view.fill(frame, colors_.panel);
        view.box(frame, units(4), field_background(colors_), GetFocus() == control ? colors_.blue : colors_.edge);
        if (GetFocus() == control)
            view.fill({units(4), frame.bottom - units(2), frame.right - units(4), frame.bottom}, colors_.blue);
    }
    ReleaseDC(control, dc);
}

// Keep native editing, MSAA, selection and popup lists. The OS still paints all controls in high contrast.
LRESULT CALLBACK Settings::paint_control(HWND window, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    const auto& owner = *reinterpret_cast<Settings*>(data);
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(window, paint_control, id);
    if (owner.colors_.contrast) return DefSubclassProc(window, msg, wp, lp);
    if (msg == WM_NCPAINT && (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_CLIENTEDGE)) {
        owner.draw_field_frame(window);
        return 0;
    }
    if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) {
        const auto result = DefSubclassProc(window, msg, wp, lp);
        if (IsWindow(window)) RedrawWindow(window, nullptr, nullptr, RDW_FRAME | RDW_INVALIDATE);
        return result;
    }
    if (msg != WM_PAINT && msg != WM_PRINTCLIENT) return DefSubclassProc(window, msg, wp, lp);
    wchar_t hint[256]{};
    const bool edit = class_is(window, WC_EDITW);
    // Fetch the cue only. Never retrieve the contents of a credential field for painting.
    if (edit && (GetFocus() == window || GetWindowTextLengthW(window) != 0 ||
                 !SendMessageW(window, EM_GETCUEBANNER, reinterpret_cast<WPARAM>(hint), std::size(hint)) || !*hint))
        return DefSubclassProc(window, msg, wp, lp);

    PAINTSTRUCT state{};
    const auto dc = msg == WM_PAINT ? BeginPaint(window, &state) : reinterpret_cast<HDC>(wp);
    if (dc) {
        if (edit) {
            ControlDC view(dc, owner.font_);
            RECT r{};
            GetClientRect(window, &r);
            view.fill(r, field_background(owner.colors_));
            r.left += owner.units(5);
            view.text(r, hint, owner.colors_.muted);
        } else if (GetDlgCtrlID(window) == Tabs) {
            owner.draw_navigation(window, dc);
        } else if (class_is(window, HOTKEY_CLASSW)) {
            const auto saved = SaveDC(dc);
            try { owner.draw_shortcut(window, dc); }
            catch (...) { DefSubclassProc(window, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT); }
            RestoreDC(dc, saved);
        } else {
            owner.draw_option(window, dc);
        }
    }
    if (msg == WM_PAINT) EndPaint(window, &state);
    return 0;
}

} // namespace wsnip::win
