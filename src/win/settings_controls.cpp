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

D2D1_COLOR_F field_background(const UiTheme& theme) {
    return theme.input_bg;
}

bool is_footer_control(int id) {
    return id == QuickTipsId || id == UpdateSettings || id == ImportSettings ||
           id == ExportSettings || id == DiagnosticSettings || id == CloseId;
}

bool show_focus(HWND control) {
    return GetFocus() == control && !(SendMessageW(control, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
}

} // namespace

LRESULT Settings::control_colors(HWND control, HDC dc, bool input) const {
    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    // Read-only edits ask for the static brush too.
    const bool is_edit = input || class_is(control, WC_EDITW);
    const auto background = is_edit ? field_background(theme) : theme.card_bg;
    SetTextColor(dc, rgb(IsWindowEnabled(control) ? theme.ink_primary : theme.ink_muted));
    SetBkColor(dc, rgb(background));
    SetDCBrushColor(dc, rgb(background));
    return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
}

bool Settings::draw_button(HWND control, HDC dc, UINT state) const {
    if (!class_is(control, WC_BUTTONW)) return false;
    const auto type = GetWindowLongPtrW(control, GWL_STYLE) & BS_TYPEMASK;
    if (type != BS_AUTOCHECKBOX && type != BS_PUSHBUTTON && type != BS_DEFPUSHBUTTON) return false;

    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    const bool disabled = (state & CDIS_DISABLED) || !IsWindowEnabled(control);
    const bool hot = !disabled && (state & CDIS_HOT);
    const bool pressed = !disabled && (state & CDIS_SELECTED);
    const bool focus = show_focus(control);
    const auto id = GetDlgCtrlID(control);
    const auto surface_bg = is_footer_control(id) ? theme.canvas_bg : theme.card_bg;
    const auto ink = disabled ? theme.ink_muted : theme.ink_primary;
    wchar_t label[256]{};
    GetWindowTextW(control, label, static_cast<int>(std::size(label)));
    RECT r{};
    GetClientRect(control, &r);
    ControlDC view(dc, font_);
    view.fill(r, surface_bg);
    if (type == BS_AUTOCHECKBOX) {
        const bool on = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
        const int size = units(16);
        const LONG top = (r.bottom - size) / 2;
        const RECT box{0, top, size, top + size};
        view.box(box, units(5), on ? (disabled ? theme.ink_muted : theme.accent) :
                 (pressed || hot ? theme.control_hover : theme.input_bg),
                 on || hot || focus ? theme.accent : theme.border_strong);
        if (on) view.stroke({units(3), top + units(8)}, {units(7), top + units(12)}, {units(13), top + units(5)},
                            units(2), theme.on_accent);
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
        const bool primary = !disabled && (id == CloseId || id == SaveTranslation);
        const auto fill = primary ? (pressed ? theme.accent_bottom : theme.accent_top) :
                          disabled ? surface_bg : pressed ? theme.active_soft_fill : hot ? theme.control_hover : theme.control_bg;
        const auto text = primary ? theme.on_accent : ink;
        const auto border = focus || hot ? theme.accent : primary ? fill : theme.border_strong;
        view.box(r, units(6), fill, border);
        view.text(r, label, text, DT_CENTER);
        if (focus) {
            InflateRect(&r, -units(3), -units(3));
            DrawFocusRect(dc, &r);
        }
    }
    return true;
}

void Settings::draw_navigation(HWND control, HDC dc) const {
    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    RECT area{};
    GetClientRect(control, &area);
    ControlDC view(dc, font_);
    view.fill(area, theme.canvas_bg);
    // MSnip-inspired segmented pill track hosting the four native tabs.
    RECT track{0, units(2), area.right, area.bottom - units(2)};
    view.box(track, units(8), theme.seg_track_bg, theme.border_hairline);
    const int selected = TabCtrl_GetCurSel(control);
    for (int i = 0; i < TabCtrl_GetItemCount(control); ++i) {
        RECT r{};
        wchar_t label[64]{};
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = label;
        item.cchTextMax = static_cast<int>(std::size(label));
        if (!TabCtrl_GetItemRect(control, i, &r) || !TabCtrl_GetItem(control, i, &item)) continue;
        r.top = track.top + units(3);
        r.bottom = track.bottom - units(3);
        if (i == selected) {
            RECT pill{r.left + units(3), r.top, r.right - units(3), r.bottom};
            view.box(pill, units(6), theme.seg_active_bg, theme.border_strong);
            view.text(pill, label, theme.accent, DT_CENTER);
            if (show_focus(control)) {
                InflateRect(&pill, -units(4), -units(3));
                DrawFocusRect(dc, &pill);
            }
        } else {
            view.text(r, label, theme.ink_secondary, DT_CENTER);
        }
    }
}

void Settings::draw_option(HWND control, HDC dc) const {
    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    RECT r{};
    GetClientRect(control, &r);
    ControlDC view(dc, font_);
    view.fill(r, theme.card_bg);
    const bool enabled = IsWindowEnabled(control) != FALSE;
    const bool open = SendMessageW(control, CB_GETDROPPEDSTATE, 0, 0) != 0;
    const bool editable = (GetWindowLongPtrW(control, GWL_STYLE) & CBS_DROPDOWNLIST) == CBS_DROPDOWN;
    const bool focus = GetFocus() == control || (editable && IsChild(control, GetFocus()));
    view.box(r, units(6), open ? theme.active_soft_fill : enabled ? theme.input_bg : theme.card_bg,
             focus ? theme.accent : theme.border_strong);
    if (focus) view.fill({units(6), r.bottom - units(2), r.right - units(6), r.bottom}, theme.accent);
    const LONG x = r.right - units(12), y = r.bottom / 2;
    view.stroke({x - units(4), y - units(2)}, {x, y + units(2)}, {x + units(4), y - units(2)}, units(1), theme.ink_muted);
    if (editable) return; // The combo's edit child paints its selection and caret.
    wchar_t label[512]{};
    GetWindowTextW(control, label, static_cast<int>(std::size(label)));
    r.left += units(8);
    r.right -= units(23);
    view.text(r, label, enabled ? theme.ink_primary : theme.ink_muted);
}

void Settings::draw_field_frame(HWND control) const {
    const auto dc = GetWindowDC(control);
    if (!dc) return;
    {
        const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
        RECT frame{}, client{};
        GetWindowRect(control, &frame);
        GetClientRect(control, &client);
        MapWindowPoints(control, nullptr, reinterpret_cast<POINT*>(&client), 2);
        OffsetRect(&client, -frame.left, -frame.top);
        OffsetRect(&frame, -frame.left, -frame.top);
        ControlDC view(dc, font_);
        ExcludeClipRect(dc, client.left, client.top, client.right, client.bottom);
        view.fill(frame, theme.card_bg);
        view.box(frame, units(6), theme.input_bg, GetFocus() == control ? theme.accent : theme.border_strong);
        if (GetFocus() == control)
            view.fill({units(6), frame.bottom - units(2), frame.right - units(6), frame.bottom}, theme.accent);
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
            const auto theme = UiTheme::load(owner.prefs_.appearance, owner.prefs_.surface_style);
            ControlDC view(dc, owner.font_);
            RECT r{};
            GetClientRect(window, &r);
            view.fill(r, field_background(theme));
            r.left += owner.units(5);
            view.text(r, hint, theme.ink_muted);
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
