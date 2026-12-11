#include <windows.h>
#include <dwmapi.h>
#include <oleacc.h>
#include <ole2.h>

#include <array>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }

struct SavedRegistry {
    struct Record {
        PCWSTR name{};
        bool present{};
        DWORD type{};
        std::vector<BYTE> bytes;
    };
    HKEY key{};
    std::array<Record, 18> settings{Record{L"PreferencesV1"}, Record{L"Language"}, Record{L"OcrLanguage"},
        Record{L"OcrPresentation"}, Record{L"AutoSnap"}, Record{L"OcrWindowPinned"}, Record{L"FormulaWindowPinned"},
        Record{L"OcrWindowFrameV1"}, Record{L"FormulaWindowFrameV1"}, Record{L"CaptureHistory"},
        Record{L"TranslationProfiles"}, Record{L"TranslationEnabled"}, Record{L"AdaptiveImageClipboard"}, Record{L"QuickPreviewMode"},
        Record{L"Appearance"}, Record{L"TextTranslationPinned"}, Record{L"TextTranslationFrameV1"}, Record{L"CheckForUpdatesOnOpen"}};
    SavedRegistry() {
        check(RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\WSnip", 0, nullptr, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &key, nullptr) == ERROR_SUCCESS,
              "Open the app's result window settings");
        for (auto& record : settings) {
            DWORD bytes{};
            if (RegQueryValueExW(key, record.name, nullptr, &record.type, nullptr, &bytes) != ERROR_SUCCESS) continue;
            record.bytes.resize(bytes);
            if (RegQueryValueExW(key, record.name, nullptr, &record.type, record.bytes.data(), &bytes) != ERROR_SUCCESS) continue;
            record.present = true;
        }
        for (const auto& record : settings) RegDeleteValueW(key, record.name);
    }
    void number(PCWSTR name, DWORD value) {
        check(RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value)) == ERROR_SUCCESS,
              "Set isolated fixture preferences");
    }
    ~SavedRegistry() {
        for (const auto& record : settings) {
            if (record.present) RegSetValueExW(key, record.name, 0, record.type, record.bytes.data(), static_cast<DWORD>(record.bytes.size()));
            else RegDeleteValueW(key, record.name);
        }
        RegCloseKey(key);
    }
};

HWND owned_window(PCWSTR type, DWORD owner) {
    const auto window = FindWindowW(type, nullptr);
    DWORD actual{};
    if (window) GetWindowThreadProcessId(window, &actual);
    return actual == owner ? window : nullptr;
}

