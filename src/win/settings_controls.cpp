#include "win/settings.hpp"
#include "win/settings_control_ids.hpp"

#include <array>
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

D2D1_COLOR_F field_background(const UiTheme& theme) {
    return theme.input_bg;
}

bool is_footer_control(int id) {
    return id == QuickTipsId || id == UpdateSettings || id == ImportSettings ||
           id == ExportSettings || id == DiagnosticSettings || id == CloseId ||
           id == RecognitionTestStatus;
}

UiGlyph button_glyph_for_id(int id) {
    switch (id) {
    case QuickTipsId: return UiGlyph::Sparkle;
    case LlmPresetMenu: return UiGlyph::Sparkle;
    case UpdateSettings: return UiGlyph::Refresh;
    case OpenFolderId: return UiGlyph::Folder;
    case ResetId: return UiGlyph::Reset;
    case RemoveTranslationService: return UiGlyph::Trash;
    case AddTranslationService: return UiGlyph::Plus;
    case MoveTranslationServiceUp: return UiGlyph::ArrowUp;
    case MoveTranslationServiceDown: return UiGlyph::ArrowDown;
    default: return UiGlyph::None;
    }
}

} // namespace

LRESULT Settings::control_colors(HWND control, HDC dc, bool input) const {
    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    // Read-only edits ask for the static brush too.
    const bool is_edit = input || class_is(control, WC_EDITW);
    const auto id = GetDlgCtrlID(control);
    const auto background = is_edit ? field_background(theme)
                          : is_footer_control(id) ? theme.canvas_bg
                          : theme.card_bg;
    SetTextColor(dc, rgb(IsWindowEnabled(control) ? theme.ink_primary : theme.ink_muted));
    SetBkColor(dc, rgb(background));
    SetDCBrushColor(dc, rgb(background));
    return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
}

bool Settings::draw_button(const NMCUSTOMDRAW& draw) const {
    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    const auto id = GetDlgCtrlID(draw.hdr.hwndFrom);
    const auto surface_bg = is_footer_control(id) ? theme.canvas_bg : theme.card_bg;
    const bool primary = id == CloseId || id == SaveTranslation;
    return draw_themed_button_cd(draw, font_, theme, dpi_, surface_bg, primary, false,
                                 button_glyph_for_id(id), &ui_painter_);
}

void Settings::draw_navigation(HWND control, HDC dc) const {
    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    constexpr std::array<UiGlyph, 4> glyphs{UiGlyph::Sliders, UiGlyph::Keyboard, UiGlyph::ScanText, UiGlyph::Cloud};
    draw_themed_tab_strip(control, dc, font_, theme, dpi_, theme.canvas_bg, glyphs, &ui_painter_);
}

void Settings::draw_option(HWND control, HDC dc) const {
    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    draw_themed_combo(control, dc, font_, theme, dpi_, theme.card_bg, &ui_painter_);
}

void Settings::draw_field_frame(HWND control) const {
    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    draw_themed_edit_frame(control, theme, dpi_, theme.card_bg, &ui_painter_);
}

// Keep native editing, MSAA, selection and popup lists. The OS still paints all controls in high contrast.
LRESULT CALLBACK Settings::paint_control(HWND window, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    const auto& owner = *reinterpret_cast<Settings*>(data);
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(window, paint_control, id);
    if (owner.colors_.contrast) return DefSubclassProc(window, msg, wp, lp);
    const bool is_combo = class_is(window, WC_COMBOBOXW);
    const bool is_updown = class_is(window, UPDOWN_CLASSW);
    if ((is_combo || is_updown) && msg == WM_ERASEBKGND) return 1;
    if (msg == WM_NCPAINT && (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_CLIENTEDGE)) {
        owner.draw_field_frame(window);
        return 0;
    }
    if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS || msg == WM_ENABLE) {
        const auto result = DefSubclassProc(window, msg, wp, lp);
        if (IsWindow(window)) RedrawWindow(window, nullptr, nullptr, RDW_FRAME | RDW_INVALIDATE);
        return result;
    }
    if (is_combo && (msg == CB_SETCURSEL || msg == CB_RESETCONTENT || msg == WM_LBUTTONUP ||
                     msg == WM_MOUSEMOVE || msg == WM_MOUSELEAVE || msg == WM_CAPTURECHANGED || msg == WM_SETTEXT)) {
        const auto result = DefSubclassProc(window, msg, wp, lp);
        if (IsWindow(window)) InvalidateRect(window, nullptr, FALSE);
        return result;
    }
    if (is_updown && (msg == WM_MOUSEMOVE || msg == WM_MOUSELEAVE || msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP)) {
        if (msg == WM_MOUSEMOVE) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, window, 0};
            TrackMouseEvent(&tme);
        }
        const auto result = DefSubclassProc(window, msg, wp, lp);
        if (IsWindow(window)) InvalidateRect(window, nullptr, FALSE);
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
            const int saved = SaveDC(dc);
            RECT r{};
            GetClientRect(window, &r);
            SetDCBrushColor(dc, to_colorref(field_background(theme)));
            FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            SelectObject(dc, owner.font_);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, to_colorref(theme.ink_muted));
            r.left += owner.units(6);
            DrawTextW(dc, hint, -1, &r, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
            RestoreDC(dc, saved);
        } else if (GetDlgCtrlID(window) == Tabs) {
            owner.draw_navigation(window, dc);
        } else if (class_is(window, HOTKEY_CLASSW)) {
            const auto saved = SaveDC(dc);
            try { owner.draw_shortcut(window, dc); }
            catch (...) { DefSubclassProc(window, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT); }
            RestoreDC(dc, saved);
        } else if (is_updown) {
            const auto theme = UiTheme::load(owner.prefs_.appearance, owner.prefs_.surface_style);
            draw_themed_updown(window, dc, theme, owner.dpi_, theme.card_bg, &owner.ui_painter_);
        } else {
            owner.draw_option(window, dc);
        }
    }
    if (msg == WM_PAINT) EndPaint(window, &state);
    return 0;
}

} // namespace wsnip::win
