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

} // namespace

std::wstring Settings::duration_field_text(int tenths) {
    auto text = std::to_wstring(tenths / 10);
    if (tenths % 10) text += L"." + std::to_wstring(tenths % 10);
    return text;
}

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
    if (label_font_) DeleteObject(label_font_);
}

int Settings::units(int value) const { return dip(value, dpi_); }

void Settings::refresh_selection_bubble() {
    if (hwnd_ && selected_tab_ == 0) refresh_integrations();
    if (hwnd_ && selected_tab_ == 2 && !building_) refresh_selection_options();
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
    hide_selection_help();
    const auto was_contrast = colors_.contrast;
    colors_ = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    colors_.bar_bg = colors_.opaque_bar();
    apply_window_chrome(hwnd_, prefs_.appearance, prefs_.surface_style, SurfaceRole::Window);
    apply_dark_scrollbars(hwnd_, colors_);
    for (const auto& entry : children_) {
        if (entry.themed_scrollbars) apply_dark_scrollbars(entry.window, colors_);
        if (entry.column == Column::NumberEdit && was_contrast != colors_.contrast) {
            const auto style = GetWindowLongPtrW(entry.window, GWL_EXSTYLE);
            constexpr LONG_PTR edge = WS_EX_CLIENTEDGE;
            SetWindowLongPtrW(entry.window, GWL_EXSTYLE, colors_.contrast ? style | edge : style & ~edge);
            SetWindowPos(entry.window, nullptr, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER | SWP_FRAMECHANGED);
        }
    }
    if (const auto choice = GetDlgItem(hwnd_, AppearanceId); choice &&
        SendMessageW(choice, CB_GETCURSEL, 0, 0) != static_cast<LRESULT>(prefs_.appearance))
        SendMessageW(choice, CB_SETCURSEL, static_cast<WPARAM>(prefs_.appearance), 0);
    if (const auto surface = GetDlgItem(hwnd_, SurfaceStyleId); surface &&
        SendMessageW(surface, CB_GETCURSEL, 0, 0) != static_cast<LRESULT>(prefs_.surface_style))
        SendMessageW(surface, CB_SETCURSEL, static_cast<WPARAM>(prefs_.surface_style), 0);
    refresh_header();
    // Contrast mode switches the header to two rows at a different width.
    // Move the existing controls so a pending edit keeps its text and selection.
    if (was_contrast != colors_.contrast && tab_) {
        update_viewport();
        if (const auto focused = GetFocus(); IsChild(hwnd_, focused)) reveal(focused);
    }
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
        if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
        else if (!IsWindowVisible(hwnd_)) ShowWindow(hwnd_, SW_SHOW);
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
    hwnd_ = CreateWindowExW(0, settings_class, prefs_.label(L"WSnip 设置", L"WSnip settings"), integrated_frame,
                            frame.left, frame.top, frame.width(), frame.height(), nullptr, nullptr, cls.hInstance, this);
    if (!hwnd_) return false;
    scrollbar_ = CreateWindowExW(0, WC_SCROLLBARW, L"", WS_CHILD | WS_CLIPSIBLINGS | SBS_VERT, 0, 0, 1, 1, hwnd_,
                                 reinterpret_cast<HMENU>(PageScrollbarId), cls.hInstance, nullptr);
    if (scrollbar_) SetWindowSubclass(scrollbar_, paint_scrollbar, 1, reinterpret_cast<DWORD_PTR>(this));
    refresh_appearance();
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
    case WM_NCCALCSIZE: return integrated_client(hwnd_, wp, lp);
    case WM_NCHITTEST: return integrated_hit_test(hwnd_, lp, body_view().top, dpi_);
    case WM_GETMINMAXINFO: {
        auto& info = *reinterpret_cast<MINMAXINFO*>(lp);
        const auto work = work_area(screen_cursor());
        info.ptMinTrackSize = {std::min(units(500), work.width()), std::min(units(290), work.height())};
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) != SelectionHelpId) hide_selection_help();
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
        if (!active) {
            hide_selection_help();
            reveal_translation_key(false);
        }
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
    case WM_MOVE: case WM_CANCELMODE:
        hide_selection_help();
        break;
    case WM_SIZE:
        hide_selection_help();
        if (wp != SIZE_MINIMIZED && !building_ && !updating_viewport_) {
            update_viewport();
            // A resize may move the focused service editor below the list.
            auto field = GetFocus();
            if (field && IsChild(hwnd_, field)) {
                while (GetParent(field) != hwnd_) field = GetParent(field);
                if (!settings_header_item(GetDlgCtrlID(field))) reveal(field);
            }
        }
        return 0;
    case WM_VSCROLL: case WM_HSCROLL:
        if (!lp || reinterpret_cast<HWND>(lp) == scrollbar_) {
            scroll(msg == WM_HSCROLL ? SB_HORZ : SB_VERT, LOWORD(wp));
            return 0;
        }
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
    const auto initial = settings_header_item(id)
        ? Rect{units(area.left), units(area.top), units(area.right), units(area.bottom)}
        : position(area, column_);
    // Win32 otherwise permits a sibling to paint outside its own window region.
    // This matters where a scrolling row meets the fixed header or footer.
    const auto control = CreateWindowExW(extended, type, text, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | style,
                                          initial.left, initial.top, initial.width(), initial.height(),
                                          hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                          GetModuleHandleW(nullptr), nullptr);
    if (!control) return nullptr;
    const bool detail = id == FormDetailId || id == TranslationServiceSubtitle || id == OcrCloudNotice || id == FolderId || id == ShortcutHelpId ||
                        id == CanvasShortcutStatus || id == TranslationPrivacy || id == RecognitionTestStatus ||
                        id == SelectionActionsSummaryId;
    const bool label = _wcsicmp(type, WC_STATICW) == 0 && (selected_tab_ != 3 || (style & SS_CENTERIMAGE));
    SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(detail ? detail_font_ : label ? label_font_ : font_), FALSE);
    const bool toggle = _wcsicmp(type, WC_BUTTONW) == 0 && !settings_header_item(id) &&
                        ((style & BS_TYPEMASK) == BS_AUTOCHECKBOX || (style & BS_TYPEMASK) == BS_RADIOBUTTON);
    if (id == Tabs || toggle || _wcsicmp(type, WC_COMBOBOXW) == 0 || _wcsicmp(type, HOTKEY_CLASSW) == 0 ||
        _wcsicmp(type, WC_EDITW) == 0)
        SetWindowSubclass(control, paint_control, 1, reinterpret_cast<DWORD_PTR>(this));
    // Combo boxes keep their scrollbar on a separate popup, even when WS_VSCROLL is absent.
    const bool themed_scrollbars = _wcsicmp(type, WC_COMBOBOXW) == 0 || _wcsicmp(type, WC_EDITW) == 0 ||
                                  _wcsicmp(type, WC_LISTBOXW) == 0;
    if (themed_scrollbars) apply_dark_scrollbars(control, colors_);
    if (_wcsicmp(type, WC_EDITW) == 0 && !(style & ES_CENTER))
        SendMessageW(control, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(units(5), units(3)));
    if (style & WS_TABSTOP) SetWindowSubclass(control, follow_focus, 1, reinterpret_cast<DWORD_PTR>(this));
    int field_height = 0;
    if (_wcsicmp(type, WC_COMBOBOXW) == 0) {
        RECT rect{};
        GetWindowRect(control, &rect);
        const int item = static_cast<int>(SendMessageW(control, CB_GETITEMHEIGHT, static_cast<WPARAM>(-1), 0));
        const int chrome = static_cast<int>(rect.bottom - rect.top) - item;
        if (item > 0 && chrome >= 0 && chrome < units(14))
            SendMessageW(control, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), units(28) - chrome);
        GetWindowRect(control, &rect);
        field_height = static_cast<int>(rect.bottom - rect.top);
    }
    children_.push_back({control, area, column_, themed_scrollbars, field_height});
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

