#include "win/translation_clipboard.hpp"
#include "win/translation_selection.hpp"
#include "win/translation_selection_copy.hpp"

#include <commctrl.h>
#include <ole2.h>
#include <wrl/client.h>
#include <uiautomationclient.h>

#include <cstring>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

using namespace wsnip::win;

namespace {
constexpr wchar_t window_type[] = L"WSnip.Test.CopyMenu";
constexpr wchar_t selected[] = L"visible 取词\r\nsecond line";
constexpr wchar_t old_text[] = L"desktop test previous clipboard";
constexpr char old_html[] = "<b>previous clipboard</b>";
constexpr UINT copy_id = 101, setup = WM_APP + 1, dispatch_count = WM_APP + 2;
enum Mode { Immediate, Disabled, OtherControl, Password, Late, ChangeFocus, OtherApp, Rich };

void check(bool ok, const char* reason) { if (!ok) throw std::runtime_error(reason); }

void menu_context_tests();

int menu_tests() {
    const auto menu = CreateMenu(), edit = CreatePopupMenu();
    check(menu && edit && AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(edit), L"&Edit"), "Create an Edit menu");
    struct Release { HMENU menu; ~Release() { DestroyMenu(menu); } } release{menu};
    check(!edit_menu_copy_id(nullptr) && !edit_menu_copy_id(menu), "Missing Copy cannot trigger an action");
    check(AppendMenuW(edit, MF_STRING, copy_id, L"Copy link\tCtrl+C") && !edit_menu_copy_id(menu),
          "Ignore similar commands and accelerator text");
    check(ModifyMenuW(edit, 0, MF_BYPOSITION | MF_STRING, copy_id, L"&Copy\tCtrl+C") &&
          edit_menu_copy_id(menu) == copy_id, "Match the English native command");
    EnableMenuItem(edit, copy_id, MF_BYCOMMAND | MF_GRAYED);
    check(edit_menu_copy_id(menu) == 0u, "A disabled copy command blocks fallback");
    EnableMenuItem(edit, copy_id, MF_BYCOMMAND | MF_ENABLED);
    EnableMenuItem(menu, 0, MF_BYPOSITION | MF_GRAYED);
    check(edit_menu_copy_id(menu) == 0u, "A disabled Edit menu blocks fallback");
    EnableMenuItem(menu, 0, MF_BYPOSITION | MF_ENABLED);
    check(AppendMenuW(edit, MF_STRING, copy_id + 1, L"复制(&C)") && edit_menu_copy_id(menu) == 0u,
          "Never resolve two Copy commands by guessing");
    check(DeleteMenu(edit, 0, MF_BYPOSITION) && edit_menu_copy_id(menu) == copy_id + 1, "Match Chinese mnemonics");
    MENUINFO style{};
    style.cbSize = sizeof(style);
    style.fMask = MIM_STYLE;
    style.dwStyle = MNS_NOTIFYBYPOS;
    check(SetMenuInfo(edit, &style) && edit_menu_copy_id(menu) == 0u,
          "Position dispatch does not accept a synthesized command id");
    menu_context_tests();
    std::cout << "Native selection menu recognition and source checks passed\n";
    return 0;
}

bool put_text(HWND owner, const wchar_t* text, bool rich = false) {
    auto plain = clipboard_memory(text, (wcslen(text) + 1) * sizeof(wchar_t));
    auto html = clipboard_memory(old_html, sizeof(old_html));
    if (!plain || !html) return false;
    const auto deadline = GetTickCount64() + 300;
    do {
        OpenedClipboard lock(owner);
        if (lock.open) {
            return EmptyClipboard() && publish_clipboard_format(CF_UNICODETEXT, plain) &&
                   (!rich || publish_clipboard_format(RegisterClipboardFormatW(L"HTML Format"), html));
        }
        Sleep(5); // Clipboard observers on the test desktop can briefly hold it open.
    } while (GetTickCount64() < deadline);
    return false;
}

