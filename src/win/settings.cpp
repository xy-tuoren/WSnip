#include "win/settings.hpp"
#include "win/language_picker.hpp"
#include "win/translation_direction.hpp"
#include "win/filename_settings.hpp"
#include "win/formula_settings.hpp"
#include "win/messages.hpp"
#include "win/ocr_engine.hpp"
#include "win/ocr_service_settings.hpp"
#include "win/quick_tips.hpp"
#include "win/selection_action_settings.hpp"
#include "win/preferences_file.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"
#include "win/settings_control_ids.hpp"
#include "win/speech_playback.hpp"
#include "win/diagnostic_log.hpp"
#include "win/settings_tools.hpp"

#include <commctrl.h>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <dwmapi.h>
#include <shellapi.h>
#include <utility>

namespace wsnip::win {
namespace {
constexpr auto settings_class = L"WSnip.Settings";
constexpr UINT choose_translation_service = WM_APP + 67;

std::wstring duration_field_text(int tenths) {
    auto text = std::to_wstring(tenths / 10);
    if (tenths % 10) text += L"." + std::to_wstring(tenths % 10);
    return text;
}
} // namespace

Settings::Settings(HWND host, Preferences& preferences, const HotkeyRegistrations& registered,
                   ApplySettings apply_settings, std::function<void()> retry_shortcuts)
    : host_(host), prefs_(preferences), shortcut_registrations_(registered),
      apply_settings_(std::move(apply_settings)), retry_shortcuts_(std::move(retry_shortcuts)),
      selected_service_(preferences.translation_profiles.primary) {}

Settings::~Settings() {
    pending_recognition_test_.reset();
    pending_test_.reset();
    pending_models_.reset();
    speech_voices_.clear();
    cancel_pending_shortcut_commit();
    shortcut_recorder_.cancel_pending();
    shortcut_recorder_field_ = nullptr;
    release_header();
    if (hwnd_) DestroyWindow(hwnd_);
    if (font_) DeleteObject(font_);
    if (detail_font_) DeleteObject(detail_font_);
}

int Settings::units(int value) const { return dip(value, dpi_); }

void Settings::refresh_selection_bubble() {
    if (hwnd_) SendDlgItemMessageW(hwnd_, SelectionBubbleId, BM_SETCHECK, prefs_.selection_bubble ? BST_CHECKED : BST_UNCHECKED, 0);
}

void Settings::refresh_shelf_trigger() {
    if (hwnd_) SendDlgItemMessageW(hwnd_, ShelfTriggerId, CB_SETCURSEL, static_cast<WPARAM>(prefs_.shelf_trigger), 0);
}

void Settings::refresh_appearance() {
    if (refreshing_appearance_) return;
    struct Guard {
        bool& active;
        ~Guard() { active = false; }
    } guard{refreshing_appearance_};
    refreshing_appearance_ = true;
    colors_ = Palette::load(prefs_.appearance);
    apply_window_chrome(hwnd_, prefs_.appearance, prefs_.surface_style, SurfaceRole::Window);
    apply_dark_scrollbars(hwnd_, prefs_.appearance, prefs_.surface_style);
    for (const auto& entry : children_) apply_dark_scrollbars(entry.window, prefs_.appearance, prefs_.surface_style);
    if (const auto choice = GetDlgItem(hwnd_, AppearanceId); choice &&
        SendMessageW(choice, CB_GETCURSEL, 0, 0) != static_cast<LRESULT>(prefs_.appearance))
        SendMessageW(choice, CB_SETCURSEL, static_cast<WPARAM>(prefs_.appearance), 0);
    if (const auto surface = GetDlgItem(hwnd_, SurfaceStyleId); surface &&
        SendMessageW(surface, CB_GETCURSEL, 0, 0) != static_cast<LRESULT>(prefs_.surface_style))
        SendMessageW(surface, CB_SETCURSEL, static_cast<WPARAM>(prefs_.surface_style), 0);
    refresh_header();
    RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_FRAME);
}

void Settings::update_level(bool active) {
    const bool topmost = pinned_ || (active && above_results_);
    if (((GetWindowLongPtrW(hwnd_, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0) == topmost) return;
    SetWindowPos(hwnd_, topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
}

bool Settings::open(int tab, bool above_results) {
    above_results_ = above_results;
    const bool change_tab = tab >= 0 && tab != selected_tab_;
    if (change_tab) {
        cancel_translation_test();
        if (selected_tab_ == 2) cancel_recognition_test();
        selected_tab_ = tab;
    }
    if (hwnd_) {
        if (change_tab) build();
        ShowWindow(hwnd_, SW_RESTORE);
        SetForegroundWindow(hwnd_);
        update_level(GetActiveWindow() == hwnd_);
        if (change_tab) SetFocus(tab_);
        return true;
    }
    if (!graphics_.open()) return false;
    pinned_ = settings_window_pinned();
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hIcon = LoadIconW(cls.hInstance, MAKEINTRESOURCEW(101));
    cls.lpszClassName = settings_class;
    cls.lpfnWndProc = dispatch;
    RegisterClassExW(&cls);
    const auto mouse = screen_cursor();
    dpi_ = monitor_dpi(mouse);
    const auto frame = fit_form(work_area(mouse));
    hwnd_ = CreateWindowExW(0, settings_class, prefs_.label(L"WSnip 设置", L"WSnip settings"), frame_style,
                            frame.left, frame.top, frame.width(), frame.height(), nullptr, nullptr, cls.hInstance, this);
    if (!hwnd_) return false;
    build();
    ShowWindow(hwnd_, SW_SHOWNORMAL);
    SetForegroundWindow(hwnd_);
    update_level(GetActiveWindow() == hwnd_);
    SetFocus(tab_);
    return true;
}

LRESULT CALLBACK Settings::dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* settings = static_cast<Settings*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        settings->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(settings));
    }
    auto* settings = reinterpret_cast<Settings*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!settings) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == WM_NCDESTROY) {
        settings->hwnd_ = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    try {
        return settings->message(msg, wp, lp);
    } catch (...) {
        settings->close();
        return msg == WM_NCCREATE ? FALSE : 0;
    }
}

