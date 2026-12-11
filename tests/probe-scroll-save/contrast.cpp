#include <windows.h>
#include <dwmapi.h>

#include <array>
#include <cstdint>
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

HWND theme_button(HWND window) { return FindWindowExW(window, nullptr, L"BUTTON", L"Dark mode"); }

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
        if (state.lpszDefaultScheme) scheme_ = state.lpszDefaultScheme;
        for (size_t i = 0; i < indices.size(); ++i) colors_[i] = GetSysColor(indices[i]);
        check(!(flags_ & HCF_HIGHCONTRASTON), "Start with the runner's normal contrast mode");
    }
    ~ContrastTheme() {
        if (changed_) {
            apply(flags_);
            SetSysColors(static_cast<int>(indices.size()), indices.data(), colors_.data());
        }
    }
    void changed(bool enabled) {
        changed_ = true;
        check(apply(flags_ | (enabled ? HCF_HIGHCONTRASTON : 0)), "Apply the Windows contrast theme setting");
        check(await([&] {
            HIGHCONTRASTW current{sizeof(current)};
            return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(current), &current, 0) &&
                ((current.dwFlags & HCF_HIGHCONTRASTON) != 0) == enabled;
        }), "Confirm that Windows switched contrast mode");
        if (enabled) {
            check(SetSysColors(static_cast<int>(indices.size()), indices.data(), high_colors.data()), "Supply distinct test system colors");
        } else {
            check(SetSysColors(static_cast<int>(indices.size()), indices.data(), colors_.data()), "Restore the original system colors");
        }
        DwmFlush();
    }
    static constexpr std::array indices{COLOR_WINDOW, COLOR_WINDOWTEXT, COLOR_HIGHLIGHT, COLOR_HIGHLIGHTTEXT};
    static constexpr std::array<COLORREF, 4> high_colors{RGB(49, 18, 73), RGB(252, 240, 198), RGB(157, 239, 247), RGB(28, 10, 49)};
private:
    bool apply(DWORD flags) {
        HIGHCONTRASTW theme{sizeof(theme), flags, scheme_.empty() ? nullptr : scheme_.data()};
        return SystemParametersInfoW(SPI_SETHIGHCONTRAST, sizeof(theme), &theme, SPIF_SENDCHANGE) != FALSE;
    }
    DWORD flags_{};
    std::wstring scheme_;
    bool changed_{};
    std::array<COLORREF, indices.size()> colors_{};
};

size_t count_color(HWND window, COLORREF chosen) {
    RECT bounds{};
    check(GetClientRect(window, &bounds), "Read the foreground client area");
    POINT origin{};
    check(ClientToScreen(window, &origin), "Locate the foreground client area");
    const auto display = GetDC(nullptr);
    const auto memory = CreateCompatibleDC(display);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = bounds.right;
    info.bmiHeader.biHeight = -bounds.bottom;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* raw{};
    const auto dib = CreateDIBSection(display, &info, DIB_RGB_COLORS, &raw, nullptr, 0);
    const auto old = SelectObject(memory, dib);
    const bool ok = display && memory && dib && raw && BitBlt(memory, 0, 0, bounds.right, bounds.bottom, display, origin.x, origin.y, SRCCOPY);
    size_t count{};
    if (ok) {
        GdiFlush();
        const auto expected = (uint32_t(GetRValue(chosen)) << 16) | (uint32_t(GetGValue(chosen)) << 8) | GetBValue(chosen);
        const auto* pixels = static_cast<uint32_t*>(raw);
        for (size_t i = 0, n = size_t(bounds.right) * bounds.bottom; i < n; ++i) if ((pixels[i] & 0xffffff) == expected) ++count;
    }
    if (old && old != HGDI_ERROR) SelectObject(memory, old);
    if (dib) DeleteObject(dib);
    if (memory) DeleteDC(memory);
    if (display) ReleaseDC(nullptr, display);
    check(ok, "Read the foreground window pixels");
    return count;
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
    const HWND editor = FindWindowExW(window, nullptr, L"EDIT", nullptr);
    check(editor, "Find the native result text field");
    const auto original = content(editor);
    tab_to(window, toggle);
    const auto next = GetNextDlgTabItem(window, toggle, FALSE);
    check(next && next != toggle, "Find the next visible action in the native Tab order");
    theme.changed(true);
    check(await([&] { return !IsWindowEnabled(toggle) && focused(window) == next; }), "Focus moves to the next action when contrast mode disables appearance");
    check(await([&] { return count_color(window, ContrastTheme::high_colors[0]) > 600; }), "The visible result window uses the system background");
    check(content(editor) == original, "The theme switch preserves the editor text");
    std::printf("%s preserved text and keyboard focus in the Windows contrast theme.\n", caption);
    theme.changed(false);
    check(await([&] { return IsWindowEnabled(toggle); }), "Restore the appearance control after leaving contrast mode");
}
} // namespace

int main() {
    try {
        wchar_t hosted[16]{};
        check(GetEnvironmentVariableW(L"RUNNER_ENVIRONMENT", hosted, std::size(hosted)) == 13 &&
              std::wstring_view(hosted) == L"github-hosted", "Require a disposable hosted runner");
        check(SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2), "Enable per-monitor DPI awareness");
        check(!FindWindowW(L"WSnip.TrayHost", nullptr), "Start on a clean input desktop");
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
        wchar_t startup[] = L"WSnip.exe --pin";
        Child app(startup, true);
        const auto pid = app.process.dwProcessId;
        HWND overlay{};
        check(await([&] {
            overlay = owned_window(L"WSnip.Selection", pid);
            return overlay && GetForegroundWindow() == overlay;
        }), "Focus the initial overlay");
        drag(screen);
        check(await([&] { return IsWindow(overlay) && count_color(overlay, RGB(38, 43, 53)) > 600; }), "Draw the original dark toolbar");
        press(VK_TAB);
        theme.changed(true);
        check(await([&] { return count_color(overlay, ContrastTheme::high_colors[0]) > 600 &&
                                count_color(overlay, ContrastTheme::high_colors[2]) > 80; }), "Repaint the toolbar of the already open screenshot with system colors");
        check(GetForegroundWindow() == overlay && focused(overlay) == overlay, "Keep the screenshot keyboard input after the system theme change");
        theme.changed(false);
        check(await([&] { return count_color(overlay, RGB(38, 43, 53)) > 600; }), "Restore the saved dark toolbar without reopening");
        std::puts("Open screenshot toolbar followed the Windows system colors in both directions.");
        check(PostMessageW(overlay, WM_CLOSE, 0, 0) && await([&] { return !IsWindow(overlay); }), "Close the pin selection");
        screen.show(L"12 + 34 = 46");
        wchar_t ocr_args[] = L"WSnip.exe --ocr";
        Child ocr(ocr_args, false);
        check(await([&] { return GetForegroundWindow() == owned_window(L"WSnip.Selection", pid) && GetForegroundWindow(); }), "Open the OCR selection in the foreground");
        drag(screen);
        HWND review{};
        check(await([&] { review = ocr_review(pid); return contains(review, L"46") && GetForegroundWindow() == review; }), "Recognize the screenshot in the review window");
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
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s (Win32 error %lu)\n", error.what(), GetLastError());
        return 1;
    }
}
