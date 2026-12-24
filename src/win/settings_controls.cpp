#include "win/settings.hpp"
#include "win/settings_control_ids.hpp"
#include "win/translation_service.hpp"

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
    const auto id = GetDlgCtrlID(control);
    // Read-only edits ask for the static brush too; the sidebar service list sits directly on card_bg.
    const bool is_edit = (input && id != TranslationServiceListId) || class_is(control, WC_EDITW);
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

void Settings::draw_service_row(const DRAWITEMSTRUCT& item) const {
    if (item.itemID == static_cast<UINT>(-1)) return;
    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    const float scale = dpi_ / 96.0f;
    const auto& profiles = prefs_.translation_profiles;
    const size_t idx = static_cast<size_t>(item.itemID);
    const bool saved = idx < profiles.entries.size();
    const bool is_default = saved && idx == profiles.primary;
    const bool selected = (item.itemState & ODS_SELECTED) != 0;
    const bool focused = (item.itemState & ODS_FOCUS) != 0;
    const bool enabled = saved && profiles.entries[idx].connection.enabled;
    const bool configured = saved && valid_translation_profile(profiles.entries[idx].connection);

    std::wstring title = saved ? profiles.entries[idx].display_name(prefs_.chinese())
                               : std::wstring(prefs_.label(L"新服务（草稿）", L"New service (draft)"));
    std::wstring subtitle;
    if (saved) {
        const auto& conn = profiles.entries[idx].connection;
        switch (conn.protocol) {
        case TranslationProtocol::ChatCompletions: subtitle = L"OpenAI Chat"; break;
        case TranslationProtocol::Responses:       subtitle = L"OpenAI Responses"; break;
        case TranslationProtocol::Anthropic:       subtitle = L"Anthropic"; break;
        case TranslationProtocol::Gemini:          subtitle = L"Google Gemini"; break;
        case TranslationProtocol::DeepL:           subtitle = L"DeepL"; break;
        case TranslationProtocol::Microsoft:       subtitle = L"Azure Translator"; break;
        case TranslationProtocol::Offline:         subtitle = prefs_.label(L"本地离线", L"Offline"); break;
        case TranslationProtocol::Baidu:           subtitle = prefs_.label(L"百度翻译", L"Baidu"); break;
        case TranslationProtocol::Youdao:          subtitle = prefs_.label(L"有道翻译", L"Youdao"); break;
        case TranslationProtocol::Tencent:         subtitle = prefs_.label(L"腾讯 TMT", L"Tencent TMT"); break;
        case TranslationProtocol::Caiyun:          subtitle = prefs_.label(L"彩云小译", L"Caiyun"); break;
        case TranslationProtocol::NiuTrans:        subtitle = prefs_.label(L"小牛翻译", L"NiuTrans"); break;
        case TranslationProtocol::Webhook:         subtitle = prefs_.label(L"自定义 HTTP", L"Custom HTTP"); break;
        case TranslationProtocol::GoogleDirect:    subtitle = L"Google Web"; break;
        case TranslationProtocol::DeepLX:          subtitle = L"DeepLX"; break;
        default: break;
        }
        if (translation_uses_model(conn.protocol) && !conn.model.empty()) subtitle = conn.model;
    } else {
        subtitle = prefs_.label(L"未保存", L"Unsaved");
    }

    const RECT rc = item.rcItem;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    if (theme.contrast) {
        FillRect(item.hDC, &rc, GetSysColorBrush(selected ? COLOR_HIGHLIGHT : COLOR_WINDOW));
        SetBkMode(item.hDC, TRANSPARENT);
        SetTextColor(item.hDC, GetSysColor(selected ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT));
        RECT tr = rc;
        tr.left += units(8);
        tr.right -= units(6);
        SelectObject(item.hDC, font_);
        DrawTextW(item.hDC, title.c_str(), -1, &tr, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        if (focused) DrawFocusRect(item.hDC, &rc);
        return;
    }

    if (auto* target = ui_painter_.begin(item.hDC, rc)) {
        target->Clear(theme.card_bg);
        auto* br = ui_painter_.brush(theme.card_bg);
        const float fw = static_cast<float>(w);
        const float fh = static_cast<float>(h);
        if (selected) {
            const D2D1_RECT_F pill = D2D1::RectF(1.0f * scale, 2.0f * scale, fw - 2.0f * scale, fh - 2.0f * scale);
            const float cr = 7.5f * scale;
            br->SetColor(theme.active_soft_fill);
            target->FillRoundedRectangle(D2D1::RoundedRect(pill, cr, cr), br);
            br->SetColor(focused ? theme.accent : theme.border_strong);
            target->DrawRoundedRectangle(D2D1::RoundedRect(pill, cr, cr), br, std::max(1.0f, (focused ? 1.4f : 1.0f) * scale));
            // Crisp MSnip-style left accent indicator bar.
            const D2D1_RECT_F bar = D2D1::RectF(2.5f * scale, 9.0f * scale, 5.2f * scale, fh - 9.0f * scale);
            br->SetColor(theme.accent);
            target->FillRoundedRectangle(D2D1::RoundedRect(bar, 1.5f * scale, 1.5f * scale), br);
        }
        // Status dot: green (enabled & valid), amber (enabled but incomplete), muted grey (disabled).
        const D2D1_COLOR_F dot = enabled ? (configured ? D2D1::ColorF(0.13f, 0.77f, 0.37f, 1.0f)
                                                       : D2D1::ColorF(0.96f, 0.62f, 0.04f, 1.0f))
                                         : D2D1::ColorF(theme.ink_muted.r, theme.ink_muted.g, theme.ink_muted.b, 0.45f);
        br->SetColor(dot);
        target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(14.0f * scale, 15.0f * scale), 3.4f * scale, 3.4f * scale), br);

        if (is_default) {
            const float bw = (prefs_.chinese() ? 32.0f : 44.0f) * scale;
            const D2D1_RECT_F badge = D2D1::RectF(fw - bw - 6.0f * scale, 6.5f * scale, fw - 6.0f * scale, 21.5f * scale);
            br->SetColor(theme.dark ? D2D1::ColorF(0.18f, 0.34f, 0.62f, 0.85f) : D2D1::ColorF(0.86f, 0.92f, 1.0f, 1.0f));
            target->FillRoundedRectangle(D2D1::RoundedRect(badge, 4.5f * scale, 4.5f * scale), br);
        }
        ui_painter_.end();
    }

    const int saved_dc = SaveDC(item.hDC);
    SetBkMode(item.hDC, TRANSPARENT);
    const int badge_reserve = is_default ? units(prefs_.chinese() ? 40 : 52) : units(8);
    RECT line1{rc.left + units(23), rc.top + units(5), rc.right - badge_reserve, rc.top + units(23)};
    RECT line2{rc.left + units(23), rc.top + units(23), rc.right - units(8), rc.bottom - units(4)};

    SelectObject(item.hDC, font_);
    SetTextColor(item.hDC, to_colorref(selected ? theme.accent : (enabled ? theme.ink_primary : theme.ink_secondary)));
    DrawTextW(item.hDC, title.c_str(), -1, &line1, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);

    const HFONT sub_font = CreateFontW(-units(11), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    if (sub_font) SelectObject(item.hDC, sub_font);
    SetTextColor(item.hDC, to_colorref(theme.ink_muted));
    DrawTextW(item.hDC, subtitle.c_str(), -1, &line2, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    if (is_default) {
        const int bw = units(prefs_.chinese() ? 32 : 44);
        RECT br_rc{rc.right - bw - units(6), rc.top + units(6), rc.right - units(6), rc.top + units(22)};
        SetTextColor(item.hDC, to_colorref(theme.accent));
        DrawTextW(item.hDC, prefs_.label(L"默认", L"Default"), -1, &br_rc, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    }
    RestoreDC(item.hDC, saved_dc);
    if (sub_font) DeleteObject(sub_font);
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