LRESULT Settings::message(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint(); return 0;
    case WM_PRINTCLIENT: if (wp) paint(reinterpret_cast<HDC>(wp)); return 0;
    case WM_CLOSE: close(); return 0;
    case WM_COMMAND:
        if (!building_ && HIWORD(wp) == CBN_SETFOCUS && lp) reveal(reinterpret_cast<HWND>(lp));
        if (!building_) command(LOWORD(wp), HIWORD(wp), reinterpret_cast<HWND>(lp));
        return 0;
    case WM_MEASUREITEM:
        if (lp && wp == TranslationServiceListId) {
            reinterpret_cast<MEASUREITEMSTRUCT*>(lp)->itemHeight = static_cast<UINT>(units(44));
            return TRUE;
        }
        break;
    case WM_DRAWITEM:
        if (lp && wp == TranslationServiceListId) {
            draw_service_row(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
            return TRUE;
        }
        break;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
        if (!colors_.contrast)
            return control_colors(reinterpret_cast<HWND>(lp), reinterpret_cast<HDC>(wp), msg != WM_CTLCOLORSTATIC);
        break;
    case WM_NOTIFY: {
        const auto& notice = *reinterpret_cast<const NMHDR*>(lp);
        if (notice.code == NM_CUSTOMDRAW && !colors_.contrast) {
            const auto& draw = *reinterpret_cast<const NMCUSTOMDRAW*>(lp);
            if (draw.dwDrawStage == CDDS_PREPAINT && draw_button(draw))
                return CDRF_SKIPDEFAULT;
        }
        if (notice.hwndFrom == tab_ && notice.code == TCN_SELCHANGE) {
            const auto selected = std::max(0, TabCtrl_GetCurSel(tab_));
            if (selected != selected_tab_) {
                cancel_translation_test();
                if (selected_tab_ == 2) cancel_recognition_test();
            }
            selected_tab_ = selected;
            PostMessageW(hwnd_, WM_APP + 41, 0, 0);
        }
        if (!building_ && notice.code == UDN_DELTAPOS &&
            (notice.idFrom == HistoryLimitStepId || notice.idFrom == NotificationDurationStepId)) {
            const auto delta = reinterpret_cast<const NMUPDOWN*>(lp)->iDelta;
            const auto field = notice.idFrom == HistoryLimitStepId ? HistoryLimitId : NotificationDurationId;
            commit_capture_number(GetDlgItem(hwnd_, field), (delta > 0) - (delta < 0));
            return TRUE;
        }
        break;
    }
    case WM_APP + 41:
        build();
        if (wp == SelectionShortcutId && selected_tab_ == 1) {
            const auto shortcut = GetDlgItem(hwnd_, ShortcutFirst + static_cast<int>(Shortcut::Translation));
            SetFocus(shortcut ? shortcut : tab_);
        } else SetFocus(tab_);
        return 0;
    case translation_test_finished: finish_translation_test(wp); return 0;
    case recognition_test_finished: finish_recognition_test(wp); return 0;
    case translation_models_finished: finish_translation_model_fetch(); return 0;
    case choose_translation_service: {
        if (selected_tab_ != 3 || closing_) return 0;
        const auto selected = SendDlgItemMessageW(hwnd_, TranslationServiceId, CB_GETCURSEL, 0, 0);
        if (selected < 0 || static_cast<size_t>(selected) >= prefs_.translation_profiles.entries.size() ||
            static_cast<size_t>(selected) == selected_service_) return 0;
        selected_service_ = static_cast<size_t>(selected);
        build(false);
        if (const auto list = GetDlgItem(hwnd_, TranslationServiceListId)) SetFocus(list);
        return 0;
    }
    case WM_ACTIVATE: {
        const bool active = LOWORD(wp) != WA_INACTIVE && !HIWORD(wp);
        update_level(active);
        if (active && watermark_) SetWindowTextW(watermark_, prefs_.watermark.c_str());
        break;
    }
    case appearance_changed:
    case WM_SYSCOLORCHANGE:
    case WM_SETTINGCHANGE:
    case WM_DISPLAYCHANGE:
    case WM_THEMECHANGED:
        if (msg == WM_DISPLAYCHANGE || (msg == WM_SETTINGCHANGE && wp == SPI_SETWORKAREA)) {
            RECT current{};
            if (!IsIconic(hwnd_) && GetWindowRect(hwnd_, &current)) place_form(current);
        }
        refresh_appearance();
        break;
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) update_viewport();
        return 0;
    case WM_VSCROLL: case WM_HSCROLL:
        if (!lp) { scroll(msg == WM_HSCROLL ? SB_HORZ : SB_VERT, LOWORD(wp)); return 0; }
        break;
    case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
        if (scroll_wheel(msg, wp)) return 0;
        break;
    case WM_TIMER:
        if (wp == shortcut_commit_timer) {
            flush_pending_shortcut_commit();
            return 0;
        }
        break;
    case WM_DPICHANGED:
        change_dpi(HIWORD(wp), *reinterpret_cast<const RECT*>(lp));
        return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

HWND Settings::child(const wchar_t* type, const wchar_t* text, Rect area, DWORD style, int id, DWORD extended) {
    const Point origin{units(area.left), units(area.top) - (settings_header_item(id) ? 0 : units(page_inset))};
    const auto control = CreateWindowExW(extended, type, text, WS_CHILD | WS_VISIBLE | style,
                                          origin.x - offset_.x, origin.y - offset_.y, units(area.width()), units(area.height()),
                                          hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                          GetModuleHandleW(nullptr), nullptr);
    if (!control) return nullptr;
    SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
    if (id == Tabs || _wcsicmp(type, WC_COMBOBOXW) == 0 || _wcsicmp(type, HOTKEY_CLASSW) == 0 ||
        _wcsicmp(type, WC_EDITW) == 0 || _wcsicmp(type, UPDOWN_CLASSW) == 0)
        SetWindowSubclass(control, paint_control, 1, reinterpret_cast<DWORD_PTR>(this));
    if (_wcsicmp(type, WC_COMBOBOXW) == 0 || _wcsicmp(type, WC_EDITW) == 0)
        apply_dark_scrollbars(control, prefs_.appearance, prefs_.surface_style);
    if (_wcsicmp(type, WC_EDITW) == 0 && !(style & ES_CENTER))
        SendMessageW(control, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(units(5), units(3)));
    if (style & WS_TABSTOP) SetWindowSubclass(control, follow_focus, 1, reinterpret_cast<DWORD_PTR>(this));
    children_.push_back({control, origin});
    return control;
}

void Settings::label(const wchar_t* zh, const wchar_t* en, Rect area) {
    child(L"STATIC", prefs_.label(zh, en), area, SS_CENTERIMAGE);
}

void Settings::choice(int id, Rect area, std::initializer_list<const wchar_t*> names, int selected) {
    const auto control = child(WC_COMBOBOXW, L"", area, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, id);
    for (const auto name : names) SendMessageW(control, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name));
    SendMessageW(control, CB_SETCURSEL, static_cast<WPARAM>(selected), 0);
}

void Settings::check(int id, const wchar_t* zh, const wchar_t* en, Rect area, bool selected) {
    const auto control = child(L"BUTTON", prefs_.label(zh, en), area, BS_AUTOCHECKBOX | WS_TABSTOP, id);
    SendMessageW(control, BM_SETCHECK, selected ? BST_CHECKED : BST_UNCHECKED, 0);
}