bool contents_match(HWND owner, const wchar_t* wanted, bool rich) {
    OpenedClipboard lock(owner);
    if (!lock.open) return false;
    const auto matches = [](UINT format, const void* bytes, size_t size) {
        const auto handle = GetClipboardData(format);
        if (GlobalSize(handle) < size) return false;
        const auto data = GlobalLock(handle);
        if (!data) return false;
        const bool same = !std::memcmp(data, bytes, size);
        GlobalUnlock(handle);
        return same;
    };
    return matches(CF_UNICODETEXT, wanted, (wcslen(wanted) + 1) * sizeof(wchar_t)) &&
           (!rich || matches(RegisterClipboardFormatW(L"HTML Format"), old_html, sizeof(old_html)));
}

LRESULT CALLBACK source_proc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    static Mode mode = Immediate;
    static unsigned copies = 0;
    static HWND other_owner{};
    switch (message) {
    case setup:
        mode = static_cast<Mode>(wp);
        other_owner = reinterpret_cast<HWND>(lp);
        EnableMenuItem(GetSubMenu(GetMenu(window), 0), copy_id, MF_BYCOMMAND | (mode == Disabled ? MF_GRAYED : MF_ENABLED));
        SetForegroundWindow(window);
        SetFocus(GetDlgItem(window, mode == OtherControl ? 2 : mode == Password ? 3 : 1));
        return 0;
    case dispatch_count: return copies;
    case WM_COMMAND:
        if (LOWORD(wp) != copy_id) break;
        ++copies;
        if (mode == Late) SetTimer(window, 1, 650, nullptr);
        else if (mode == OtherApp) SendNotifyMessageW(other_owner, WM_APP + 3, 0, 0);
        else {
            put_text(window, selected, mode == Rich);
            if (mode == ChangeFocus) SetFocus(GetDlgItem(window, 3));
        }
        return 0;
    case WM_TIMER:
        KillTimer(window, wp);
        put_text(window, selected);
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(window, message, wp, lp);
}

int run_source() {
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW type{};
    type.lpszClassName = window_type;
    type.lpfnWndProc = source_proc;
    type.hInstance = instance;
    check(RegisterClassW(&type), "Register fixture window");
    const auto menu = CreateMenu(), edit = CreatePopupMenu();
    AppendMenuW(edit, MF_STRING, copy_id, L"复制(&C)\tCtrl+C");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(edit), L"编辑(&E)");
    const auto window = CreateWindowW(window_type, L"Copy menu fixture", WS_OVERLAPPEDWINDOW,
        80, 80, 440, 240, nullptr, menu, instance, nullptr);
    check(window != nullptr, "Create source window");
    const auto child = [&](const wchar_t* cls, int id, DWORD style) {
        return CreateWindowW(cls, L"local window", WS_TABSTOP | WS_CHILD | WS_VISIBLE | style, 15, id * 35, 180, 30,
                             window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
    };
    check(child(L"STATIC", 1, SS_NOTIFY) && child(L"BUTTON", 2, BS_PUSHBUTTON) && child(L"EDIT", 3, ES_PASSWORD), "Create source controls");
    ShowWindow(window, SW_SHOW);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) { TranslateMessage(&message); DispatchMessageW(&message); }
    return 0;
}

LRESULT CALLBACK clipboard_owner(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_APP + 3) return put_text(window, L"new clipboard from another app");
    return DefWindowProcW(window, message, wp, lp);
}

void on_worker(auto run) {
    const auto done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    check(done != nullptr, "Create completion event");
    std::exception_ptr error;
    std::thread worker([&] {
        try { run(); } catch (...) { error = std::current_exception(); }
        SetEvent(done);
    });
    while (MsgWaitForMultipleObjects(1, &done, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); }
    }
    worker.join();
    CloseHandle(done);
    if (error) std::rethrow_exception(error);
}

