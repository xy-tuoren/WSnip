// Images are separate, opt-in test artifacts. Never sample a user's desktop.
#include "loopback_http.hpp"
#include "core/llm_presets.hpp"
#include "hosted-desktop/menu_input.hpp"
#include "hosted-desktop/synthetic_view.hpp"
#include "win/clipboard_memory.hpp"
#include "win/quick_tips.hpp"
#include "win/settings.hpp"
#include "win/settings_control_ids.hpp"
#include "win/shelf_items.hpp"
#include "win/translation_credentials.hpp"

#include <cstdio>
#include <exception>
#include <future>
#include <thread>

using namespace wsnip;
using namespace wsnip::tests;
using namespace wsnip::win;

namespace {
using desktop_test::save_view;

void settle(Settings* settings = nullptr) {
    const auto until = GetTickCount64() + 320;
    do {
        MSG m{};
        if (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            if (settings && settings->route(m)) continue;
            TranslateMessage(&m);
            DispatchMessageW(&m);
        } else MsgWaitForMultipleObjects(0, nullptr, FALSE, 12, QS_ALLINPUT);
    } while (GetTickCount64() < until);
}

void click_settings_button(Settings& settings, HWND button, bool right_edge = false) {
    RECT box{};
    check(desktop_test::hosted_view_desktop() && GetForegroundWindow() == settings.window() &&
          GetParent(button) == settings.window() && GetWindowRect(button, &box),
          "Use only controls of the active private fixture");
    const int x = right_edge ? box.right - MulDiv(16, GetDpiForWindow(button), 96) : (box.left + box.right) / 2;
    const int y = (box.top + box.bottom) / 2;
    check(SetCursorPos(x, y) && WindowFromPoint({x, y}) == button, "The button must receive the first click");
    INPUT events[2]{};
    events[0].type = events[1].type = INPUT_MOUSE;
    events[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    events[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    check(SendInput(2, events, sizeof(INPUT)) == 2, "Click the native button on the private desktop");
    settle(&settings);
}

void inspect_capture_fields(Settings& settings, const Preferences& prefs, const std::wstring& prefix) {
    const auto window = settings.window();
    const auto edit = GetDlgItem(window, DelayId);
    SetFocus(GetDlgItem(window, WatermarkId));
    SetFocus(edit);
    SendMessageW(edit, EM_SETSEL, 0, -1);
    settle(&settings);
    check(desktop_test::hosted_view_desktop() && GetForegroundWindow() == window && edit && GetFocus() == edit,
          "Type only into the private countdown fixture");
    constexpr WORD sequence[]{'1', '7', VK_RETURN};
    INPUT keys[2 * std::size(sequence)]{};
    size_t index = 0;
    for (const auto key : sequence) {
        auto& down = keys[index++];
        down.type = INPUT_KEYBOARD;
        down.ki.wVk = key;
        auto& up = keys[index++];
        up = down;
        up.ki.dwFlags = KEYEVENTF_KEYUP;
    }
    constexpr auto count = static_cast<UINT>(std::size(keys));
    check(SendInput(count, keys, sizeof(INPUT)) == count, "Type a delay and confirm with Enter");
    settle(&settings);
    Preferences saved;
    saved.load();
    check(GetFocus() == edit && prefs.delay_seconds == 17 && saved.delay_seconds == 17,
          "Use the confirmed delay without tabbing out of the input");
    click_settings_button(settings, GetDlgItem(window, DelayIncreaseId));
    check(prefs.delay_seconds == 18, "The plus button should increase the delay by a second");
    click_settings_button(settings, GetDlgItem(window, DelayDecreaseId));
    saved.load();
    check(prefs.delay_seconds == 17 && saved.delay_seconds == 17, "The minus button should save the previous delay");
    check(SetCursorPos(2, 2) != FALSE, "Leave the stepper");
    settle(&settings);
    save_view(window, prefix + L"delay");

    SetFocus(GetDlgItem(window, RecordingAudioTracksId));
    settle(&settings);
    for (const auto id : {GifRecordingPresetId, Mp4QualityId, Mp4RateId})
        click_settings_button(settings, GetDlgItem(window, id), true);
    saved.load();
    const RecordingDefaults chosen{GifRecordingPreset::Crisp, RecordingQuality::Original, RecordingFrameRate::Display};
    check(prefs.recording_defaults == chosen && saved.recording_defaults == chosen,
          "The rightmost segment must save each recording default at minimum width");
    check(SetCursorPos(2, 2) != FALSE, "Leave the recording choices");
    settle(&settings);
    save_view(window, prefix + L"recording");

    const int history = prefs.capture_history_limit;
    const int duration = prefs.notification_tenths;
    SetFocus(GetDlgItem(window, NotificationDurationId));
    settle(&settings);
    click_settings_button(settings, GetDlgItem(window, HistoryIncreaseId));
    click_settings_button(settings, GetDlgItem(window, NotificationIncreaseId));
    saved.load();
    check(saved.capture_history_limit == history + 5 && saved.notification_tenths == duration + 5,
          "Increase the history by five captures and the notification by half a second");
    check(SetCursorPos(2, 2) != FALSE, "Leave the numeric controls");
    settle(&settings);
    save_view(window, prefix + L"numbers");
    click_settings_button(settings, GetDlgItem(window, HistoryDecreaseId));
    click_settings_button(settings, GetDlgItem(window, NotificationDecreaseId));
    saved.load();
    check(saved.capture_history_limit == history && saved.notification_tenths == duration,
          "Restore the original values with the two minus buttons");
    check(SetCursorPos(2, 2) != FALSE, "Leave the general settings");
}

// Exercise both nested menus on the private runner. The form is discarded
// without saving, testing, fetching models or following a provider link.
void inspect_preset(Settings& settings, bool local) {
    const auto window = settings.window();
    const auto thread = GetCurrentThreadId();
    const auto catalog = llm_presets();
    const auto& selected = local ? catalog.back() : catalog.front();
    const auto command = local ? static_cast<UINT>(catalog.size()) : 1u;
    check(selected.group == (local ? LlmPresetGroup::Local : LlmPresetGroup::Domestic),
          "Use the expected endpoints of the preset menu");
    const auto picker = GetDlgItem(window, LlmPresetMenu);
    SetFocus(picker);
    settle(&settings);
    auto driver = std::async(std::launch::async, [=] {
        const auto deadline = GetTickCount64() + 4000;
        HMENU submenu{};
        while (GetTickCount64() < deadline && desktop_test::hosted_view_desktop()) {
            Sleep(15);
            for (HWND popup{}; (popup = FindWindowExW(nullptr, popup, L"#32768", nullptr));) {
                if (!IsWindowVisible(popup) || GetWindowThreadProcessId(popup, nullptr) != thread) continue;
                MENUBARINFO info{};
                info.cbSize = sizeof(info);
                if (!GetMenuBarInfo(popup, OBJID_CLIENT, 0, &info) || !info.hMenu) continue;
                if (!submenu) {
                    if (GetMenuItemCount(info.hMenu) != 3) continue;
                    const auto child = GetSubMenu(info.hMenu, local ? 2 : 0);
                    if (child && desktop_test::choose_menu_edge(window, popup, local, static_cast<UINT>(-1)))
                        submenu = child;
                    break;
                }
                if (info.hMenu == submenu && desktop_test::choose_menu_edge(window, popup, local, command)) return true;
            }
        }
        PostMessageW(window, WM_CANCELMODE, 0, 0);
        return false;
    });
    click_settings_button(settings, picker);
    check(driver.get(), "Choose a provider in the live preset submenu");
    const auto matches = [window](int id, const wchar_t* expected) {
        wchar_t text[256]{};
        GetDlgItemTextW(window, id, text, static_cast<int>(std::size(text)));
        return std::wstring_view(text) == expected;
    };
    check(matches(TranslationModel, selected.default_model) &&
          (matches(TranslationServiceHeading, selected.name_en) || matches(TranslationServiceHeading, selected.name_zh)) &&
          GetFocus() == GetDlgItem(window, local ? TranslationModel : TranslationKey) &&
          !!IsWindowVisible(GetDlgItem(window, OpenProviderConsole)) == !local &&
          !GetWindowTextLengthW(GetDlgItem(window, TranslationKey)) && !GetWindowTextLengthW(GetDlgItem(window, ModelHeaders)),
          "Reflect the preset, focus the relevant field and keep credentials empty");
    const auto status = GetDlgItem(window, TranslationStatus);
    wchar_t message[256]{};
    const int length = GetWindowTextW(status, message, static_cast<int>(std::size(message)));
    RECT box{};
    check(length && IsWindowVisible(status) && GetClientRect(status, &box) &&
          !(GetWindowLongPtrW(status, GWL_STYLE) & (SS_CENTERIMAGE | SS_ELLIPSISMASK)),
          "Keep the preset guidance visible and allow it to wrap");
    const auto dc = GetDC(status);
    check(dc != nullptr, "Measure the preset guidance");
    const auto old = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(status, WM_GETFONT, 0, 0)));
    auto content = box;
    const auto height = DrawTextW(dc, message, length, &content, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    if (old) SelectObject(dc, old);
    ReleaseDC(status, dc);
    check(height > 0 && content.right <= box.right && content.bottom <= box.bottom, "Fit all lines of the preset guidance");
}

void inspect_model_form(Settings& settings, const std::wstring& prefix, bool compact) {
    const auto window = settings.window();
    const auto button = [&](int id) { return GetDlgItem(window, id); };
    const auto key = button(TranslationKey);
    SetFocus(button(SaveTranslation));
    settle(&settings);
    if (!compact) {
        constexpr std::wstring_view draft = L"fixture-only";
        check(desktop_test::hosted_view_desktop() && !GetWindowTextLengthW(key) &&
              GetForegroundWindow() == window && copy_text(window, draft), "Stage the fixed key sample");
        click_settings_button(settings, button(PasteTranslationKey));
        const auto check_draft = [&](std::wstring_view expected, const char* reason) {
            check(GetFocus() == key, "Keep the pasted draft focused");
            check(SendMessageW(key, EM_GETPASSWORDCHAR, 0, 0) != 0, "Keep the pasted draft masked");
            TranslationSecret pasted;
            pasted.value.resize(expected.size() + 1);
            const int length = GetWindowTextW(key, pasted.value.data(), static_cast<int>(pasted.value.size()));
            check(GetWindowTextLengthW(key) == static_cast<int>(expected.size()) &&
                  std::wstring_view(pasted.value.data(), static_cast<size_t>(length)) == expected, reason);
        };
        check_draft(draft, "Paste the initial fixed draft by mouse");
        // Simulate a clipboard manager briefly opening the freshly copied text.
        // Keep this on the private hosted desktop with fixed test data only.
        constexpr std::wstring_view replacement = L"next-fixture";
        check(copy_text(window, replacement), "Stage the second fixed draft");
        const auto paste_while_busy = [&](bool hold) {
            std::promise<bool> opened;
            auto ready = opened.get_future();
            std::jthread reader([&](std::stop_token stop) {
                const OpenedClipboard clipboard(nullptr, OpenedClipboard::Access::Read);
                opened.set_value(clipboard.open);
                if (!clipboard.open) return;
                if (!hold) Sleep(20);
                else while (!stop.stop_requested()) Sleep(2);
            });
            check(ready.get(), "Open the fixed sample from the concurrent reader");
            SendMessageW(button(PasteTranslationKey), BM_CLICK, 0, 0);
            reader.request_stop();
        };
        paste_while_busy(true);
        check_draft(draft, "Keep the old draft if the reader does not release the clipboard");
        check(GetWindowTextLengthW(button(TranslationStatus)) != 0, "Tell the user about a clipboard timeout");
        paste_while_busy(false);
        check_draft(replacement, "Paste the entire replacement after a brief clipboard lock");
        for (const auto& text : {std::wstring(L"first\r\nsecond"), std::wstring(translation_key_limit + 1, L'x')}) {
            check(copy_text(window, text), "Stage a rejected paste");
            SendMessageW(button(PasteTranslationKey), BM_CLICK, 0, 0);
            check_draft(replacement, "Reject a multi-line or oversized key without changing the draft");
        }
        check(copy_text(window, L"fixture-only\r\n"), "Stage a fixed line with a trailing CRLF");
        SendMessageW(button(PasteTranslationKey), BM_CLICK, 0, 0);
        check_draft(draft, "Strip the trailing CRLF from a copied key");
        std::puts("Masked draft paste, timeout, short lock, invalid length and line endings passed.");
        click_settings_button(settings, button(RevealTranslationKey));
        check(!SendMessageW(key, EM_GETPASSWORDCHAR, 0, 0), "Read the typed draft on request");
        SetFocus(button(ModelAdvanced));
        check(SendMessageW(key, EM_GETPASSWORDCHAR, 0, 0), "Mask the draft on focus change");
        SetWindowTextW(key, L"");
        SendMessageW(key, EM_EMPTYUNDOBUFFER, 0, 0);
    }
    check(!IsWindowVisible(button(ModelHeaders)), "Keep optional fields collapsed");
    click_settings_button(settings, button(ModelAdvanced));
    check(IsWindowVisible(button(ModelHeaders)) && IsWindowVisible(button(TranslationName)) &&
          !GetWindowTextLengthW(key) && !GetWindowTextLengthW(button(ModelHeaders)),
          "Only capture an empty, expanded model form");
    check(SetCursorPos(2, 2) != FALSE, "Leave the model controls");
    settle(&settings);
    save_view(window, prefix + L"editor");
    if (!compact) {
        click_settings_button(settings, button(ModelAdvanced));
        inspect_preset(settings, false);
        inspect_preset(settings, true);
        check(SetCursorPos(2, 2) != FALSE, "Leave the local model draft");
        settle(&settings);
        save_view(window, prefix + L"local");
    }
}

struct TipsView {
    std::wstring name;
    bool visited{};
    std::exception_ptr error;
    static inline thread_local TipsView* active{};
    static void CALLBACK capture(HWND, UINT, UINT_PTR timer, DWORD) {
        KillTimer(nullptr, timer);
        if (!active) return;
        const auto tips = FindWindowW(L"WSnip.QuickTips", nullptr);
        try {
            save_view(tips, active->name);
            active->visited = true;
        } catch (...) {
            active->error = std::current_exception();
        }
        if (tips) PostMessageW(tips, WM_CLOSE, 0, 0);
    }
};
} // namespace

void hosted_settings_views() {
    check(desktop_test::hosted_view_desktop(), "Require a private input desktop on a hosted Windows runner");
    check(CreateDirectoryW(L"window-views", nullptr) != FALSE, "Require a fresh output directory");
    check(SetCursorPos(2, 2) != FALSE, "Move away from the synthetic controls");
    for (bool chinese : {true, false}) {
        Preferences prefs;
        prefs.language = chinese ? Language::Chinese : Language::English;
        prefs.appearance = chinese ? Appearance::Dark : Appearance::Light;
        prefs.surface_style = SurfaceStyle::Classic;
        prefs.folder = L"C:\\Pictures\\Screenshots";
        HotkeyRegistrations active{};
        active.fill(true);
        Settings settings(nullptr, prefs, active, [](Preferences) { return PreferenceChange{}; }, [] {});
        check(settings.open(0), "Show the synthetic settings fixture");
        const auto window = settings.window();
        const auto dpi = GetDpiForWindow(window);
        const std::wstring locale = chinese ? L"zh-dark-" : L"en-light-";
        for (bool compact : {false, true}) {
            if (compact)
                check(SetWindowPos(window, nullptr, 0, 0, MulDiv(500, dpi, 96), MulDiv(560, dpi, 96),
                                   SWP_NOZORDER | SWP_NOMOVE | SWP_NOACTIVATE) != FALSE, "Resize the fixture");
            const auto prefix = locale + (compact ? L"compact-" : L"regular-");
            const std::array pages{L"general", L"keys", L"ocr", L"models"};
            for (int index = 0; index < static_cast<int>(pages.size()); ++index) {
                check(settings.open(index), "Visit each settings page");
                settle();
                save_view(window, prefix + pages[index]);
                if (index == 0 && compact) inspect_capture_fields(settings, prefs, prefix);
                if (index == 2) {
                    const auto toggle = GetDlgItem(window, SelectionBubbleId);
                    const auto help = GetDlgItem(window, SelectionHelpId);
                    check(!IsWindowVisible(help), "No inactive selection guidance");
                    click_settings_button(settings, toggle, true);
                    click_settings_button(settings, help);
                    check(SetCursorPos(2, 2) != FALSE, "Leave the help button");
                    settle(&settings);
                    const auto popup = FindWindowW(L"WSnip.SelectionHelp", nullptr);
                    check(popup && GetFocus() == help, "Help leaves focus in the settings window");
                    RECT bubble{}, icon{}, row{};
                    check(GetWindowRect(popup, &bubble) && GetWindowRect(help, &icon) && GetWindowRect(toggle, &row) &&
                          bubble.left >= icon.right && bubble.right <= row.right - MulDiv(38, dpi, 96) &&
                          bubble.top >= row.top - MulDiv(14, dpi, 96) && bubble.bottom >= icon.bottom,
                          "Keep the shortcut and the selection switch clear of the help bubble at both widths");
                    save_view(window, prefix + L"help", popup);
                    click_settings_button(settings, help);
                    check(!IsWindow(popup), "Dismiss the pinned guidance with its anchor");
                    SetFocus(GetDlgItem(window, CustomizeSelectionActionsId));
                    check(SetCursorPos(2, 2) != FALSE, "Leave the selection controls");
                    settle(&settings);
                    check(IsWindowVisible(GetDlgItem(window, SelectionActionsSummaryId)), "Show a preview of selected actions");
                    save_view(window, prefix + L"actions");
                    click_settings_button(settings, help);
                    const auto reopened = FindWindowW(L"WSnip.SelectionHelp", nullptr);
                    check(reopened && GetWindow(reopened, GW_OWNER) == window, "Show help again after keyboard navigation");
                    click_settings_button(settings, toggle, true);
                    check(!IsWindow(reopened) && !IsWindowVisible(help), "Close the help with its section");
                    check(SetCursorPos(2, 2) != FALSE, "Leave the action bar switch");
                }
            }
            inspect_model_form(settings, prefix, compact);
        }
        TipsView tips{locale + L"tips", false, {}};
        TipsView::active = &tips;
        const auto timer = SetTimer(nullptr, 0, 750, TipsView::capture);
        check(timer != 0, "Schedule a view of Quick Tips");
        show_quick_tips(window, prefs);
        KillTimer(nullptr, timer);
        TipsView::active = nullptr;
        if (tips.error) std::rethrow_exception(tips.error);
        check(tips.visited, "Inspect Quick Tips");
    }
}
