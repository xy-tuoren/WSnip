// Images are separate, opt-in test artifacts. Never sample a user's desktop.
#include "loopback_http.hpp"
#include "hosted-desktop/environment.hpp"
#include "win/image_io.hpp"
#include "win/quick_tips.hpp"
#include "win/screen.hpp"
#include "win/settings.hpp"
#include "win/settings_control_ids.hpp"
#include "win/shelf_items.hpp"

#include <dwmapi.h>
#include <exception>

using namespace wsnip;
using namespace wsnip::tests;
using namespace wsnip::win;

namespace {
void save_view(HWND window, const std::wstring& file, HWND help = nullptr) {
    DWORD pid{};
    GetWindowThreadProcessId(window, &pid);
    check(window && pid == GetCurrentProcessId() && IsWindowVisible(window), "Require our own visible fixture window");
    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    DwmFlush();
    RECT bounds{};
    check(GetClientRect(window, &bounds) != FALSE, "Measure the fixture client area");
    MapWindowPoints(window, nullptr, reinterpret_cast<POINT*>(&bounds), 2);
    const auto box = rect(bounds);
    const auto work = work_area({box.left, box.top});
    check(!box.empty() && intersect(box, work) == box && box.width() <= 2200 && box.height() <= 1800,
          "The entire fixture client must fit on screen");
    const auto visible = [&] {
        if (!desktop_test::hosted_view_desktop() || GetForegroundWindow() != window) return false;
        if (help) {
            RECT bubble{};
            DWORD owner{};
            GetWindowThreadProcessId(help, &owner);
            if (owner != pid || GetWindow(help, GW_OWNER) != window || !IsWindowVisible(help) ||
                !GetWindowRect(help, &bubble) || intersect(box, rect(bubble)) != rect(bubble) ||
                WindowFromPoint({(bubble.left + bubble.right) / 2, (bubble.top + bubble.bottom) / 2}) != help)
                return false;
        }
        for (const int x : {box.left + 10, (box.left + box.right) / 2, box.right - 11})
            for (const int y : {box.top + 10, (box.top + box.bottom) / 2, box.bottom - 11}) {
                const auto surface = GetAncestor(WindowFromPoint({x, y}), GA_ROOT);
                if (surface != window && (!help || surface != help)) return false;
            }
        return true;
    };
    check(visible(), "The fixture must own the unobscured foreground");
    const auto pixels = capture_screen(box);
    check(visible() && !pixels.empty(), "Read the fixture client on the private desktop");
    check(save_image(pixels, ImageFormat::PNG, L"window-views\\" + file + L".png"), "Save the fixture client");
}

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
        check(GetFocus() == key && GetWindowTextLengthW(key) == static_cast<int>(draft.size()) &&
              SendMessageW(key, EM_GETPASSWORDCHAR, 0, 0), "A paste enters only a masked draft");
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