void menu_context_tests() {
    const INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES};
    check(InitCommonControlsEx(&controls), "Initialize the table fixture");
    const auto create = [](HWND parent, LPCWSTR type, DWORD styles = 0) {
        return CreateWindowW(type, L"fixture", (parent ? WS_CHILD | WS_VISIBLE : WS_OVERLAPPEDWINDOW) | styles,
                             0, 0, 160, 80, parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    };
    const auto root = create(nullptr, L"STATIC"), other = create(nullptr, L"STATIC");
    struct Windows { HWND a, b; ~Windows() { DestroyWindow(a); DestroyWindow(b); } } windows{root, other};
    const auto text = create(root, L"STATIC"), button = create(root, L"BUTTON");
    const auto password = create(root, L"EDIT", ES_PASSWORD), grid = create(root, WC_LISTVIEWW, LVS_REPORT);
    check(root && other && text && button && password && grid, "Create hidden menu target controls");
    const auto secret = create(password, L"STATIC"), cell = create(grid, L"STATIC");
    check(secret && cell, "Create nested text controls");
    on_worker([&] {
        using Microsoft::WRL::ComPtr;
        check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)), "Start the automation worker");
        struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
        constexpr GUID automation_class{0xe22ad333, 0xb25f, 0x460c, {0x83, 0xd0, 0x05, 0x81, 0x10, 0x73, 0x95, 0xc9}};
        ComPtr<IUIAutomation2> automation;
        check(SUCCEEDED(CoCreateInstance(automation_class, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&automation))),
              "Create the automation client");
        const auto allowed = [&](HWND leaf, HWND source) {
            ComPtr<IUIAutomationElement> element;
            check(SUCCEEDED(automation->ElementFromHandle(leaf, &element)) && element, "Read a native control");
            return menu_copy_context(*automation.Get(), *element.Get(), source);
        };
        check(allowed(text, root), "Ordinary text in the source window allows a menu check");
        check(!allowed(text, other), "A different root in the same process is insufficient");
        check(!allowed(button, root) && !allowed(password, root), "Reject buttons and password fields");
        check(!allowed(secret, root), "Text inside a password field cannot authorize a copy");
        check(!allowed(cell, root), "Text inside a table cannot authorize a copy");
    });
}

void verify(HWND source, DWORD pid, HWND owner, Mode mode, bool allow_copy) {
    check(put_text(owner, old_text, true), "Seed text and HTML on the clipboard");
    AllowSetForegroundWindow(pid);
    SendMessageW(source, setup, mode, reinterpret_cast<LPARAM>(owner));
    const auto focus = foreground_text_focus(source);
    check(focus == GetDlgItem(source, mode == OtherControl ? 2 : mode == Password ? 3 : 1), "Focus source control");
    const auto before = GetClipboardSequenceNumber();
    const auto prior = SendMessageW(source, dispatch_count, 0, 0);
    RECT area{};
    GetWindowRect(focus, &area);
    check(selected_text(source, &area).empty() && GetClipboardSequenceNumber() == before && SendMessageW(source, dispatch_count, 0, 0) == prior,
          "The mouse gesture never invokes Copy");
    std::wstring result;
    bool recommend = true;
    on_worker([&] { result = explicit_selected_text(source, focus, {}, &recommend); });
    const bool dispatched = allow_copy && (mode == Immediate || mode == Late || mode == ChangeFocus || mode == OtherApp || mode == Rich);
    const auto sent = SendMessageW(source, dispatch_count, 0, 0) - prior;
    if (sent != (dispatched ? 1 : 0))
        std::cerr << "Copy case " << mode << " allowed=" << allow_copy << " dispatched=" << sent
                  << " focused=" << (foreground_text_focus(source) == focus) << '\n';
    check(sent == (dispatched ? 1 : 0), "Run only one enabled text Copy command");
    check(result == (dispatched && (mode == Immediate || mode == Rich) ? selected : L""),
          "Use only a timely result from the original text control");
    check(recommend == (dispatched && mode == Immediate), "Recommend only successfully restored plain-text menu copies");
    if (dispatched) check(GetClipboardSequenceNumber() != before, "Observe the source copy or a competing owner");
    else check(GetClipboardSequenceNumber() == before, "Ignored controls leave the clipboard sequence intact");
    check(dispatched && mode == OtherApp ? contents_match(owner, L"new clipboard from another app", false) : contents_match(owner, old_text, true),
          "Restore original text and HTML, or keep a competing writer's data");
}

// The test process alone sees the temporary HKCU. Neither its child nor the installed app gains a grant.
struct TestRules {
    const std::wstring path = L"Software\\WSnip-SelectionTest-" + std::to_wstring(GetCurrentProcessId());
    HKEY key{};
    bool active{};
    void redirect() {
        check(RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &key, nullptr)
              == ERROR_SUCCESS, "Create an isolated application rule store");
        active = RegOverridePredefKey(HKEY_CURRENT_USER, key) == ERROR_SUCCESS;
        check(active, "Redirect the application rule store");
    }
    ~TestRules() {
        if (active) RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
        if (key) { RegCloseKey(key); RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str()); }
    }
};

