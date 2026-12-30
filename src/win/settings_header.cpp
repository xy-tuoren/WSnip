#include "win/settings.hpp"

#include "win/messages.hpp"
#include "win/release_check.hpp"
#include "win/settings_control_ids.hpp"

#include <shellapi.h>

namespace wsnip::win {
namespace {
constexpr std::array tabs_zh{L"通用", L"快捷键", L"识字与翻译", L"模型与服务"};
constexpr std::array tabs_en{L"General", L"Shortcuts", L"OCR and translation", L"Models and services"};
constexpr std::array tabs_short{L"General", L"Shortcuts", L"OCR / Translate", L"Services"};
constexpr std::array tabs_brief{L"General", L"Keys", L"OCR", L"Services"};
constexpr std::array tabs_brief_zh{L"通用", L"快捷键", L"识字", L"服务"};
constexpr std::array actions{UpdateSettings, HeaderThemeId, HeaderProjectId, HeaderPinId, HeaderMinimizeId, HeaderMaximizeId, CloseId};

std::wstring version_text() { return L"v" + std::wstring(installed_release_version()); }

// The same embedded 16 by 16 project mark as MSnip's GeekSettingsTheme, in hundredths of a unit.
ComPtr<ID2D1PathGeometry> project_mark(ID2D1RenderTarget& target) {
    constexpr uint16_t points[]{
        358, 0, 0, 358, 0, 800, 0, 1154, 229, 1453, 547, 1559, 587, 1566, 602, 1542, 602, 1521,
        602, 1502, 601, 1439, 601, 1372, 400, 1409, 348, 1323, 332, 1278, 323, 1255, 284, 1184, 250, 1165,
        222, 1150, 182, 1113, 249, 1112, 312, 1111, 357, 1170, 372, 1194, 444, 1315, 559, 1281, 605, 1260,
        612, 1208, 633, 1173, 656, 1153, 478, 1133, 292, 1064, 292, 758, 292, 671, 323, 599, 374, 543,
        366, 523, 338, 441, 382, 331, 382, 331, 449, 310, 602, 413, 666, 395, 734, 386, 802, 386,
        870, 386, 938, 395, 1002, 413, 1155, 309, 1222, 331, 1222, 331, 1266, 441, 1238, 523, 1230, 543,
        1281, 599, 1312, 670, 1312, 758, 1312, 1065, 1125, 1133, 947, 1153, 976, 1178, 1001, 1226, 1001, 1301,
        1001, 1408, 1000, 1494, 1000, 1521, 1000, 1542, 1015, 1567, 1055, 1559, 1373, 1453, 1600, 1154, 1600, 800,
        1600, 358, 1242, 0, 800, 0
    };
    static_assert(std::size(points) % 6 == 0);
    ComPtr<ID2D1Factory> factory;
    target.GetFactory(&factory);
    ComPtr<ID2D1PathGeometry> geometry;
    ComPtr<ID2D1GeometrySink> sink;
    if (!factory || FAILED(factory->CreatePathGeometry(&geometry)) || FAILED(geometry->Open(&sink))) return {};
    const auto point = [&](size_t i) { return D2D1::Point2F(points[i] * 0.01f, points[i + 1] * 0.01f); };
    sink->BeginFigure({8, 0}, D2D1_FIGURE_BEGIN_FILLED);
    for (size_t i = 0; i < std::size(points); i += 6)
        sink->AddBezier(D2D1::BezierSegment(point(i), point(i + 2), point(i + 4)));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (FAILED(sink->Close())) return {};
    return geometry;
}

void tab_padding(HWND tabs, int pad, bool chinese, bool insert, bool compact = false, bool brief = false) {
    TabCtrl_SetPadding(tabs, pad, 0);
    const auto& names = brief ? (chinese ? tabs_brief_zh : tabs_brief) : chinese ? tabs_zh : compact ? tabs_short : tabs_en;
    for (int i = 0; i < static_cast<int>(names.size()); ++i) {
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = const_cast<wchar_t*>(names[static_cast<size_t>(i)]);
        // Changing TCM_SETPADDING alone leaves previously inserted native hit rectangles unchanged.
        if (insert) TabCtrl_InsertItem(tabs, i, &item);
        else TabCtrl_SetItem(tabs, i, &item);
    }
}
} // namespace

void Settings::release_header() {
    hide_selection_help();
    if (header_.tips && IsWindow(header_.tips)) DestroyWindow(header_.tips);
    if (hwnd_ && header_.accessibility) {
        for (const int id : actions) {
            if (const auto button = GetDlgItem(hwnd_, id))
                header_.accessibility->ClearHwndProps(button, msaa::client_id, CHILDID_SELF, &msaa::name, 1);
        }
        for (const auto id : {HotkeyStatusId, SelectionStatusId, SelectionHelpId, QuickTipsId, RevealTranslationKey, LlmPresetMenu}) {
            if (const auto button = GetDlgItem(hwnd_, id))
                header_.accessibility->ClearHwndProps(button, msaa::client_id, CHILDID_SELF, &msaa::name, 1);
        }
        for (const auto id : {CustomizeSelectionActionsId, ModelAdvanced}) {
            if (const auto button = GetDlgItem(hwnd_, id))
                header_.accessibility->ClearHwndProps(button, msaa::client_id, CHILDID_SELF, &msaa::description, 1);
        }
        constexpr std::array numeric{msaa::name, msaa::description};
        for (const auto id : {GifRecordingPresetId, Mp4QualityId, Mp4RateId})
            if (const auto control = GetDlgItem(hwnd_, id))
                header_.accessibility->ClearHwndProps(control, msaa::client_id, CHILDID_SELF,
                                                      numeric.data(), static_cast<int>(numeric.size()));
        for (const auto& ids : capture_numbers)
            for (const auto id : {ids.edit, ids.decrease, ids.increase})
                if (const auto control = GetDlgItem(hwnd_, id))
                    header_.accessibility->ClearHwndProps(control, msaa::client_id, CHILDID_SELF,
                                                          numeric.data(), static_cast<int>(numeric.size()));
        constexpr std::array properties{msaa::name, msaa::value};
        for (size_t i = 0; i < prefs_.hotkeys.size(); ++i) {
            if (const auto field = GetDlgItem(hwnd_, ShortcutFirst + static_cast<int>(i)))
                header_.accessibility->ClearHwndProps(field, msaa::client_id, CHILDID_SELF,
                                                     properties.data(), static_cast<int>(properties.size()));
        }
    }
    if (tab_ && IsWindow(tab_)) SendMessageW(tab_, WM_SETFONT, 0, FALSE);
    for (const auto font : {header_.navigation.normal, header_.navigation.selected, header_.brand, header_.version})
        if (font) DeleteObject(font);
    header_ = {};
}

void Settings::build_header() {
    const auto make_font = [&](int size, int weight, const wchar_t* family) {
        return CreateFontW(-units(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, family);
    };
    const auto family = ui_font_family(prefs_.chinese());
    header_.navigation.normal = make_font(13, FW_NORMAL, family);
    // GDI can synthesize a wider weight for "Segoe UI" at 600. Use the named
    // face so a long selected caption still fits alongside its icon.
    header_.navigation.selected = prefs_.chinese() ? make_font(13, FW_BOLD, family)
                                                   : make_font(13, FW_SEMIBOLD, L"Segoe UI Semibold");
    header_.brand = make_font(15, FW_BOLD, L"Segoe UI");
    header_.version = make_font(11, FW_NORMAL, L"Consolas");
    tab_ = child(WC_TABCONTROLW, L"", {0, 8, form_width, 42}, TCS_BUTTONS | TCS_FOCUSONBUTTONDOWN | WS_TABSTOP, Tabs);
    SendMessageW(tab_, WM_SETFONT, reinterpret_cast<WPARAM>(header_.navigation.normal), FALSE);
    TabCtrl_SetMinTabWidth(tab_, 0);
    TabCtrl_SetItemSize(tab_, 0, units(34));
    header_.padding = units(8);
    tab_padding(tab_, header_.padding, prefs_.chinese(), true);
    RECT first{}, last{};
    TabCtrl_GetItemRect(tab_, 0, &first);
    TabCtrl_GetItemRect(tab_, 3, &last);
    // Native edge and inter-item spacing depend on the system theme. Measure them, including the
    // right edge needed to suppress the tab control's own scroll buttons.
    header_.base_width = static_cast<int>(last.right + first.left) - 8 * header_.padding;
    TabCtrl_SetCurSel(tab_, selected_tab_);
    for (const int id : actions) {
        const DWORD style = id == HeaderPinId ? BS_AUTOCHECKBOX | BS_PUSHLIKE : BS_PUSHBUTTON;
        child(L"BUTTON", L"", {0, 10, 30, 40}, WS_TABSTOP | style, id);
    }
    msaa::create(header_.accessibility.GetAddressOf());
    header_.tips = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                                   CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                                   hwnd_, nullptr, GetModuleHandleW(nullptr), nullptr);
    refresh_header();
}

void Settings::layout_header() {
    if (!tab_ || !header_.base_width) return;
    RECT client{};
    GetClientRect(hwnd_, &client);
    const int width = static_cast<int>(client.right);
    if (width <= 0) return;
    const bool stacked = stacked_header(width);
    const bool short_names = !prefs_.chinese() && width < units(900);
    const bool brief = stacked || (colors_.contrast ? width < units(668) : short_names && width < units(576));
    if (header_.short_names != short_names || header_.brief != brief) {
        header_.short_names = short_names;
        header_.brief = brief;
        tab_padding(tab_, header_.padding, prefs_.chinese(), false, short_names, brief);
        RECT first{}, last{};
        TabCtrl_GetItemRect(tab_, 0, &first);
        TabCtrl_GetItemRect(tab_, 3, &last);
        header_.base_width = static_cast<int>(last.right + first.left) - 8 * header_.padding;
    }
    const int edge = std::clamp((width - units(580)) / 6, units(6), units(14));
    const int gap = width < units(680) ? units(5) : units(10);
    const int compact_width = units(available_update_.empty() ? 54 : 70);
    const int caption = std::clamp((width - units(512)) / 6, units(23), units(34));
    // At high zoom the system paints text buttons for all actions in
    // contrast themes. Give navigation its own row before clipping Close.
    const int max_side = (width - 2 * (edge + gap) - compact_width - 3 * caption) / 3;
    const int side = colors_.contrast && stacked ? std::clamp(max_side, units(20), units(60))
        : units(colors_.contrast ? 60 : width < units(640) ? 25 : 30);
    const int stride = side + std::clamp((width - units(670)) / 16, 0, units(7));
    const int actions_width = 2 * stride + side + gap + 3 * caption;
    const int full = units(colors_.contrast ? 128 : available_update_.empty() ? 106 : 124);
    const int room = width - 2 * (edge + gap) - actions_width;
    header_.icons = !stacked && !colors_.contrast && header_.base_width + 8 * units(18) <= room - full;
    int padding = units(header_.icons ? 18 : 8);
    header_.compact = stacked || header_.base_width + 8 * padding > room - full;
    const int brand_width = header_.compact ? compact_width : full;
    const int nav_room = stacked ? width - 2 * edge : room - brand_width;
    if (header_.compact)
        padding = std::clamp((nav_room - header_.base_width) / 8, stacked ? 0 : units(4), padding);
    const int minimum = header_.base_width + 8 * padding;
    const int available = std::max(minimum, nav_room);
    padding += std::max(0, std::min(available - minimum, std::max(units(372) - minimum, units(14)))) / 8;
    if (padding != header_.padding) {
        tab_padding(tab_, padding, prefs_.chinese(), false, header_.short_names, header_.brief);
        header_.padding = padding;
    }
    const int nav_width = header_.base_width + 8 * padding;
    const int first = stacked ? edge : edge + brand_width + gap;
    const int nav_x = std::clamp((width - nav_width) / 2, first, first + available - nav_width);
    const int right = stacked ? width - edge - actions_width : edge + brand_width + 2 * gap + available;
    header_.scroll_limit = stacked ? 0 : std::max(0, right + actions_width + edge - width);
    const auto place = [&](int id, int x, int w, int h) {
        const auto control = GetDlgItem(hwnd_, id);
        if (!control) return;
        const int y = stacked ? (id == Tabs ? units(37) : (units(36) - h) / 2) : (units(header_height) - h) / 2;
        SetWindowPos(control, nullptr, x - std::min(header_.scroll_limit, offset_.x), y,
                     w, h, SWP_NOACTIVATE | SWP_NOZORDER);
    };
    place(UpdateSettings, edge, brand_width, units(34));
    place(Tabs, nav_x, nav_width, units(34));
    place(HeaderThemeId, right, side, units(30));
    place(HeaderProjectId, right + stride, side, units(30));
    place(HeaderPinId, right + 2 * stride, side, units(30));
    const int end = right + actions_width;
    place(HeaderMinimizeId, end - 3 * caption, caption, units(32));
    place(HeaderMaximizeId, end - 2 * caption, caption, units(32));
    place(CloseId, end - caption, caption, units(32));
    // Native button captions remain usable when Windows paints high-contrast controls.
    const auto title = header_.compact ? std::wstring(available_update_.empty() ? L"WSnip" : L"WSnip ↑")
                                       : L"WSnip " + version_text() + (available_update_.empty() ? L"" : L" ↑");
    SetDlgItemTextW(hwnd_, UpdateSettings, title.c_str());
    InvalidateRect(tab_, nullptr, TRUE);
}

void Settings::set_available_update(std::wstring_view version) {
    if (available_update_ == version) return;
    available_update_ = version;
    refresh_header();
}

void Settings::refresh_header() {
    if (!tab_ || !GetDlgItem(hwnd_, HeaderPinId)) return;
    const auto dark = dark_appearance(prefs_.appearance);
    const auto theme_label = dark ? prefs_.label(L"浅色", L"Light") : prefs_.label(L"深色", L"Dark");
    SetDlgItemTextW(hwnd_, HeaderThemeId, theme_label);
    SetDlgItemTextW(hwnd_, HeaderProjectId, L"GitHub");
    SetDlgItemTextW(hwnd_, HeaderPinId, pinned_ ? prefs_.label(L"取消置顶", L"Unpin") : prefs_.label(L"置顶", L"Pin"));
    header_.maximized = IsZoomed(hwnd_) != FALSE;
    SetDlgItemTextW(hwnd_, HeaderMinimizeId, L"−");
    SetDlgItemTextW(hwnd_, HeaderMaximizeId, header_.maximized ? L"❐" : L"□");
    SetDlgItemTextW(hwnd_, CloseId, L"×");
    CheckDlgButton(hwnd_, HeaderPinId, pinned_ ? BST_CHECKED : BST_UNCHECKED);
    layout_header();
    const auto version = available_update_.empty()
        ? L"WSnip " + version_text() + prefs_.label(L" · 检查更新", L" · Check for updates")
        : prefs_.label(L"有新版本，查看更新 ", L"View update ") + available_update_;
    const std::array<std::wstring, actions.size()> captions{
        version, dark ? prefs_.label(L"切换到浅色外观", L"Switch to light appearance")
                      : prefs_.label(L"切换到深色外观", L"Switch to dark appearance"),
        prefs_.label(L"在浏览器打开 WSnip 的 GitHub 主页", L"Open the WSnip project on GitHub"),
        pinned_ ? prefs_.label(L"取消设置窗口置顶", L"Unpin settings") : prefs_.label(L"设置窗口置顶", L"Keep settings on top"),
        prefs_.label(L"最小化", L"Minimize"),
        header_.maximized ? prefs_.label(L"还原", L"Restore") : prefs_.label(L"最大化", L"Maximize"),
        prefs_.label(L"关闭", L"Close")};
    for (size_t i = 0; i < actions.size(); ++i) {
        const auto control = GetDlgItem(hwnd_, actions[i]);
        if (!control || captions[i] == header_.descriptions[i]) continue;
        if (header_.accessibility)
            header_.accessibility->SetHwndPropStr(control, msaa::client_id, CHILDID_SELF, msaa::name, captions[i].c_str());
        TOOLINFOW tool{};
        tool.cbSize = sizeof(tool);
        tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        tool.hwnd = hwnd_;
        tool.uId = reinterpret_cast<UINT_PTR>(control);
        if (header_.tips) SendMessageW(header_.tips, TTM_DELTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
        header_.descriptions[i] = captions[i];
        tool.lpszText = header_.descriptions[i].data();
        if (header_.tips) SendMessageW(header_.tips, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
        InvalidateRect(control, nullptr, TRUE);
    }
}

bool Settings::header_command(int id) {
    switch (id) {
    case HeaderMinimizeId:
        SendMessageW(hwnd_, WM_SYSCOMMAND, SC_MINIMIZE, 0);
        return true;
    case HeaderMaximizeId:
        SendMessageW(hwnd_, WM_SYSCOMMAND, IsZoomed(hwnd_) ? SC_RESTORE : SC_MAXIMIZE, 0);
        return true;
    case UpdateSettings:
        PostMessageW(host_, show_release_check, !available_update_.empty(), reinterpret_cast<LPARAM>(hwnd_));
        return true;
    case HeaderThemeId:
        if (!apply_appearance(host_, prefs_, dark_appearance(prefs_.appearance) ? Appearance::Light : Appearance::Dark))
            MessageBoxW(hwnd_, prefs_.label(L"无法保存外观。", L"Couldn't save the appearance."), L"WSnip", MB_OK | MB_ICONWARNING);
        refresh_appearance();
        return true;
    case HeaderProjectId:
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(hwnd_, L"open", L"https://github.com/xy-tuoren/WSnip",
                                                    nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
            MessageBoxW(hwnd_, prefs_.label(L"未能打开项目主页。", L"Couldn't open the project page."), L"WSnip", MB_OK | MB_ICONWARNING);
        return true;
    case HeaderPinId: {
        const bool pin = IsDlgButtonChecked(hwnd_, HeaderPinId) == BST_CHECKED;
        if (set_settings_window_pinned(pin)) pinned_ = pin;
        else MessageBoxW(hwnd_, prefs_.label(L"未能保存置顶设置。", L"Couldn't save the window pin setting."),
                         L"WSnip", MB_OK | MB_ICONWARNING);
        update_level(GetActiveWindow() == hwnd_);
        refresh_header();
        return true;
    }
    default: return false;
    }
}

bool Settings::draw_header_button(const NMCUSTOMDRAW& draw, const UiTheme& theme) const {
    const auto control = draw.hdr.hwndFrom;
    const int id = GetDlgCtrlID(control);
    if (id == HeaderPinId || id == HeaderThemeId) {
        const auto icon = id == HeaderThemeId ? (theme.dark ? UiGlyph::Sun : UiGlyph::Moon)
                        : pinned_ ? UiGlyph::PinFilled : UiGlyph::Pin;
        return draw_tool_glyph_cd(draw, theme, dpi_, theme.bar_bg, icon, id == HeaderPinId && pinned_, ui_painter_);
    }
    RECT area{};
    GetClientRect(control, &area);
    auto* target = ui_painter_.begin(draw.hdc, area);
    if (!target) return false;
    const float scale = dpi_ / 96.0f;
    const float cx = area.right * 0.5f;
    const float cy = area.bottom * 0.5f;
    const bool brand = id == UpdateSettings;
    const bool hot = (draw.uItemState & (CDIS_HOT | CDIS_SELECTED)) != 0;
    const bool focus = (draw.uItemState & CDIS_FOCUS) != 0 ||
        (GetFocus() == control && !(SendMessageW(control, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS));
    const bool update = brand && !available_update_.empty();
    target->Clear(theme.bar_bg);
    auto* brush = ui_painter_.brush(theme.ink_secondary);
    if (id == HeaderMinimizeId || id == HeaderMaximizeId || id == CloseId) {
        const auto bg = hot && id == CloseId ? color(0xffc42b1c) : hot ? theme.hover_fill : theme.bar_bg;
        const auto tile = D2D1::RoundedRect(D2D1::RectF(scale, scale, 2 * cx - scale, 2 * cy - scale), 6 * scale, 6 * scale);
        target->FillRoundedRectangle(tile, ui_painter_.brush(bg));
        if (focus) target->DrawRoundedRectangle(tile, ui_painter_.brush(theme.accent), scale);
        brush->SetColor(hot && id == CloseId ? color(0xffffffff) : hot ? theme.ink_primary : theme.ink_secondary);
        const float r = 5 * scale, stroke = std::max(1.1f, scale);
        if (id == CloseId) {
            target->DrawLine({cx - r, cy - r}, {cx + r, cy + r}, brush, stroke);
            target->DrawLine({cx - r, cy + r}, {cx + r, cy - r}, brush, stroke);
        } else if (id == HeaderMinimizeId) {
            target->DrawLine({cx - r, cy}, {cx + r, cy}, brush, stroke);
        } else if (header_.maximized) {
            target->DrawRectangle(D2D1::RectF(cx - r, cy - 2 * scale, cx + 2 * scale, cy + r), brush, stroke);
            target->DrawLine({cx - 2 * scale, cy - r}, {cx + r, cy - r}, brush, stroke);
            target->DrawLine({cx + r, cy - r}, {cx + r, cy + 2 * scale}, brush, stroke);
        } else {
            target->DrawRectangle(D2D1::RectF(cx - r, cy - r, cx + r, cy + r), brush, stroke);
        }
        ui_painter_.end();
        return true;
    }
    const auto background = D2D1::RoundedRect(D2D1::RectF(scale, scale, 2 * cx - scale, 2 * cy - scale),
                                              7 * scale, 7 * scale);
    if (hot) {
        brush->SetColor(theme.hover_fill);
        target->FillRoundedRectangle(background, brush);
    }
    if (focus) {
        brush->SetColor(theme.accent);
        target->DrawRoundedRectangle(background, brush, 1.4f * scale);
    }
    const int name_width = units(54);
    if (brand && update) {
        const auto pill = D2D1::RoundedRect(D2D1::RectF(static_cast<float>(name_width), cy - 11 * scale,
                                                       2 * cx - 4 * scale, cy + 11 * scale), 11 * scale, 11 * scale);
        brush->SetColor(theme.active_soft_fill);
        target->FillRoundedRectangle(pill, brush);
        const float x = header_.compact ? (name_width + 2 * cx - 4 * scale) / 2 : 2 * cx - 16 * scale;
        draw_ui_glyph(*target, brush, ui_painter_.round_stroke(), UiGlyph::ArrowUp,
                      D2D1::RectF(x - 6 * scale, cy - 6 * scale, x + 6 * scale, cy + 6 * scale),
                      theme.accent, 1.4f * scale);
        const auto dot = D2D1::Point2F(pill.rect.right - scale, pill.rect.top + scale);
        brush->SetColor(theme.bar_bg);
        target->FillEllipse(D2D1::Ellipse(dot, 3.8f * scale, 3.8f * scale), brush);
        brush->SetColor(color(0xffff6b38));
        target->FillEllipse(D2D1::Ellipse(dot, 2.5f * scale, 2.5f * scale), brush);
    } else if (id == HeaderProjectId) {
        if (!header_.project_mark) header_.project_mark = project_mark(*target);
        if (header_.project_mark) {
            target->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) *
                                 D2D1::Matrix3x2F::Translation(cx - 8 * scale, cy - 8 * scale));
            brush->SetColor(hot ? theme.ink_primary : theme.ink_secondary);
            target->FillGeometry(header_.project_mark.Get(), brush);
            target->SetTransform(D2D1::Matrix3x2F::Identity());
        }
    }
    ui_painter_.end();
    if (!brand) return true;
    const auto saved = SaveDC(draw.hdc);
    SetBkMode(draw.hdc, TRANSPARENT);
    SetTextColor(draw.hdc, to_colorref(theme.ink_primary));
    SelectObject(draw.hdc, header_.brand);
    constexpr auto flags = DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX;
    RECT name{0, 0, name_width, area.bottom};
    DrawTextW(draw.hdc, L"WSnip", -1, &name, flags);
    if (!header_.compact) {
        RECT version{name_width, 0, area.right - units(update ? 22 : 3), area.bottom};
        SelectObject(draw.hdc, header_.version);
        SetTextColor(draw.hdc, to_colorref(update || hot ? theme.accent : theme.ink_secondary));
        DrawTextW(draw.hdc, version_text().c_str(), -1, &version, flags);
    }
    RestoreDC(draw.hdc, saved);
    return true;
}

} // namespace wsnip::win