void Settings::button(int id, const wchar_t* zh, const wchar_t* en, Rect area) {
    child(L"BUTTON", prefs_.label(zh, en), area, BS_PUSHBUTTON | WS_TABSTOP, id);
}

void Settings::capture_number(int id, int step_id, Rect area, const std::wstring& value, bool whole_number) {
    const Rect input{area.left, area.top, area.right - 18, area.bottom};
    const auto edit = child(L"EDIT", value.c_str(), input, WS_TABSTOP | ES_AUTOHSCROLL | (whole_number ? ES_NUMBER : 0),
                            id, WS_EX_CLIENTEDGE);
    SendMessageW(edit, EM_SETLIMITTEXT, whole_number ? 3 : 9, 0);
    const auto step = child(UPDOWN_CLASSW, L"", {input.right, area.top, area.right, area.bottom}, UDS_ARROWKEYS, step_id);
    SendMessageW(step, UDM_SETBUDDY, reinterpret_cast<WPARAM>(edit), 0);
    SendMessageW(step, UDM_SETRANGE32, static_cast<WPARAM>(-1), 1);
    SendMessageW(step, UDM_SETPOS32, 0, 0);
}

bool Settings::commit_capture_number(HWND field, int step) {
    if (!field || GetParent(field) != hwnd_ || building_) return false;
    const int id = GetDlgCtrlID(field);
    if (id != HistoryLimitId && id != NotificationDurationId) return false;
    const bool history = id == HistoryLimitId;
    auto& stored = history ? prefs_.capture_history_limit : prefs_.notification_tenths;
    wchar_t input[12]{}, *end{};
    GetWindowTextW(field, input, static_cast<int>(std::size(input)));
    const double parsed = history ? static_cast<double>(std::wcstol(input, &end, 10)) : std::wcstod(input, &end);
    const bool digits = end != input;
    while (std::iswspace(*end)) ++end;
    const int maximum = history ? static_cast<int>(CaptureHistory::maximum) : maximum_notification_tenths;
    auto value = stored;
    if (digits && !*end && std::isfinite(parsed))
        value = static_cast<int>(std::lround(std::clamp(history ? parsed : parsed * 10, 0.0, static_cast<double>(maximum))));
    const int increment = history || value < 50 || (value == 50 && step < 0) ? 5 : 10;
    value = std::clamp(value + step * increment, 0, maximum);
    if (value != stored) {
        const auto previous = std::exchange(stored, value);
        if (prefs_.save()) PostMessageW(host_, capture_behavior_changed, history ? TRUE : FALSE, 0);
        else {
            stored = previous;
            MessageBoxW(hwnd_, prefs_.label(L"无法保存此设置。", L"Couldn't save this setting."), L"WSnip", MB_OK | MB_ICONWARNING);
        }
    }
    const auto text = history ? std::to_wstring(stored) : duration_field_text(stored);
    if (std::wstring_view(input) != text) SetWindowTextW(field, text.c_str());
    return true;
}