bool Settings::commit_capture_number(HWND field, int step) {
    if (!field || GetParent(field) != hwnd_ || building_) return false;
    const int id = GetDlgCtrlID(field);
    const bool delay = id == DelayId;
    const bool history = id == HistoryLimitId;
    const bool duration = id == NotificationDurationId;
    if (!delay && !history && !duration) return false;
    auto& stored = delay ? prefs_.delay_seconds : history ? prefs_.capture_history_limit : prefs_.notification_tenths;
    wchar_t input[12]{}, *end{};
    GetWindowTextW(field, input, static_cast<int>(std::size(input)));
    const double parsed = duration ? std::wcstod(input, &end) : static_cast<double>(std::wcstol(input, &end, 10));
    const bool digits = end != input;
    while (std::iswspace(*end)) ++end;
    const int minimum = delay ? 1 : 0;
    const int maximum = delay ? 60 : history ? static_cast<int>(CaptureHistory::maximum) : maximum_notification_tenths;
    auto value = stored;
    if (digits && !*end && std::isfinite(parsed))
        value = static_cast<int>(std::lround(std::clamp(duration ? parsed * 10 : parsed,
                                                       static_cast<double>(minimum), static_cast<double>(maximum))));
    const bool whole_second = duration && (value > 50 || (value == 50 && step >= 0));
    const int increment = delay ? 1 : whole_second ? 10 : 5;
    value = std::clamp(value + step * increment, minimum, maximum);
    bool failed = false;
    if (value != stored) {
        const auto previous = std::exchange(stored, value);
        if (!prefs_.save()) {
            stored = previous;
            failed = true;
        } else if (!delay) PostMessageW(host_, capture_behavior_changed, history ? TRUE : FALSE, 0);
    }
    const auto text = duration ? duration_field_text(stored) : std::to_wstring(stored);
    if (std::wstring_view(input) != text) SetWindowTextW(field, text.c_str());
    // Showing the warning can move focus and synchronously trigger another commit.
    if (failed) MessageBoxW(hwnd_, prefs_.label(L"无法保存此设置。", L"Couldn't save this setting."), L"WSnip", MB_OK | MB_ICONWARNING);
    return true;
}