struct Child {
    PROCESS_INFORMATION process{};
    bool main_app{};
    Child(PWSTR command, bool main) : main_app(main) {
        STARTUPINFOW startup{sizeof(startup)};
        check(CreateProcessW(L"WSnip.exe", command, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process), "Launch the fixture WSnip process");
    }
    ~Child() {
        if (main_app) if (auto host = owned_window(L"WSnip.TrayHost", process.dwProcessId)) PostMessageW(host, WM_CLOSE, 0, 0);
        if (WaitForSingleObject(process.hProcess, 2000) == WAIT_TIMEOUT) TerminateProcess(process.hProcess, 1);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
};

template<class Predicate>
bool await(Predicate condition) {
    const auto end = GetTickCount64() + 4900;
    do {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (condition()) return true;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
    } while (GetTickCount64() < end);
    return false;
}

std::wstring content(HWND view) {
    wchar_t result[384]{};
    SendMessageW(view, WM_GETTEXT, std::size(result), reinterpret_cast<LPARAM>(result));
    return result;
}

HWND ocr_review(DWORD pid) {
    constexpr auto title = L"WSnip OCR";
    for (HWND win = FindWindowExW(nullptr, nullptr, L"WSnip.Ocr", title); win;
         win = FindWindowExW(nullptr, win, L"WSnip.Ocr", title)) {
        DWORD actual{};
        GetWindowThreadProcessId(win, &actual);
        const bool thick = (GetWindowLongPtrW(win, GWL_STYLE) & WS_THICKFRAME) != 0;
        if (actual == pid && IsWindowVisible(win) && thick) return win;
    }
    return nullptr;
}

struct Screen {
    static constexpr int width = 500, height = 124;
    HWND window{};
    RECT bounds{};
    POINT saved_cursor{};
    std::wstring caption = L"WINDOWS SCREEN";
    static LRESULT CALLBACK proc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCCREATE) SetWindowLongPtrW(window, GWLP_USERDATA,
            reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        if (msg == WM_PAINT) {
            const auto& screen = *reinterpret_cast<Screen*>(GetWindowLongPtrW(window, GWLP_USERDATA));
            PAINTSTRUCT paint{};
            const auto dc = BeginPaint(window, &paint);
            RECT client{0, 0, width, height};
            FillRect(dc, &client, reinterpret_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
            const auto font = CreateFontW(-53, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
            const auto prior = SelectObject(dc, font);
            DrawTextW(dc, screen.caption.c_str(), -1, &client, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(dc, prior);
            DeleteObject(font);
            EndPaint(window, &paint);
            return 0;
        }
        return DefWindowProcW(window, msg, wp, lp);
    }
    Screen() {
        GetCursorPos(&saved_cursor);
        MONITORINFO monitor{sizeof(monitor)};
        check(GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &monitor), "Read the primary display");
        const auto x = monitor.rcWork.left + 22, y = monitor.rcWork.top + 22;
        bounds = {x, y, x + width, y + height};
        WNDCLASSW type{};
        type.hInstance = GetModuleHandleW(nullptr);
        type.lpfnWndProc = proc;
        type.lpszClassName = L"WSnip isolated OCR screenshot";
        check(RegisterClassW(&type), "Register synthetic source class");
        window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, type.lpszClassName, L"Synthetic OCR source",
            WS_POPUP | WS_VISIBLE, x, y, width, height, nullptr, nullptr, type.hInstance, this);
        check(window != nullptr, "Open synthetic screenshot source");
    }
    void show(PCWSTR value) {
        caption = value;
        SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        SetForegroundWindow(window);
        InvalidateRect(window, nullptr, TRUE);
        UpdateWindow(window);
        DwmFlush();
    }
    ~Screen() {
        DestroyWindow(window);
        SetCursorPos(saved_cursor.x, saved_cursor.y);
    }
};

void drag(const Screen& screen) {
    const auto mouse = [](DWORD flags) {
        INPUT event{};
        event.type = INPUT_MOUSE;
        event.mi.dwFlags = flags;
        return event;
    };
    check(SetCursorPos(screen.bounds.left + 5, screen.bounds.top + 5), "Place pointer inside synthetic screenshot");
    auto press = mouse(MOUSEEVENTF_LEFTDOWN);
    check(SendInput(1, &press, sizeof(INPUT)) == 1, "Press to begin a region capture");
    Sleep(55);
    check(SetCursorPos(screen.bounds.right - 5, screen.bounds.bottom - 5), "Drag across the synthetic image");
    Sleep(55);
    auto release = mouse(MOUSEEVENTF_LEFTUP);
    check(SendInput(1, &release, sizeof(INPUT)) == 1, "Finish the screenshot selection");
}

bool contains(HWND window, std::wstring_view value) {
    return window && content(FindWindowExW(window, nullptr, L"Edit", nullptr)).find(value) != std::wstring::npos;
}

HWND theme_button(HWND window) {
    // FindWindowEx only sees the window-manager caption across processes.
    for (auto button = FindWindowExW(window, nullptr, L"Button", nullptr); button;
         button = FindWindowExW(window, button, L"Button", nullptr)) {
        if (content(button) == L"Dark mode") return button;
    }
    return nullptr;
}

void press(WORD vk) {
    INPUT events[2]{};
    for (auto& event : events) { event.type = INPUT_KEYBOARD; event.ki.wVk = vk; }
    events[1].ki.dwFlags = KEYEVENTF_KEYUP;
    check(SendInput(2, events, sizeof(INPUT)) == 2, "Send a key to the focused app");
}

HWND focused(HWND window) {
    GUITHREADINFO info{sizeof(info)};
    return GetGUIThreadInfo(GetWindowThreadProcessId(window, nullptr), &info) ? info.hwndFocus : nullptr;
}

class ContrastTheme {
public:
    ContrastTheme() {
        HIGHCONTRASTW state{sizeof(state)};
        check(SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(state), &state, 0), "Read the original contrast theme");
        flags_ = state.dwFlags;
        if (state.lpszDefaultScheme) {
            scheme_ = state.lpszDefaultScheme;
            LocalFree(state.lpszDefaultScheme);
        }
        check(!(flags_ & HCF_HIGHCONTRASTON), "Start with the runner's normal contrast mode");
    }
    ~ContrastTheme() {
        if (changed_) apply(flags_);
    }
    void changed(bool enabled) {
        changed_ = true;
        const auto desired = enabled ? flags_ | HCF_HIGHCONTRASTON : flags_ & ~HCF_HIGHCONTRASTON;
        check(apply(desired), "Apply the Windows contrast theme setting");
        ULONGLONG started{};
        check(await([&] {
            if (active() != enabled) { started = 0; return false; }
            if (!started) started = GetTickCount64();
            return GetTickCount64() - started >= 600;
        }), "Wait for the Windows contrast theme to settle");
        std::printf("Windows high contrast active=%d (requested=%d)\n", active(), enabled);
    }
    static bool active() {
        HIGHCONTRASTW state{sizeof(state)};
        check(SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(state), &state, 0), "Read the current Windows contrast state");
        if (state.lpszDefaultScheme) LocalFree(state.lpszDefaultScheme);
        return (state.dwFlags & HCF_HIGHCONTRASTON) != 0;
    }
