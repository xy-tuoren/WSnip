#include "win/translation_clipboard.hpp"
#include "win/translation_selection.hpp"
#include "win/translation_selection_copy.hpp"

#include <cstring>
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
enum Mode { Immediate, Disabled, OtherControl, Password, Late, ChangeFocus, OtherApp };

void check(bool ok, const char* reason) { if (!ok) throw std::runtime_error(reason); }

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
            put_text(window, selected);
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
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    check(done != nullptr, "Create completion event");
    std::thread worker([&] { result = explicit_selected_text(source, focus, {}); SetEvent(done); });
    while (MsgWaitForMultipleObjects(1, &done, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); }
    }
    worker.join();
    CloseHandle(done);
    const bool dispatched = allow_copy && (mode == Immediate || mode == Late || mode == ChangeFocus || mode == OtherApp);
    check(SendMessageW(source, dispatch_count, 0, 0) == prior + (dispatched ? 1 : 0), "Run only one enabled text Copy command");
    check(result == (dispatched && mode == Immediate ? selected : L""), "Use only a timely result from the original text control");
    if (dispatched) check(GetClipboardSequenceNumber() != before, "Observe the source copy or a competing owner");
    else check(GetClipboardSequenceNumber() == before, "Ignored controls leave the clipboard sequence intact");
    check(dispatched && mode == OtherApp ? contents_match(owner, L"new clipboard from another app", false) : contents_match(owner, old_text, true),
          "Restore original text and HTML, or keep a competing writer's data");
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
    { OpenedClipboard lock(owner); if (!lock.open || !old.capture(16 * 1024 * 1024)) return 77; }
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
    for (const auto mode : {Immediate, Disabled, OtherControl, Password, Late, ChangeFocus, OtherApp}) {
        verify(source, child.dwProcessId, owner, mode, allow_copy);
    }
    skip_unrestorable(source, child.dwProcessId, owner);
    std::cout << (allow_copy ? "Local Copy and clipboard restoration" : "Cloud clipboard protection")
              << ", focus changes, private controls and clipboard limits passed.\n";
    return 0;
}
} // namespace

int main(int argc, char**) try { return argc > 1 ? run_source() : run_tests(); }
catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