void inspect_gestures(HWND source, DWORD pid, HWND owner) {
    const auto app = selection_app(pid);
    check(app.has_value(), "Identify the exact test installation");
    TestRules rules;
    rules.redirect();
    check(selection_rule(*app) == SelectionRule::Unknown, "The fixture has no implicit permission");
    const auto inspect = [&](Mode mode, bool dispatch, bool compete = false, bool cancel = false) {
        check(put_text(owner, old_text, true), "Prepare a restorable clipboard");
        AllowSetForegroundWindow(pid);
        SendMessageW(source, setup, mode, reinterpret_cast<LPARAM>(owner));
        SelectionGesture gesture;
        gesture.window = source;
        gesture.process = pid;
        gesture.focus = foreground_text_focus(source);
        gesture.clipboard_sequence = GetClipboardSequenceNumber();
        gesture.allow_clipboard = true;
        check(gesture.focus && GetWindowRect(source, &gesture.bounds) && GetWindowRect(gesture.focus, &gesture.area),
              "Record foreground control and window geometry");
        gesture.start = {gesture.area.left + 8, gesture.area.top + 12};
        gesture.end = {gesture.area.left + 70, gesture.area.top + 12};
        check(current_selection_window(gesture), "Both endpoints belong to the source window");
        const auto prior = SendMessageW(source, dispatch_count, 0, 0);
        SelectionSample sample;
        GestureSelection result;
        on_worker([&] { sample = selection_before_gesture(gesture, {}); });
        if (compete) check(put_text(owner, L"new user copy"), "Simulate a later explicit copy");
        gesture.release_sequence = GetClipboardSequenceNumber();
        gesture.released = GetTickCount64();
        std::stop_source stop;
        if (cancel) stop.request_stop();
        on_worker([&] { result = selection_after_gesture(gesture, &sample, stop.get_token()); });
        const bool show = dispatch && mode == Immediate;
        check(SendMessageW(source, dispatch_count, 0, 0) == prior + (dispatch ? 1 : 0),
              "Use the menu at most once and only after explicit opt-in");
        check(result.text == (show ? selected : L"") &&
              result.clipboard_sequence == (show ? GetClipboardSequenceNumber() : 0),
              "A restored plain result is bound to its original clipboard sequence");
        if (!dispatch) check(GetClipboardSequenceNumber() == gesture.release_sequence, "No copy when a guard fails");
        check(compete ? contents_match(owner, L"new user copy", false) : contents_match(owner, old_text, true),
              "Restore text and HTML without overwriting an intervening copy");
    };
    inspect(Immediate, false);
    check(set_selection_rule(*app, true), "Enable for just this child");
    inspect(Immediate, true);
    inspect(Rich, true);
    inspect(Disabled, false);
    inspect(Password, false);
    inspect(OtherControl, false);
    inspect(Immediate, false, true);
    inspect(Immediate, false, false, true);
    check(set_selection_rule(*app, false), "Revoke the grant");
    inspect(Immediate, false);

    ShortcutCopy shortcut{source, foreground_text_focus(source), GetClipboardSequenceNumber(), 0};
    SendMessageW(source, WM_COMMAND, copy_id, 0); // Model the first Ctrl+C delivered to the source.
    shortcut.after = GetClipboardSequenceNumber();
    const auto prior = SendMessageW(source, dispatch_count, 0, 0);
    bool suggest = true;
    std::wstring result;
    on_worker([&] { result = explicit_selected_text(source, shortcut.focus, {}, &suggest, shortcut); });
    check(result == selected && !suggest && SendMessageW(source, dispatch_count, 0, 0) == prior &&
          GetClipboardSequenceNumber() == shortcut.after, "The second Ctrl+C consumes the user's copy without a second write");
    check(put_text(owner, old_text, true), "Replace the copied text after the gesture");
    on_worker([&] { result = explicit_selected_text(source, shortcut.focus, {}, &suggest, shortcut); });
    check(result.empty() && !suggest && SendMessageW(source, dispatch_count, 0, 0) == prior &&
          contents_match(owner, old_text, true), "An obsolete shortcut copy never triggers a fallback");
}