private:
    bool apply(DWORD flags) {
        HIGHCONTRASTW theme{sizeof(theme), flags, scheme_.empty() ? nullptr : scheme_.data()};
        return SystemParametersInfoW(SPI_SETHIGHCONTRAST, sizeof(theme), &theme, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE) != FALSE;
    }
    DWORD flags_{};
    std::wstring scheme_;
    bool changed_{};
};

std::wstring accessible_action(HWND window) {
    IAccessible* accessible{};
    if (FAILED(AccessibleObjectFromWindow(window, OBJID_CLIENT, IID_IAccessible,
                                          reinterpret_cast<void**>(&accessible)))) return {};
    VARIANT self{};
    self.vt = VT_I4;
    self.lVal = CHILDID_SELF;
    BSTR label{};
    accessible->get_accName(self, &label);
    accessible->Release();
    std::wstring value = label ? std::wstring(label, SysStringLen(label)) : std::wstring();
    SysFreeString(label);
    return value;
}

bool is_dark(HWND button) {
    return SendMessageW(button, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

void tab_to(HWND window, HWND button) {
    check(button && IsWindowEnabled(button), "Find the enabled appearance control");
    for (int i = 0; i < 38 && focused(window) != button; ++i) {
        press(VK_TAB);
        Sleep(60);
    }
    check(focused(window) == button, "Tab reaches the appearance control on the foreground desktop");
}

void check_result(HWND window, ContrastTheme& theme, const char* caption) {
    check(window && GetForegroundWindow() == window, "Keep the result window in the foreground");
    const auto toggle = theme_button(window);
    check(toggle, "Find the result window's Dark mode control");
    std::printf("%s appearance control: system contrast=%d enabled=%d checked=%d\n", caption, ContrastTheme::active(),
                IsWindowEnabled(toggle) != FALSE, is_dark(toggle));
    check(await([&] { return IsWindowEnabled(toggle) && is_dark(toggle); }), "The open window uses the saved dark appearance");
    const HWND editor = FindWindowExW(window, nullptr, L"EDIT", nullptr);
    check(editor, "Find the native result text field");
    const auto original = content(editor);
    tab_to(window, toggle);
    const auto next = GetNextDlgTabItem(window, toggle, FALSE);
    check(next && next != toggle, "Find the next visible action in the native Tab order");
    theme.changed(true);
    check(await([&] { return !IsWindowEnabled(toggle) && !is_dark(toggle) && focused(window) == next; }),
          "Focus moves to the next action when contrast mode disables appearance");
    check(content(editor) == original, "The theme switch preserves the editor text");
    std::printf("%s preserved text and keyboard focus in the Windows contrast theme.\n", caption);
    theme.changed(false);
    check(await([&] { return IsWindowEnabled(toggle) && is_dark(toggle); }),
          "Restore the saved dark appearance after leaving contrast mode");
    check(content(editor) == original, "Leaving contrast mode preserves the editor text");
}
} // namespace

int main() {
    try {
        wchar_t hosted[16]{};
        check(GetEnvironmentVariableW(L"RUNNER_ENVIRONMENT", hosted, std::size(hosted)) == 13 &&
              std::wstring_view(hosted) == L"github-hosted", "Require a disposable hosted runner");
        check(SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2), "Enable per-monitor DPI awareness");
        check(!FindWindowW(L"WSnip.TrayHost", nullptr), "Start on a clean input desktop");
        check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)), "Initialize accessibility queries");
        struct ComLifetime { ~ComLifetime() { CoUninitialize(); } } com;
        SavedRegistry registry;
        registry.number(L"Language", 2);
        registry.number(L"Appearance", 2);
        registry.number(L"AutoSnap", 0);
        registry.number(L"TextTranslationPinned", 1);
        registry.number(L"OcrWindowPinned", 1);
        registry.number(L"OcrPresentation", 2);
        registry.number(L"CheckForUpdatesOnOpen", 0);
        Screen screen;
        ContrastTheme theme;
        screen.show(L"12 + 34 = 46");
        wchar_t startup[] = L"WSnip.exe --ocr";
        Child app(startup, true);
        const auto pid = app.process.dwProcessId;
        HWND overlay{};
        const auto wait_for_overlay = [&] {
            overlay = owned_window(L"WSnip.Selection", pid);
            return overlay && GetForegroundWindow() == overlay;
        };
        check(await(wait_for_overlay), "Focus the OCR selection");
        drag(screen);
        HWND review{};
        check(await([&] { review = ocr_review(pid); return contains(review, L"46") && GetForegroundWindow() == review; }),
              "Recognize the screenshot in the review window");
        ShowWindow(screen.window, SW_HIDE);
        check_result(review, theme, "OCR review");
        check(PostMessageW(review, WM_CLOSE, 0, 0) && await([&] { return !IsWindow(review); }), "Release OCR review");

        wchar_t translate_args[] = L"WSnip.exe --translate";
        Child translate(translate_args, false);
        HWND text{};
        check(await([&] { text = owned_window(L"WSnip.Translate", pid); return text && GetForegroundWindow() == text; }), "Open text translation");
        const auto source = FindWindowExW(text, nullptr, L"EDIT", nullptr);
        check(source && SendMessageW(source, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L"A local contrast test.")), "Enter isolated source text");
        check_result(text, theme, "Text translation");
        check(PostMessageW(text, WM_CLOSE, 0, 0) && await([&] { return !IsWindow(text); }), "Release text translation");

        screen.show(L"12 + 34 = 46");
        wchar_t pin_args[] = L"WSnip.exe --pin";
        Child pin(pin_args, false);
        check(await(wait_for_overlay), "Focus the pin selection");
        const auto canvas = accessible_action(overlay);
        check(!canvas.empty(), "Read the accessible name of the screenshot canvas");
        drag(screen);
        press(VK_TAB);
        std::wstring first_action;
        check(await([&] { first_action = accessible_action(overlay); return !first_action.empty() && first_action != canvas; }),
              "Tab reaches a tool after selection");
        theme.changed(true);
        check(GetForegroundWindow() == overlay && focused(overlay) == overlay && accessible_action(overlay) == first_action,
              "Keep the focused screenshot tool when enabling contrast");
        press(VK_TAB);
        std::wstring next_action;
        check(await([&] { next_action = accessible_action(overlay); return !next_action.empty() && next_action != first_action; }),
              "Reach the next tool with contrast enabled");
        theme.changed(false);
        check(GetForegroundWindow() == overlay && focused(overlay) == overlay && accessible_action(overlay) == next_action,
              "Keep the focused screenshot tool when disabling contrast");
        std::puts("Open screenshot toolbar retained its accessible focus and keyboard navigation across both theme changes.");
        check(PostMessageW(overlay, WM_CLOSE, 0, 0) && await([&] { return !IsWindow(overlay); }), "Close the pin selection");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s (Win32 error %lu)\n", error.what(), GetLastError());
        return 1;
    }
}