void Settings::build(bool keep_draft) {
    building_ = true;
    if (selected_tab_ != 2) cancel_recognition_test();
    const bool keep_translation_draft = keep_draft && selected_tab_ == 3 && GetDlgItem(hwnd_, TranslationEndpoint);
    if (!keep_translation_draft) {
        pending_test_.reset();
        pending_models_.reset();
        draft_models_ = {};
        saved_models_ = {};
    }
    const auto& profiles = prefs_.translation_profiles;
    const bool saved_service = selected_service_ < profiles.entries.size();
    auto service = saved_service ? profiles.entries[selected_service_] : NamedTranslationProfile{};
    auto& profile = service.connection;
    wchar_t endpoint[translation_endpoint_limit + 1]{}, model[translation_model_limit + 1]{}, key[translation_key_limit + 1]{};
    if (keep_translation_draft) {
        wchar_t name[translation_name_limit + 1]{};
        GetDlgItemTextW(hwnd_, TranslationName, name, static_cast<int>(std::size(name)));
        GetDlgItemTextW(hwnd_, TranslationEndpoint, endpoint, static_cast<int>(std::size(endpoint)));
        GetDlgItemTextW(hwnd_, TranslationModel, model, static_cast<int>(std::size(model)));
        wchar_t region[translation_region_limit + 1]{}, app_id[translation_app_id_limit + 1]{};
        profile.protocol = chosen_translation_protocol(hwnd_);
        const auto region_id = profile.protocol == TranslationProtocol::Tencent ? TranslationTmtRegion : TranslationRegion;
        GetDlgItemTextW(hwnd_, region_id, region, static_cast<int>(std::size(region)));
        GetDlgItemTextW(hwnd_, TranslationAppId, app_id, static_cast<int>(std::size(app_id)));
        GetDlgItemTextW(hwnd_, TranslationKey, key, static_cast<int>(std::size(key)));
        profile.endpoint = endpoint;
        profile.model = model;
        profile.region = region;
        profile.app_id = app_id;
        if (profile.protocol == TranslationProtocol::Webhook) read_webhook_fields(hwnd_, profile);
        profile.enabled = IsDlgButtonChecked(hwnd_, TranslationEnabled) == BST_CHECKED;
        service.name = name;
    }
    release_header();
    for (auto it = children_.rbegin(); it != children_.rend(); ++it) DestroyWindow(it->window);
    children_.clear();
    service_rows_.clear();
    tab_ = folder_ = watermark_ = nullptr;
    if (font_) DeleteObject(font_);
    if (detail_font_) DeleteObject(detail_font_);
    font_ = CreateFontW(-units(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    detail_font_ = CreateFontW(-units(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    SetWindowTextW(hwnd_, prefs_.label(L"WSnip 设置", L"WSnip settings"));
    refresh_appearance();
    build_header();
    // Controls are siblings of the tab, ordered after it for dialog navigation.
    if (selected_tab_ == 0) {
        // Card 1: Appearance & basics (y=116..220)
        label(L"外观模式", L"Appearance", {36, 122, 186, 148});
        choice(AppearanceId, {190, 123, 376, 258}, {prefs_.label(L"跟随系统", L"System"), prefs_.label(L"明亮", L"Light"),
               prefs_.label(L"暗黑", L"Dark")}, static_cast<int>(prefs_.appearance));
        label(L"界面质感", L"Surface style", {400, 122, 536, 148});
        choice(SurfaceStyleId, {540, 123, 744, 258}, {prefs_.label(L"经典", L"Classic"), prefs_.label(L"磨砂", L"Frosted"),
               prefs_.label(L"晶透", L"Glass")}, static_cast<int>(prefs_.surface_style));
        label(L"界面语言", L"Language", {36, 156, 186, 182});
        choice(LanguageId, {190, 157, 376, 292}, {prefs_.label(L"跟随系统", L"System"), L"简体中文", L"English"}, static_cast<int>(prefs_.language));
        label(L"自动识别", L"Auto-detect", {400, 156, 536, 182});
        choice(SnapId, {540, 157, 744, 292}, {prefs_.label(L"关闭", L"Off"), prefs_.label(L"仅窗口", L"Windows only"),
               prefs_.label(L"窗口与控件", L"Windows & controls")}, static_cast<int>(prefs_.auto_snap_mode));
        check(ShowTrayIconId, L"在系统托盘中显示", L"Show in system tray", {36, 190, 266, 216}, prefs_.show_tray_icon);
        check(HintsId, L"显示快捷键提示", L"Show shortcut hints", {284, 190, 514, 216}, prefs_.hints);
        check(LaunchId, L"登录时启动", L"Start at sign-in", {540, 190, 744, 216}, launches_at_sign_in());

        // Card 2: Capture & saving (y=244..384)
        label(L"截图保存位置", L"Screenshot folder", {36, 250, 188, 276});
        folder_ = child(L"EDIT", prefs_.folder.c_str(), {190, 251, 578, 276}, ES_READONLY | ES_AUTOHSCROLL | WS_TABSTOP, FolderId, WS_EX_CLIENTEDGE);
        button(BrowseId, L"更改…", L"Change…", {586, 250, 666, 276});
        button(OpenFolderId, L"打开", L"Open", {672, 250, 744, 276});
        label(L"截图保存格式", L"Image format", {36, 285, 248, 311});
        const auto format = child(WC_COMBOBOXW, L"", {254, 286, 540, 450}, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, FormatId);
        const auto selected = effective_image_format(prefs_.format);
        for (const auto& item : image_export_formats()) {
            const auto index = SendMessageW(format, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item.name));
            if (index < 0) continue;
            SendMessageW(format, CB_SETITEMDATA, index, static_cast<LPARAM>(item.format));
            if (item.format == selected) SendMessageW(format, CB_SETCURSEL, index, 0);
        }
        button(FilenameTemplateId, L"文件名模板…", L"Filename template…", {552, 285, 744, 311});
        label(L"截取当前显示器后", L"After capturing the display", {36, 320, 248, 346});
        choice(FullscreenActionId, {254, 321, 540, 458}, {prefs_.label(L"仅复制", L"Copy only"), prefs_.label(L"仅保存", L"Save only"),
            prefs_.label(L"复制并保存", L"Copy and save")}, static_cast<int>(prefs_.fullscreen_action));
        check(ShelfIncludesRecentId, L"截图自动入暂存架", L"Auto-shelve shots", {552, 320, 744, 346}, prefs_.shelf_includes_recent);
        label(L"快捷水印", L"Watermark", {36, 355, 248, 381});
        watermark_ = child(L"EDIT", prefs_.watermark.c_str(), {254, 356, 540, 381}, ES_AUTOHSCROLL | WS_TABSTOP,
                           WatermarkId, WS_EX_CLIENTEDGE);
        SendMessageW(watermark_, EM_SETLIMITTEXT, watermark_text_limit, 0);
        button(PinGlowId, L"贴图光晕…", L"Pin glow…", {552, 355, 744, 381});

        // Card 3: Recording, shelf & history (y=408..548)
        label(L"延时截图倒计时", L"Capture delay", {36, 414, 188, 440});
        const auto delay = child(L"EDIT", std::to_wstring(prefs_.delay_seconds).c_str(), {190, 415, 254, 440},
                                 ES_NUMBER | WS_TABSTOP, DelayId, WS_EX_CLIENTEDGE);
        SendMessageW(delay, EM_SETLIMITTEXT, 2, 0);
        label(L"秒（1–60）", L"seconds (1–60)", {264, 414, 386, 440});
        label(L"顶部暂存架", L"Capture shelf", {400, 414, 536, 440});
        choice(ShelfTriggerId, {540, 415, 744, 545}, {prefs_.label(L"快捷键切换", L"Manual"),
            prefs_.label(L"悬停展开", L"Top-edge hover"), prefs_.label(L"常驻显示", L"Always shown")}, static_cast<int>(prefs_.shelf_trigger));
        check(SaveAt100PercentId, L"按 100% 缩放尺寸保存截图", L"Save at 100% display scale", {36, 449, 276, 475}, prefs_.save_at_100_percent);
        check(RecordingCursorId, L"录屏显示鼠标光标", L"Show cursor in recordings", {284, 449, 514, 475}, prefs_.recording_cursor);
        check(RecordingAudioTracksId, L"MP4 双音轨分轨", L"Separate MP4 audio tracks", {522, 449, 746, 475},
              prefs_.recording_audio_tracks == RecordingAudioTrackMode::SeparateTracks);
        label(L"右下角速览卡", L"Quick preview", {36, 484, 248, 510});
        choice(QuickPreviewId, {254, 485, 540, 615}, {prefs_.label(L"关闭", L"Off"),
            prefs_.label(L"保存、整屏与录屏", L"Saves, full screen and recordings"),
            prefs_.label(L"全部截图", L"All captures")}, static_cast<int>(prefs_.quick_preview));
        check(ClipboardPathsId, L"终端粘贴路径", L"Terminal paste paths", {552, 484, 744, 510}, prefs_.adaptive_image_clipboard);
        label(L"保留历史截图数量", L"Captures to keep", {36, 519, 200, 545});
        capture_number(HistoryLimitId, HistoryLimitStepId, {204, 520, 286, 545}, std::to_wstring(prefs_.capture_history_limit), true);
        label(L"0 清空", L"0 clears", {294, 519, 376, 545});
        label(L"通知停留时间", L"Notification duration", {396, 519, 554, 545});
        capture_number(NotificationDurationId, NotificationDurationStepId, {558, 520, 640, 545}, duration_field_text(prefs_.notification_tenths), false);
        label(L"秒（0 关闭）", L"s (0 off)", {648, 519, 746, 545});
    } else if (selected_tab_ == 1) {
        build_shortcuts();
    } else if (selected_tab_ == 2) {
        child(L"STATIC", prefs_.label(L"默认云引擎会自动上传当前图片。", L"Cloud defaults auto-upload images."),
              {268, 95, 752, 115}, SS_RIGHT | SS_CENTERIMAGE | SS_NOPREFIX, OcrCloudNotice);
        // Card 1: Text recognition (OCR) (y=116..294 when automatic, else 116..228)
        label(L"识字结果", L"OCR presentation", {36, 122, 248, 148});
        choice(OcrPresentationId, {254, 123, 540, 248}, {prefs_.label(L"自动", L"Automatic"),
            prefs_.label(L"静默直拷", L"Copy text directly"), prefs_.label(L"双栏对照", L"Side-by-side review")},
            static_cast<int>(prefs_.ocr_presentation));
        label(L"按住 Alt 临时切换", L"Hold Alt to switch", {552, 122, 744, 148});
        label(L"默认识字引擎", L"Default OCR engine", {36, 155, 248, 181});
        child(WC_COMBOBOXW, L"", {254, 156, 540, 340}, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, DefaultOcrEngine);
        load_recognition_engines(OcrMode::Text);
        button(CloudOcrSettings, L"云识字服务…", L"Cloud OCR services…", {552, 155, 744, 181});
        label(L"离线识字语言", L"Offline OCR language", {36, 188, 248, 214});
        choice(OcrLanguageId, {254, 189, 540, 315}, {prefs_.label(L"跟随 Windows", L"Follow Windows"),
            prefs_.label(L"简体中文", L"Chinese (Simplified)"), L"English"}, static_cast<int>(prefs_.ocr_language));
        button(TestOcr, L"测试识字", L"Test OCR", {552, 188, 744, 214});
        const bool automatic = prefs_.ocr_presentation == OcrPresentation::Automatic;
        if (automatic) build_ocr_rules(228);

        // Card 2: Formula (LaTeX)
        const int c2_top = automatic ? 319 : 253;
        build_formula_settings(c2_top + 6);

        // Card 3: Translation & selection bar
        const int c3_top = c2_top + 100;
        label(L"截图翻译展示方式", L"Screenshot translation", {36, c3_top + 6, 248, c3_top + 32});
        choice(ScreenshotTranslationReviewId, {254, c3_top + 7, 540, c3_top + 132},
            {prefs_.label(L"原位译文", L"In-place translation"), prefs_.label(L"双栏对照", L"Side-by-side review")},
            prefs_.screenshot_translation_review ? 1 : 0);
        label(L"按住 Alt 临时切换", L"Hold Alt to switch", {552, c3_top + 6, 744, c3_top + 32});
        label(L"快捷回填目标语言", L"Replace target language", {36, c3_top + 40, 216, c3_top + 66});
        const auto target = child(WC_COMBOBOXW, L"", {220, c3_top + 41, 466, c3_top + 231},
                                  CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, InputTranslationTarget);
        initialize_language_combo(target, prefs_.chinese(), LanguageMenu::InputTarget, prefs_.input_translation_target, prefs_.input_translation_style);
        label(L"译窗位置", L"Window position", {480, c3_top + 40, 594, c3_top + 66});
        choice(TranslateWindowPositionId, {598, c3_top + 41, 744, c3_top + 165},
               {prefs_.label(L"跟随光标", L"Follow cursor"), prefs_.label(L"固定位置", L"Fixed position")},
               static_cast<int>(prefs_.translate_window_position));
        label(L"朗读语音", L"Speech voice", {36, c3_top + 74, 130, c3_top + 100});
        const auto voice_combo = child(WC_COMBOBOXW, L"", {134, c3_top + 75, 360, c3_top + 240},
                                       CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, SpeechVoiceId);
        speech_voices_ = enumerate_speech_voices();
        SendMessageW(voice_combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(prefs_.label(L"自动（按语种）", L"Auto (by language)")));
        int selected_voice = 0;
        for (size_t i = 0; i < speech_voices_.size(); ++i) {
            SendMessageW(voice_combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(speech_voices_[i].c_str()));
            if (!prefs_.preferred_speech_voice.empty() &&
                _wcsicmp(speech_voices_[i].c_str(), prefs_.preferred_speech_voice.c_str()) == 0) {
                selected_voice = static_cast<int>(i + 1);
            }
        }
        SendMessageW(voice_combo, CB_SETCURSEL, static_cast<WPARAM>(selected_voice), 0);
        check(SelectionBubbleId, L"划词后显示动作条", L"Selection action bar",
              {374, c3_top + 74, 590, c3_top + 100}, prefs_.selection_bubble);
        button(CustomizeSelectionActionsId, L"自定义动作…", L"Customize…", {598, c3_top + 74, 744, c3_top + 100});
        const auto help = selection_bar_help(prefs_, shortcut_registrations_);
        child(L"STATIC", help.c_str(), {36, c3_top + 104, 590, c3_top + 130}, SS_CENTERIMAGE | SS_NOPREFIX, SelectionHelpId);
        button(SelectionShortcutId, L"划词快捷键…", L"Edit shortcut…", {598, c3_top + 104, 744, c3_top + 130});
        build_recognition_test_status();
    } else {
        build_translation_form(service, key);
    }
    SecureZeroMemory(key, sizeof(key));
    if (selected_tab_ == 0) {
        button(QuickTipsId, L"使用提示", L"Quick tips", {18, 568, 114, 598});
        button(ImportSettings, L"导入设置…", L"Import…", {122, 568, 234, 598});
        button(ExportSettings, L"导出设置…", L"Export…", {242, 568, 354, 598});
        button(DiagnosticSettings, L"诊断报告…", L"Diagnostics…", {362, 568, 498, 598});
    }
    button(CloseId, L"关闭", L"Close", {656, 568, 762, 598});
    building_ = false;
    RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_FRAME | RDW_UPDATENOW);
}

void Settings::paint(HDC print_dc) {
    const auto draw = [&](ID2D1RenderTarget& target) {
        const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
        const float scale = dpi_ / 96.0f;
        target.SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        target.Clear(theme.canvas_bg);
        Painter pen(target, graphics_);
        target.SetTransform(D2D1::Matrix3x2F::Translation(-static_cast<float>(offset_.x), -static_cast<float>(offset_.y)));
        pen.line({0, units(header_height)}, {units(form_width), units(header_height)}, theme.divider, 1.0f);
        target.SetTransform(D2D1::Matrix3x2F::Translation(-static_cast<float>(offset_.x),
                            -static_cast<float>(offset_.y + units(page_inset))));
        if (selected_tab_ == 0 || selected_tab_ == 1)
            pen.centered({units(502), units(568), units(650), units(598)}, prefs_.label(L"设置自动保存", L"Saves automatically"),
                         11.5f * scale, theme.ink_secondary, false);

        const auto section_heading = [&](int y_dip, const wchar_t* zh, const wchar_t* en) {
            pen.text({units(26), units(y_dip)}, prefs_.label(zh, en), 11.5f * scale, theme.ink_secondary, true);
        };
        const auto hairline = [&](int x1, int x2, int y_dip) {
            if (!theme.contrast) pen.line({units(x1), units(y_dip)}, {units(x2), units(y_dip)}, theme.divider, 1.0f);
        };

        // MSnip-aligned multi-card grouped surfaces & split view.
        if (selected_tab_ == 0) {
            section_heading(98, L"基础与外观", L"Appearance & basics");
            paint_surface_card(pen, {units(18), units(116), units(762), units(220)}, 11.0f * scale, theme, scale);
            hairline(34, 746, 152);
            hairline(34, 746, 186);

            section_heading(226, L"截图与保存", L"Capture & saving");
            paint_surface_card(pen, {units(18), units(244), units(762), units(384)}, 11.0f * scale, theme, scale);
            hairline(34, 746, 281);
            hairline(34, 746, 316);
            hairline(34, 746, 351);

            section_heading(390, L"录屏、暂存架与历史", L"Recording, shelf & history");
            paint_surface_card(pen, {units(18), units(408), units(762), units(548)}, 11.0f * scale, theme, scale);
            hairline(34, 746, 445);
            hairline(34, 746, 480);
            hairline(34, 746, 515);
        } else if (selected_tab_ == 1) {
            paint_surface_card(pen, {units(18), units(102), units(762), units(148)}, 11.0f * scale, theme, scale);
            paint_surface_card(pen, {units(18), units(160), units(762), units(548)}, 11.0f * scale, theme, scale);
            if (!canvas_shortcuts_page_ && !theme.contrast) {
                pen.line({units(390), units(174)}, {units(390), units(502)}, theme.divider, 1.0f);
                hairline(34, 376, 402);
                hairline(404, 746, 368);
                hairline(34, 746, 506);
            } else if (canvas_shortcuts_page_ && !theme.contrast) {
                pen.line({units(262), units(174)}, {units(262), units(502)}, theme.divider, 1.0f);
                pen.line({units(504), units(174)}, {units(504), units(502)}, theme.divider, 1.0f);
                hairline(34, 746, 506);
            }
        } else if (selected_tab_ == 2) {
            const bool automatic = prefs_.ocr_presentation == OcrPresentation::Automatic;
            const int c1_bot = automatic ? 294 : 228;
            const int c2_hdr = c1_bot + 8;
            const int c2_top = c2_hdr + 17;
            const int c2_bot = c2_top + 76;
            const int c3_hdr = c2_bot + 7;
            const int c3_top = c3_hdr + 17;
            const int c3_bot = c3_top + 134;

            section_heading(98, L"识字 (OCR)", L"Text recognition (OCR)");
            paint_surface_card(pen, {units(18), units(116), units(762), units(c1_bot)}, 11.0f * scale, theme, scale);
            hairline(34, 746, 151);
            hairline(34, 746, 184);
            if (automatic) hairline(34, 746, 222);

            section_heading(c2_hdr, L"公式 (LaTeX)", L"Formula (LaTeX)");
            paint_surface_card(pen, {units(18), units(c2_top), units(762), units(c2_bot)}, 11.0f * scale, theme, scale);
            hairline(34, 746, c2_top + 38);

            section_heading(c3_hdr, L"翻译与划词", L"Translation & selection bar");
            paint_surface_card(pen, {units(18), units(c3_top), units(762), units(c3_bot)}, 11.0f * scale, theme, scale);
            hairline(34, 746, c3_top + 36);
            hairline(34, 746, c3_top + 70);
        } else {
            // Split View: Left service list card + Right detail card + Bottom backup card.
            paint_surface_card(pen, {units(18), units(102), units(238), units(492)}, 11.0f * scale, theme, scale);
            pen.text({units(28), units(115)}, prefs_.label(L"服务列表", L"Services"), 12.0f * scale, theme.ink_secondary, true);
            hairline(26, 230, 141);
            hairline(26, 230, 450);

            paint_surface_card(pen, {units(248), units(102), units(762), units(492)}, 11.0f * scale, theme, scale);
            hairline(264, 746, 147);
            hairline(264, 746, 222);
            hairline(264, 746, 378);

            paint_surface_card(pen, {units(18), units(502), units(762), units(548)}, 11.0f * scale, theme, scale);
        }
        if (!theme.contrast) {
            pen.line({units(18), units(559)}, {units(762), units(559)}, theme.divider, 1.0f);
        }
    };
    PAINTSTRUCT state{};
    const auto dc = print_dc ? print_dc : BeginPaint(hwnd_, &state);
    if (!print_dc && surface_.open(graphics_, hwnd_, {}, false)) {
        auto& target = *surface_.target.Get();
        target.BeginDraw();
        draw(target);
        if (FAILED(target.EndDraw())) surface_.reset();
    } else {
        // The same page can be printed to a DC when no swap chain is available.
        UiControlPainter fallback;
        RECT bounds{};
        GetClientRect(hwnd_, &bounds);
        if (auto* target = fallback.begin(dc, bounds, graphics_.d2d.Get())) {
            draw(*target);
            fallback.end();
        }
    }
    if (!print_dc) EndPaint(hwnd_, &state);
}

void Settings::transfer_preferences(bool exporting) try {
    HRESULT picked{};
    const auto path = choose_preferences_file(hwnd_, prefs_, exporting, picked);
    if (picked == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return;
    const auto show = [&](const wchar_t* zh, const wchar_t* en, UINT icon) {
        MessageBoxW(hwnd_, prefs_.label(zh, en), L"WSnip", MB_OK | icon);
    };
    if (exporting) {
        if (!path.empty() && export_preferences_file(path, prefs_))
            show(L"设置已导出。", L"Settings exported.", MB_ICONINFORMATION);
        else show(L"无法写入设置文件。", L"Couldn't write the settings file.", MB_ICONWARNING);
        return;
    }
    auto draft = prefs_;
    if (path.empty() || !import_preferences_file(path, draft)) {
        show(L"无法读取此 WSnip 设置文件。", L"Couldn't read this WSnip settings file.", MB_ICONWARNING);
        return;
    }
    const auto previous_appearance = prefs_.appearance;
    const auto previous_surface = prefs_.surface_style;
    const auto previous_tray = prefs_.show_tray_icon;
    const auto result = apply_settings_(std::move(draft));
    switch (result.outcome) {
    case ApplyPreferences::Saved:
        if (prefs_.appearance != previous_appearance || prefs_.surface_style != previous_surface) PostMessageW(host_, appearance_changed, 0, 0);
        if (prefs_.show_tray_icon != previous_tray) PostMessageW(host_, tray_icon_preference_changed, 0, 0);
        PostMessageW(host_, capture_behavior_changed, TRUE, 0);
        PostMessageW(host_, selection_bubble_preference_changed, 0, 0);
        PostMessageW(host_, clipboard_preference_changed, 0, 0);
        PostMessageW(host_, shelf_trigger_changed, 0, 0);
        PostMessageW(host_, pin_glow_preference_changed, 0, 0);
        PostMessageW(hwnd_, WM_APP + 41, 0, 0);
        show(L"已导入并应用设置。", L"Settings imported and applied.", MB_ICONINFORMATION);
        return;
    case ApplyPreferences::ShortcutConflict:
        show(L"导入失败。文件中的快捷键已被占用。", L"Import failed because a shortcut is in use.", MB_ICONWARNING);
        return;
    case ApplyPreferences::SaveFailed:
        show(L"无法保存导入的设置。", L"Couldn't save the imported settings.", MB_ICONWARNING);
        return;
    case ApplyPreferences::ShortcutRestoreFailed:
        show(L"导入失败，部分原快捷键现已被占用。请核对快捷键设置。",
             L"Import failed. Some previous shortcuts are now in use. Check your shortcut settings.", MB_ICONWARNING);
        return;
    }
} catch (...) {
    MessageBoxW(hwnd_, prefs_.label(L"无法读写设置文件。", L"Couldn't access the settings file."), L"WSnip", MB_OK | MB_ICONWARNING);
}

void Settings::command(int id, WORD notice, HWND control) {
    if (id == IDCANCEL || (id == CloseId && notice == BN_CLICKED)) { close(); return; }
    if (notice == BN_CLICKED && header_command(id)) return;
    if (notice == EN_KILLFOCUS && commit_capture_number(control)) return;
    if (selected_tab_ == 1 && shortcut_command(id, notice)) return;
    if (notice == BN_CLICKED && (id == TestOcr || id == TestFormula)) {
        start_recognition_test(id == TestFormula ? OcrMode::Formula : OcrMode::Text);
        return;
    }
    if (notice == BN_CLICKED && (id == SimpleTexSettings || id == MathpixSettings)) {
        cancel_recognition_test();
        edit_formula_credentials(hwnd_, prefs_, id == SimpleTexSettings ? FormulaService::SimpleTex : FormulaService::Mathpix);
        load_recognition_engines(OcrMode::Formula);
        return;
    }
    if (notice == BN_CLICKED && (id == ImportSettings || id == ExportSettings)) {
        transfer_preferences(id == ExportSettings);
        return;
    }
    if (notice == BN_CLICKED && id == QuickTipsId) {
        prefs_.has_seen_quick_tips = true;
        prefs_.save();
        show_quick_tips(hwnd_, prefs_);
        return;
    }
    if (notice == BN_CLICKED && id == PinGlowId) {
        if (const auto percent = choose_pin_glow(hwnd_, prefs_)) {
            const auto previous = std::exchange(prefs_.pin_glow_percent, *percent);
            if (previous == *percent || prefs_.save()) PostMessageW(host_, pin_glow_preference_changed, 0, 0);
            else {
                prefs_.pin_glow_percent = previous;
                MessageBoxW(hwnd_, prefs_.label(L"无法保存贴图光晕。", L"Couldn't save pin glow."), L"WSnip", MB_OK | MB_ICONWARNING);
            }
        }
        return;
    }
    if (notice == BN_CLICKED && id == DiagnosticSettings) {
        try { show_diagnostic_report(hwnd_, prefs_, diagnostic_log_directory()); }
        catch (...) {
            MessageBoxW(hwnd_, prefs_.label(L"无法生成诊断报告。", L"Couldn't generate the diagnostic report."), L"WSnip", MB_OK | MB_ICONWARNING);
        }
        return;
    }
    if (notice == BN_CLICKED && id == CloudOcrSettings) {
        cancel_recognition_test();
        choose_ocr_service_settings(hwnd_, control, prefs_);
        load_recognition_engines(OcrMode::Text);
        return;
    }
    if (recognition_option_command(id, notice, control) || ocr_rule_command(id, notice, control) ||
        model_settings_command(id, notice)) return;
    if (id == InputTranslationTarget && (notice == CBN_SELCHANGE || notice == CBN_SELENDOK)) {
        if (!accept_language_notification(control, notice)) return;
        const auto selected = language_choice(control);
        if (selected >= 0 && selected <= reverse_last_translation_target) {
            prefs_.input_translation_target = static_cast<int>(selected);
            prefs_.input_translation_style = selected == reverse_last_translation_target ? std::wstring{} : std::wstring(language_style(control));
            prefs_.save();
        }
        return;
    }
    if (id == TranslationServiceListId && notice == LBN_SELCHANGE) {
        const auto chosen = SendMessageW(control, LB_GETCURSEL, 0, 0);
        if (chosen >= 0) {
            SendDlgItemMessageW(hwnd_, TranslationServiceId, CB_SETCURSEL, static_cast<WPARAM>(chosen), 0);
            cancel_translation_test();
            PostMessageW(hwnd_, choose_translation_service, 0, 0);
        }
        return;
    }
    if (id == TranslationServiceId && notice == CBN_SELCHANGE) {
        cancel_translation_test();
        PostMessageW(hwnd_, choose_translation_service, 0, 0);
        return;
    }
    if (notice == CBN_SELCHANGE) {
        const auto selection = static_cast<int>(SendMessageW(control, CB_GETCURSEL, 0, 0));
        if (selection < 0) return;
        if (id == AppearanceId) {
            if (!apply_appearance(host_, prefs_, static_cast<Appearance>(selection))) {
                refresh_appearance();
                MessageBoxW(hwnd_, prefs_.label(L"无法保存外观。", L"Couldn't save the appearance."), L"WSnip", MB_OK | MB_ICONWARNING);
            }
            return;
        } else if (id == SurfaceStyleId) {
            if (selection <= static_cast<int>(SurfaceStyle::Glass)) {
                prefs_.surface_style = static_cast<SurfaceStyle>(selection);
                prefs_.save();
                refresh_appearance();
                PostMessageW(host_, appearance_changed, 0, 0);
            }
            return;
        } else if (id == SnapId) {
            if (selection <= static_cast<int>(AutoSnapMode::WindowsAndControls))
                prefs_.auto_snap_mode = static_cast<AutoSnapMode>(selection);
        } else if (id == TranslateWindowPositionId) {
            if (selection <= static_cast<int>(TranslateWindowPosition::FixedPosition))
                prefs_.translate_window_position = static_cast<TranslateWindowPosition>(selection);
        } else if (id == LanguageId) {
            prefs_.language = static_cast<Language>(selection);
            PostMessageW(hwnd_, WM_APP + 41, 0, 0);
        } else if (id == FormatId) {
            const auto format = SendMessageW(control, CB_GETITEMDATA, static_cast<WPARAM>(selection), 0);
            if (format < 0 || format > static_cast<LPARAM>(ImageFormat::AVIF)) return;
            prefs_.format = static_cast<ImageFormat>(format);
        }
        else if (id == FullscreenActionId) prefs_.fullscreen_action = static_cast<FullscreenAction>(selection);
        else if (id == QuickPreviewId) prefs_.quick_preview = static_cast<QuickPreviewMode>(selection);
        else if (id == ScreenshotTranslationReviewId) prefs_.screenshot_translation_review = selection == 1;
        else if (id == ShelfTriggerId) {
            prefs_.shelf_trigger = static_cast<ShelfTrigger>(selection);
            PostMessageW(host_, shelf_trigger_changed, 0, 0);
        }
        else if (id == OcrPresentationId) {
            prefs_.ocr_presentation = static_cast<OcrPresentation>(selection);
            PostMessageW(hwnd_, WM_APP + 41, 0, 0);
        }
        else if (id == OcrLanguageId) {
            const auto language = static_cast<OcrLanguage>(selection);
            if (prefs_.ocr_language != language) cancel_recognition_test();
            prefs_.ocr_language = language;
        } else if (id == SpeechVoiceId) {
            if (selection == 0) prefs_.preferred_speech_voice.clear();
            else if (selection > 0 && static_cast<size_t>(selection - 1) < speech_voices_.size())
                prefs_.preferred_speech_voice = speech_voices_[static_cast<size_t>(selection - 1)];
            else return;
        }
        else return;
    } else if (notice == BN_CLICKED) {
        if (id == SelectionBubbleId) {
            prefs_.selection_bubble = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
            PostMessageW(host_, selection_bubble_preference_changed, 0, 0);
        } else if (id == CustomizeSelectionActionsId) {
            if (edit_selection_actions(hwnd_, prefs_)) prefs_.save();
            return;
        } else if (id == SelectionShortcutId && selected_tab_ == 2) {
            cancel_recognition_test();
            selected_tab_ = 1;
            canvas_shortcuts_page_ = false;
            PostMessageW(hwnd_, WM_APP + 41, SelectionShortcutId, 0);
            return;
        } else if (id == ClipboardPathsId) {
            prefs_.adaptive_image_clipboard = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
            PostMessageW(host_, clipboard_preference_changed, 0, 0);
        } else if (id == ShowTrayIconId) {
            prefs_.show_tray_icon = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
            PostMessageW(host_, tray_icon_preference_changed, 0, 0);
        } else if (id == ShelfIncludesRecentId) {
            prefs_.shelf_includes_recent = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
            PostMessageW(host_, shelf_trigger_changed, 0, 0);
        } else if (id == HintsId || id == LaunchId || id == RecordingCursorId || id == SaveAt100PercentId || id == RecordingAudioTracksId) {
            const bool checked = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
            if (id == HintsId) prefs_.hints = checked;
            if (id == RecordingCursorId) prefs_.recording_cursor = checked;
            if (id == RecordingAudioTracksId)
                prefs_.recording_audio_tracks = checked ? RecordingAudioTrackMode::SeparateTracks : RecordingAudioTrackMode::Mixed;
            if (id == SaveAt100PercentId) prefs_.save_at_100_percent = checked;
            if (id == LaunchId && !set_launch_at_sign_in(checked)) {
                SendMessageW(control, BM_SETCHECK, checked ? BST_UNCHECKED : BST_CHECKED, 0);
                MessageBoxW(hwnd_, prefs_.label(L"无法更改登录启动设置。", L"Couldn't change the sign-in setting."), L"WSnip", MB_OK | MB_ICONWARNING);
            }
        } else if (id == FilenameTemplateId) {
            if (!edit_filename_template(hwnd_, prefs_)) return;
            PostMessageW(host_, clipboard_preference_changed, 0, 0);
        } else if (id == BrowseId) {
            auto path = choose_folder(hwnd_, prefs_.folder, prefs_.chinese());
            if (path.empty()) return;
            prefs_.folder = std::move(path);
            SetWindowTextW(folder_, prefs_.folder.c_str());
        } else if (id == OpenFolderId) {
            std::error_code error;
            std::filesystem::create_directories(prefs_.folder, error);
            if (!error) ShellExecuteW(hwnd_, L"open", prefs_.folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return;
        } else return;
    } else if (notice == EN_KILLFOCUS && id == DelayId) {
        wchar_t input[4]{};
        GetWindowTextW(control, input, static_cast<int>(std::size(input)));
        if (*input) prefs_.delay_seconds = std::clamp(_wtoi(input), 1, 60);
        SetWindowTextW(control, std::to_wstring(prefs_.delay_seconds).c_str());
    } else if (notice == EN_KILLFOCUS && id == WatermarkId) {
        wchar_t input[121]{};
        GetWindowTextW(control, input, static_cast<int>(std::size(input)));
        prefs_.watermark = *input ? input : L"WSnip";
        SetWindowTextW(control, prefs_.watermark.c_str());
    } else return;
    prefs_.save();
}

bool Settings::route(MSG& message) {
    if (!hwnd_ || (message.hwnd != hwnd_ && !IsChild(hwnd_, message.hwnd))) return false;
    if ((message.message == WM_MOUSEWHEEL || message.message == WM_MOUSEHWHEEL) && (extent_.x || extent_.y)) {
        // Keep an open list interactive. Otherwise the wheel scrolls the form without changing a preference.
        for (auto field = message.hwnd; field && field != hwnd_; field = GetParent(field)) {
            wchar_t name[32]{};
            GetClassNameW(field, name, static_cast<int>(std::size(name)));
            if (_wcsicmp(name, WC_COMBOBOXW) == 0 && SendMessageW(field, CB_GETDROPPEDSTATE, 0, 0)) return false;
        }
        if (scroll_wheel(message.message, message.wParam)) return true;
    }
    if (message.message == WM_KEYDOWN && (message.wParam == VK_ESCAPE || message.wParam == VK_RETURN)) {
        for (auto control = message.hwnd; control && control != hwnd_; control = GetParent(control)) {
            wchar_t type[16]{};
            GetClassNameW(control, type, static_cast<int>(std::size(type)));
            if (_wcsicmp(type, WC_COMBOBOXW) != 0) continue;
            if (SendMessageW(control, CB_GETDROPPEDSTATE, 0, 0)) return false; // Let the combo accept or cancel the selection.
            break;
        }
        if (message.wParam == VK_ESCAPE) {
            SendMessageW(hwnd_, WM_CLOSE, 0, 0);
            return true;
        }
        if (message.wParam == VK_RETURN && (commit_capture_number(message.hwnd) || commit_ocr_limit(message.hwnd))) return true;
    }
    return IsDialogMessageW(hwnd_, &message) != FALSE;
}

void Settings::close() {
    if (closing_) return;
    closing_ = true;
    pending_recognition_test_.reset();
    pending_test_.reset();
    pending_models_.reset();
    speech_voices_.clear();
    if (hwnd_) {
        SetFocus(hwnd_);
        ShowWindow(hwnd_, SW_HIDE);
        PostMessageW(host_, settings_closed, 0, reinterpret_cast<LPARAM>(hwnd_));
    }
}

} // namespace wsnip::win
