#include "win/settings.hpp"
#include "win/settings_control_ids.hpp"
#include "win/translation_service.hpp"

#include <array>
#include <cwchar>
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
    return id == QuickTipsId || id == ImportSettings ||
           id == ExportSettings || id == DiagnosticSettings || id == CloseId ||
           id == RecognitionTestStatus;
}

UiGlyph button_glyph_for_id(int id) {
    switch (id) {
    case QuickTipsId: return UiGlyph::Sparkle;
    case LlmPresetMenu: return UiGlyph::Sparkle;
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
    const auto id = GetDlgCtrlID(control);
    // Read-only edits ask for the static brush too; the sidebar service list sits directly on card_bg.
    const bool is_edit = (input && id != TranslationServiceListId) || class_is(control, WC_EDITW);
    const auto background = is_edit ? field_background(theme)
                          : is_footer_control(id) || id == OcrCloudNotice ? theme.canvas_bg
                          : theme.card_bg;
    const bool secondary = id == SelectionHelpId || id == OcrCloudNotice;
    SetTextColor(dc, rgb(!IsWindowEnabled(control) ? theme.ink_muted : secondary ? theme.ink_secondary : theme.ink_primary));
    SetBkColor(dc, rgb(background));
    SetDCBrushColor(dc, rgb(background));
    return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
}

bool Settings::draw_button(const NMCUSTOMDRAW& draw) const {
    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    const auto id = GetDlgCtrlID(draw.hdr.hwndFrom);
    if (settings_header_item(id)) return id != Tabs && draw_header_button(draw, theme);
    const auto surface_bg = is_footer_control(id) ? theme.canvas_bg : theme.card_bg;
    const bool primary = id == CloseId || id == SaveTranslation;
    return draw_themed_button_cd(draw, font_, theme, dpi_, surface_bg, primary, false,
                                 button_glyph_for_id(id), &ui_painter_);
}

Settings::ServiceRow Settings::describe_service(size_t index) const {
    const auto& profiles = prefs_.translation_profiles;
    if (index >= profiles.entries.size()) {
        return {prefs_.label(L"新服务", L"New service"), prefs_.label(L"未保存", L"Unsaved"),
                prefs_.label(L"草稿", L"Draft")};
    }
    const auto& service = profiles.entries[index];
    const auto& conn = service.connection;
    const bool primary = index == profiles.primary;
    const bool configured = valid_translation_profile(conn);
    ServiceRow row;
    row.title = service.display_name(prefs_.chinese());
    row.enabled = conn.enabled;
    row.active = primary && conn.enabled && configured;
    row.state = !conn.enabled ? prefs_.label(L"已停用", L"Disabled")
              : !configured ? prefs_.label(L"待配置", L"Needs setup")
              : primary ? prefs_.label(L"使用中", L"In use") : prefs_.label(L"已启用", L"Enabled");
    switch (conn.protocol) {
    case TranslationProtocol::ChatCompletions: row.detail = L"OpenAI Chat"; break;
    case TranslationProtocol::Responses:       row.detail = L"OpenAI Responses"; break;
    case TranslationProtocol::Anthropic:       row.detail = L"Anthropic"; break;
    case TranslationProtocol::Gemini:          row.detail = L"Google Gemini"; break;
    case TranslationProtocol::DeepL:           row.detail = L"DeepL"; break;
    case TranslationProtocol::Microsoft:       row.detail = L"Azure Translator"; break;
    case TranslationProtocol::Offline:         row.detail = prefs_.label(L"本地离线", L"Offline"); break;
    case TranslationProtocol::Baidu:           row.detail = prefs_.label(L"百度翻译", L"Baidu"); break;
    case TranslationProtocol::Youdao:          row.detail = prefs_.label(L"有道翻译", L"Youdao"); break;
    case TranslationProtocol::Tencent:         row.detail = prefs_.label(L"腾讯 TMT", L"Tencent TMT"); break;
    case TranslationProtocol::Caiyun:          row.detail = prefs_.label(L"彩云小译", L"Caiyun"); break;
    case TranslationProtocol::NiuTrans:        row.detail = prefs_.label(L"小牛翻译", L"NiuTrans"); break;
    case TranslationProtocol::Webhook:         row.detail = prefs_.label(L"自定义 HTTP", L"Custom HTTP"); break;
    case TranslationProtocol::GoogleDirect:    row.detail = L"Google Web"; break;
    case TranslationProtocol::DeepLX:          row.detail = L"DeepLX"; break;
    default: break;
    }
    if (translation_uses_model(conn.protocol) && !conn.model.empty()) row.detail = conn.model;
    if (primary && !row.active) row.detail.insert(0, prefs_.label(L"默认 · ", L"Default · "));
    return row;
}

void Settings::draw_service_row(const DRAWITEMSTRUCT& item) const {
    if (item.itemID >= service_rows_.size()) return;
    const auto& row = service_rows_[item.itemID];
    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    const bool selected = (item.itemState & ODS_SELECTED) != 0;
    const bool focused = (item.itemState & ODS_FOCUS) != 0;
    const RECT rc = item.rcItem;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    const auto dc = item.hDC;
    const int saved = SaveDC(dc);
    SelectObject(dc, detail_font_ ? detail_font_ : font_);
    SIZE measured{};
    GetTextExtentPoint32W(dc, row.state, static_cast<int>(std::wcslen(row.state)), &measured);
    const int badge_width = static_cast<int>(measured.cx) + units(14);
    const int badge_left = w - units(8) - badge_width;
    const auto ink = theme.dark ? color(0xff88e3b5) : color(0xff116443);
    if (theme.contrast) {
        FillRect(dc, &rc, GetSysColorBrush(selected ? COLOR_HIGHLIGHT : COLOR_WINDOW));
    } else if (auto* target = ui_painter_.begin(dc, rc)) {
        const float scale = dpi_ / 96.0f;
        target->Clear(theme.card_bg);
        if (selected || focused) {
            const auto surface = D2D1::RoundedRect(D2D1::RectF(scale, 2 * scale, w - 2 * scale, h - 2 * scale),
                                                    7 * scale, 7 * scale);
            if (selected) target->FillRoundedRectangle(surface, ui_painter_.brush(theme.active_soft_fill));
            if (focused) target->DrawRoundedRectangle(surface, ui_painter_.brush(theme.accent), 1.4f * scale);
        }
        const auto badge = D2D1::RoundedRect(D2D1::RectF(static_cast<float>(badge_left), 5 * scale,
                                            w - 8 * scale, 23 * scale), 6 * scale, 6 * scale);
        const auto tint = row.active ? (theme.dark ? color(0xff1c4539) : color(0xffdff5e9)) : theme.seg_track_bg;
        target->FillRoundedRectangle(badge, ui_painter_.brush(tint));
        ui_painter_.end();
    } else {
        SetDCBrushColor(dc, to_colorref(selected ? theme.active_soft_fill : theme.card_bg));
        FillRect(dc, &rc, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }

    SetBkMode(dc, TRANSPARENT);
    const auto set_ink = [&](D2D1_COLOR_F value) {
        SetTextColor(dc, theme.contrast ? GetSysColor(selected ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT) : to_colorref(value));
    };
    RECT badge{rc.left + badge_left, rc.top + units(5), rc.right - units(8), rc.top + units(23)};
    RECT title{rc.left + units(10), rc.top + units(4), badge.left - units(5), rc.top + units(23)};
    RECT detail{rc.left + units(10), rc.top + units(23), rc.right - units(8), rc.bottom - units(4)};
    constexpr auto format = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS;
    set_ink(row.active ? ink : theme.ink_secondary);
    DrawTextW(dc, row.state, -1, &badge, format | DT_CENTER);
    set_ink(theme.ink_secondary);
    DrawTextW(dc, row.detail.c_str(), -1, &detail, format | DT_LEFT);
    SelectObject(dc, font_);
    set_ink(row.enabled || selected ? theme.ink_primary : theme.ink_secondary);
    DrawTextW(dc, row.title.c_str(), -1, &title, format | DT_LEFT);
    if (focused && theme.contrast) DrawFocusRect(dc, &rc);
    RestoreDC(dc, saved);
}

void Settings::draw_navigation(HWND control, HDC dc) const {
    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    constexpr std::array<UiGlyph, 4> glyphs{UiGlyph::Sliders, UiGlyph::Keyboard, UiGlyph::ScanText, UiGlyph::Processor};
    draw_themed_tab_strip(control, dc, header_.navigation, theme, dpi_, theme.canvas_bg,
                          header_.icons ? std::span<const UiGlyph>(glyphs) : std::span<const UiGlyph>{}, &ui_painter_);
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
    if (msg == WM_KEYDOWN && GetDlgCtrlID(window) == Tabs &&
        (wp == VK_LEFT || wp == VK_RIGHT || wp == VK_HOME || wp == VK_END)) {
        // TCS_BUTTONS natively moves focus without selecting. Keep the former tab-strip shortcut.
        const auto result = DefSubclassProc(window, msg, wp, lp);
        const int focused = TabCtrl_GetCurFocus(window);
        if (focused >= 0 && focused != TabCtrl_GetCurSel(window)) {
            TabCtrl_SetCurSel(window, focused);
            NMHDR changed{window, Tabs, TCN_SELCHANGE};
            SendMessageW(GetParent(window), WM_NOTIFY, Tabs, reinterpret_cast<LPARAM>(&changed));
        }
        return result;
    }
    if (owner.colors_.contrast && !class_is(window, HOTKEY_CLASSW)) return DefSubclassProc(window, msg, wp, lp);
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