bool Settings::commit_watermark(HWND field) {
    if (!field || field != watermark_ || building_) return false;
    wchar_t input[watermark_text_limit + 1]{};
    GetWindowTextW(field, input, static_cast<int>(std::size(input)));
    const auto value = *input ? input : L"WSnip";
    bool failed = false;
    if (prefs_.watermark != value) {
        auto previous = std::exchange(prefs_.watermark, value);
        if (!prefs_.save()) {
            prefs_.watermark = std::move(previous);
            failed = true;
        }
    }
    if (prefs_.watermark != input) SetWindowTextW(field, prefs_.watermark.c_str());
    if (failed) MessageBoxW(hwnd_, prefs_.label(L"无法保存此设置。", L"Couldn't save this setting."), L"WSnip", MB_OK | MB_ICONWARNING);
    return true;
}

void Settings::build(bool keep_draft, const NamedTranslationProfile* fresh_service) {
    building_ = true;
    if (selected_tab_ != 2) cancel_recognition_test();
    const bool keep_translation_draft = keep_draft && selected_tab_ == 3 && GetDlgItem(hwnd_, TranslationEndpoint);
    if (!keep_translation_draft) {
        model_details_ = selected_tab_ == 3 && selected_service_ >= prefs_.translation_profiles.entries.size();
        pending_test_.reset();
        pending_models_.reset();
        draft_models_ = {};
        saved_models_ = {};
    }
    const auto& profiles = prefs_.translation_profiles;
    selected_service_ = std::min(selected_service_, profiles.entries.size());
    const bool saved_service = selected_service_ < profiles.entries.size();
    auto service = saved_service ? profiles.entries[selected_service_] :
                   fresh_service ? *fresh_service : NamedTranslationProfile{};
    auto& profile = service.connection;
    wchar_t endpoint[translation_endpoint_limit + 1]{}, model[translation_model_limit + 1]{};
    wchar_t key[translation_key_limit + 2]{}, headers[translation_key_limit + 2]{};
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
        if (translation_uses_model(profile.protocol))
            GetDlgItemTextW(hwnd_, ModelHeaders, headers, static_cast<int>(std::size(headers)));
        profile.endpoint = endpoint;
        profile.model = model;
        profile.region = region;
        profile.app_id = app_id;
        if (profile.protocol == TranslationProtocol::Webhook) read_webhook_fields(hwnd_, profile);
        profile.enabled = IsDlgButtonChecked(hwnd_, TranslationEnabled) == BST_CHECKED;
        service.name = name;
    }
    // Replacing visible native controls can repaint the entire page for each child.
    // WM_SETREDRAW(TRUE) makes a hidden window visible, so skip it on first construction.
    struct PageRedraw {
        HWND window;
        bool visible;
        ~PageRedraw() {
            if (!visible) return;
            SendMessageW(window, WM_SETREDRAW, TRUE, 0);
            RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME | RDW_UPDATENOW);
        }
    } redraw{hwnd_, IsWindowVisible(hwnd_) != FALSE};
    if (redraw.visible) SendMessageW(hwnd_, WM_SETREDRAW, FALSE, 0);
    release_header();
    for (auto it = children_.rbegin(); it != children_.rend(); ++it) DestroyWindow(it->window);
    children_.clear();
    sections_.clear();
    page_height_ = 0;
    column_ = Column::Body;
    if (built_tab_ != selected_tab_ || (selected_tab_ == 1 && built_canvas_ != canvas_shortcuts_page_)) offset_ = {};
    built_tab_ = selected_tab_;
    built_canvas_ = canvas_shortcuts_page_;
    service_rows_.clear();
    tab_ = folder_ = watermark_ = nullptr;
    if (font_) DeleteObject(font_);
    if (detail_font_) DeleteObject(detail_font_);
    if (label_font_) DeleteObject(label_font_);
    const auto family = ui_font_family(prefs_.chinese());
    label_font_ = CreateFontW(-units(13), 0, 0, 0, prefs_.chinese() ? FW_BOLD : FW_SEMIBOLD,
                              FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, 0, prefs_.chinese() ? family : L"Segoe UI Semibold");
    font_ = CreateFontW(-units(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, family);
    detail_font_ = CreateFontW(-units(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, family);
    SetWindowTextW(hwnd_, prefs_.label(L"WSnip 设置", L"WSnip settings"));
    build_header();
    switch (selected_tab_) {
    case 0: build_general(); break;
    case 1: build_shortcuts(); break;
    case 2: build_recognition(); break;
    default: build_translation_form(service, key, headers); break;
    }
    SecureZeroMemory(key, sizeof(key));
    SecureZeroMemory(headers, sizeof(headers));
    build_footer();
    building_ = false;
    update_viewport();
}

void Settings::paint(HDC print_dc) {
    PAINTSTRUCT state{};
    const auto dc = print_dc ? print_dc : BeginPaint(hwnd_, &state);
    const auto previous = surface_.target ? surface_.target->GetPixelSize() : D2D1::SizeU();
    if (!print_dc && surface_.open(graphics_, hwnd_, {}, false)) {
        auto& target = *surface_.target.Get();
        const auto size = target.GetPixelSize();
        // WindowSurface retains the back buffer until a resize or target loss.
        const bool partial = previous.width == size.width && previous.height == size.height;
        target.BeginDraw();
        if (partial) target.PushAxisAlignedClip(box(rect(state.rcPaint)), D2D1_ANTIALIAS_MODE_ALIASED);
        draw_page(target);
        if (partial) target.PopAxisAlignedClip();
        if (FAILED(target.EndDraw())) surface_.reset();
    } else {
        // The same page can be printed to a DC when no swap chain is available.
        UiControlPainter fallback;
        RECT bounds{};
        GetClientRect(hwnd_, &bounds);
        if (auto* target = fallback.begin(dc, bounds, graphics_.d2d.Get())) {
            draw_page(*target);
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
    if (const auto* number = capture_number_for(id); number && id != number->edit) {
        const auto edit = GetDlgItem(hwnd_, number->edit);
        if (id == number->unit && notice == STN_CLICKED) SetFocus(edit);
        else if (notice == BN_CLICKED) commit_capture_number(edit, number->step(id));
        return;
    }
    if (notice == BN_CLICKED && (id == HotkeyStatusId || id == SelectionStatusId || id == ServiceSettingsId)) {
        const int next = id == HotkeyStatusId ? 1 : id == SelectionStatusId ? 2 : 3;
        if (next == 1) canvas_shortcuts_page_ = false;
        open(next, above_results_);
        if (id == SelectionStatusId) SetFocus(GetDlgItem(hwnd_, SelectionBubbleId));
        return;
    }
    if (id == SelectionHelpId && notice == BN_CLICKED) {
        show_selection_help(true);
        return;
    }
    if (id == DefaultTargetId && (notice == CBN_SELCHANGE || notice == CBN_SELENDOK)) {
        if (accept_language_notification(control, notice) &&
            !prefs_.remember_translation_target(language_choice(control), std::wstring(language_style(control))))
            set_language_choice(control, prefs_.translation_target_choice(), prefs_.translation_style);
        return;
    }
    if (notice == EN_KILLFOCUS && (commit_capture_number(control) || commit_watermark(control))) return;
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
        } else if (id == CaptureToolId) {
            const auto code = static_cast<int>(SendMessageW(control, CB_GETITEMDATA, selection, 0));
            if (!capture_tool_choice(code)) return;
            prefs_.capture_tool_id = code;
        } else if (id == GifRecordingPresetId || id == Mp4QualityId || id == Mp4RateId) {
            if (selection > 2) return;
            const auto update = [&](auto& field, auto next) {
                if (field == next) return;
                const auto previous = std::exchange(field, next);
                if (prefs_.save()) return;
                field = previous;
                SendMessageW(control, CB_SETCURSEL, static_cast<WPARAM>(previous), 0);
                MessageBoxW(hwnd_, prefs_.label(L"无法保存录屏参数。", L"Couldn't save recording settings."),
                            L"WSnip", MB_OK | MB_ICONWARNING);
            };
            auto& defaults = prefs_.recording_defaults;
            if (id == GifRecordingPresetId) update(defaults.gif, static_cast<GifRecordingPreset>(selection));
            else if (id == Mp4QualityId) update(defaults.mp4, static_cast<RecordingQuality>(selection));
            else update(defaults.rate, static_cast<RecordingFrameRate>(selection));
            return;
        } else if (id == TranslateWindowPositionId) {
            if (selection <= static_cast<int>(TranslateWindowPosition::FixedPosition))
                prefs_.translate_window_position = static_cast<TranslateWindowPosition>(selection);
        } else if (id == SelectionPositionId || id == SelectionSearchId) {
            if (id == SelectionPositionId && selection <= 1)
                prefs_.selection_bubble_position = static_cast<SelectionBubblePosition>(selection);
            if (id == SelectionSearchId && selection < static_cast<int>(SelectionSearchEngine::Count))
                prefs_.selection_search_engine = static_cast<SelectionSearchEngine>(selection);
            PostMessageW(host_, selection_bubble_preference_changed, 0, 0);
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
            refresh_selection_options();
            PostMessageW(host_, selection_bubble_preference_changed, 0, 0);
        } else if (id == SelectionCompactId) {
            prefs_.selection_bubble_compact = IsDlgButtonChecked(hwnd_, id) == BST_CHECKED;
            PostMessageW(host_, selection_bubble_preference_changed, 0, 0);
        } else if (id == CustomizeSelectionActionsId) {
            if (edit_selection_actions(hwnd_, prefs_)) {
                prefs_.save();
                refresh_selection_options();
                PostMessageW(host_, selection_bubble_preference_changed, 0, 0);
            }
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
        } else if (id == OpenFolderId || id == FooterFolderId) {
            std::error_code error;
            std::filesystem::create_directories(prefs_.folder, error);
            if (!error) ShellExecuteW(hwnd_, L"open", prefs_.folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return;
        } else return;
    } else return;
    prefs_.save();
}

bool Settings::route(MSG& message) {
    if (!hwnd_ || (message.hwnd != hwnd_ && !IsChild(hwnd_, message.hwnd))) return false;
    if (message.message == WM_KEYDOWN && message.hwnd != hwnd_) {
        const auto id = GetDlgCtrlID(message.hwnd);
        if (const auto* number = capture_number_for(id)) {
            if (id == number->edit && (message.wParam == VK_UP || message.wParam == VK_DOWN))
                return commit_capture_number(message.hwnd, message.wParam == VK_UP ? 1 : -1);
            if (number->step(id) && message.wParam == VK_RETURN) {
                SendMessageW(message.hwnd, BM_CLICK, 0, 0);
                return true;
            }
        }
    }
    const bool help = message.hwnd != hwnd_ && GetDlgCtrlID(message.hwnd) == SelectionHelpId;
    if (help && message.message == WM_KEYDOWN && message.wParam == VK_RETURN) {
        if (!(message.lParam & (1LL << 30))) show_selection_help(true);
        return true;
    }
    if (header_.help_window) {
        if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE) return hide_selection_help();
        if ((!help && (message.message == WM_LBUTTONDOWN || message.message == WM_NCLBUTTONDOWN)) ||
            message.message == WM_MBUTTONDOWN || message.message == WM_RBUTTONDOWN ||
            (message.message == WM_KEYDOWN && !(help && message.wParam == VK_SPACE))) hide_selection_help();
    }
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
        if (message.wParam == VK_RETURN &&
            (commit_capture_number(message.hwnd) || commit_watermark(message.hwnd) || commit_ocr_limit(message.hwnd))) return true;
    }
    return IsDialogMessageW(hwnd_, &message) != FALSE;
}

void Settings::close() {
    if (closing_) return;
    hide_selection_help();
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