void skip_unrestorable(HWND source, DWORD pid, HWND owner) {
    AllowSetForegroundWindow(pid);
    SendMessageW(source, setup, Immediate, 0);
    const auto focus = foreground_text_focus(source);
    check(focus == GetDlgItem(source, 1), "Focus public selection before testing clipboard limits");
    const auto before = SendMessageW(source, dispatch_count, 0, 0);
    for (const bool oversized : {false, true}) {
        const auto format = oversized ? UINT{CF_UNICODETEXT} : RegisterClipboardFormatW(L"WSnip.Test.Opaque");
        std::wstring data(oversized ? 8 * 1024 * 1024 + 1 : 1, L'z');
        auto memory = clipboard_memory(data.c_str(), (data.size() + 1) * sizeof(wchar_t));
        {
            OpenedClipboard lock(owner);
            check(lock.open && memory && EmptyClipboard() && publish_clipboard_format(format, memory), "Seed unsupported or large clipboard");
        }
        const auto sequence = GetClipboardSequenceNumber();
        check(explicit_selected_text(source, focus, {}).empty() && SendMessageW(source, dispatch_count, 0, 0) == before,
              "Skip Copy when the previous clipboard cannot be restored");
        check(sequence == GetClipboardSequenceNumber() && IsClipboardFormatAvailable(format), "Preserve original clipboard formats without a write");
    }
}

int run_tests() {
    if (!GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0)) return 77;
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW type{};
    type.lpszClassName = L"WSnip.Test.CopyOwner";
    type.lpfnWndProc = clipboard_owner;
    type.hInstance = instance;
    check(RegisterClassW(&type), "Register isolated clipboard owner");
    const auto owner = CreateWindowW(type.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance, nullptr);
    check(owner != nullptr, "Create isolated clipboard owner");
    TextClipboardSnapshot old;
    {
        OpenedClipboard lock(owner);
        if (!lock.open || !old.capture(16 * 1024 * 1024)) {
            std::cerr << (lock.open ? "Cannot safely restore the initial clipboard." : "Cannot open the initial clipboard.") << '\n';
            return 77;
        }
    }
    struct Restore { HWND owner; TextClipboardSnapshot& old; ~Restore() { OpenedClipboard lock(owner); if (lock.open) old.restore(); } } restore{owner, old};
    wchar_t executable[MAX_PATH]{};
    check(GetModuleFileNameW(nullptr, executable, MAX_PATH), "Locate child fixture");
    auto command = L"\"" + std::wstring(executable) + L"\" --source";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    check(CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child), "Launch separate source");
    CloseHandle(child.hThread);
    HWND source{};
    struct Close { HANDLE child; HWND& source; ~Close() { if (source) PostMessageW(source, WM_CLOSE, 0, 0);
        if (WaitForSingleObject(child, 1500) != WAIT_OBJECT_0) TerminateProcess(child, 1); CloseHandle(child); } } close{child.hProcess, source};
    AllowSetForegroundWindow(child.dwProcessId);
    const auto deadline = GetTickCount64() + 3500;
    do {
        source = FindWindowW(window_type, nullptr);
        DWORD pid{};
        if (source && GetWindowThreadProcessId(source, &pid) && pid == child.dwProcessId && IsWindowVisible(source)) break;
        source = nullptr;
        Sleep(10);
    } while (GetTickCount64() < deadline);
    check(source != nullptr, "Find fixture window");
    const auto allow_copy = selection_copy_stays_local();
    for (const auto mode : {Immediate, Disabled, OtherControl, Password, Late, ChangeFocus, OtherApp, Rich}) {
        verify(source, child.dwProcessId, owner, mode, allow_copy);
    }
    if (allow_copy) inspect_gestures(source, child.dwProcessId, owner);
    skip_unrestorable(source, child.dwProcessId, owner);
    std::cout << (allow_copy ? "Local Copy and clipboard restoration" : "Cloud clipboard protection")
              << ", focus changes, private controls and clipboard limits passed.\n";
    return 0;
}
} // namespace

int main(int argc, char** argv) try {
    if (argc == 2 && std::string_view(argv[1]) == "--menu-only") return menu_tests();
    return argc == 2 && std::string_view(argv[1]) == "--source" ? run_source() : run_tests();
}
catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
