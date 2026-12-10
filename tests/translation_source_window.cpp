#include "loopback_http.hpp"

#include "win/screen.hpp"
#include "win/service_json.hpp"
#include "win/translate_window.hpp"

#include <cstdio>
#include <oleacc.h>

namespace {
using namespace wsnip;
using namespace wsnip::tests;
using namespace wsnip::win;
using namespace std::chrono_literals;

struct Registry {
    HKEY key{};
    std::wstring path = L"Software\\WSnip-SourceFormatTest-" + std::to_wstring(GetCurrentProcessId());
    void isolate() {
        check(RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &key, nullptr) == ERROR_SUCCESS &&
              RegOverridePredefKey(HKEY_CURRENT_USER, key) == ERROR_SUCCESS, "Isolate text translation preferences");
    }
    ~Registry() {
        RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
        if (key) RegCloseKey(key);
        RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str());
    }
};

bool until(TranslateWindow& panel, auto condition) {
    const auto deadline = GetTickCount64() + 5500;
    do {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (panel.route(message)) continue;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (condition()) return true;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
    } while (GetTickCount64() < deadline);
    return false;
}

std::wstring text(HWND control) {
    std::wstring value(static_cast<size_t>(GetWindowTextLengthW(control)) + 1, L'\0');
    value.resize(GetWindowTextW(control, value.data(), static_cast<int>(value.size())));
    return value;
}

void edit(HWND control, const wchar_t* value) {
    SendMessageW(control, EM_SETSEL, 0, -1);
    SendMessageW(control, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(value));
}

void key(WORD code) {
    INPUT events[2]{};
    for (auto& event : events) { event.type = INPUT_KEYBOARD; event.ki.wVk = code; }
    events[1].ki.dwFlags = KEYEVENTF_KEYUP;
    check(SendInput(2, events, sizeof(INPUT)) == 2, "Send keyboard input to the text window");
}

HWND named_button(HWND panel, const wchar_t* label) {
    const auto control = FindWindowExW(panel, nullptr, L"BUTTON", label);
    check(control && (GetWindowLongPtrW(control, GWL_STYLE) & WS_VISIBLE), "Find native formatting control");
    ComPtr<IAccessible> accessible;
    check(SUCCEEDED(AccessibleObjectFromWindow(control, OBJID_CLIENT, IID_IAccessible,
          reinterpret_cast<void**>(accessible.GetAddressOf()))), "Read native accessible control");
    VARIANT self{};
    self.vt = VT_I4;
    self.lVal = CHILDID_SELF;
    BSTR name{};
    accessible->get_accName(self, &name);
    const bool matches = name && std::wstring_view(name) == label;
    SysFreeString(name);
    check(matches, "Expose the localized control name to screen readers");
    return control;
}

void check_layout(HWND panel, HWND merge, HWND split, HWND source, int dpi) {
    RECT frame{};
    GetWindowRect(panel, &frame);
    const RECT scaled{frame.left, frame.top, frame.left + MulDiv(645, dpi, 96), frame.top + MulDiv(410, dpi, 96)};
    SendMessageW(panel, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&scaled));
    RECT a{}, b{}, field{}, overlap{};
    GetWindowRect(merge, &a); GetWindowRect(split, &b); GetWindowRect(source, &field);
    check(!IntersectRect(&overlap, &a, &b) && !IntersectRect(&overlap, &b, &field) && b.right <= field.right &&
          field.bottom - field.top >= MulDiv(30, dpi, 96), "Fit source tools at the minimum width and keep the source usable");
    for (const auto control : {merge, split}) {
        auto dc = GetDC(control);
        const auto old = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(control, WM_GETFONT, 0, 0)));
        const auto label = text(control);
        SIZE size{}; GetTextExtentPoint32W(dc, label.data(), static_cast<int>(label.size()), &size);
        SelectObject(dc, old); ReleaseDC(control, dc);
        RECT client{}; GetClientRect(control, &client);
        check(client.right >= size.cx + MulDiv(8, dpi, 96) && client.bottom > size.cy, "Keep the entire control caption visible");
    }
}

LoopbackHttp::Exchange translation(std::wstring_view source, std::atomic<bool>* finish_stream = nullptr) {
    const auto expected = "{\"role\":\"user\",\"content\":" + quote_json_utf8(utf8_from_wide(source)) + '}';
    return {[finish_stream](SOCKET client) {
        if (finish_stream) {
            write_all(client, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n");
            write_all(client, "data: {\"choices\":[{\"delta\":{\"content\":\"Old partial\"}}]}\n\n");
            for (int i = 0; i < 600 && !finish_stream->load(); ++i) std::this_thread::sleep_for(10ms);
            write_all(client, "data: [DONE]\n\n");
        } else {
            write_all(client, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n");
            write_all(client, R"({"choices":[{"message":{"content":"Updated translation"}}]})");
        }
    }, [expected](std::string_view request) { return request.find(expected) != request.npos; }};
}

void exercise(HWND owner, bool keyboard) {
    constexpr auto pdf = L"This is a broken\r\nline from a PDF.\r\n\r\nSecond para-\r\ngraph here.";
    constexpr auto merged = L"This is a broken line from a PDF.\r\n\r\nSecond paragraph here.";
    constexpr auto changed = L"fetchUserProfile_v2\r\nHTTPRequest-handler";
    constexpr auto split_text = L"fetch User Profile v2\r\nHTTP Request handler";
    std::atomic<bool> finish_stream{};
    LoopbackHttp server(std::vector{translation(merged), translation(pdf), translation(merged), translation(changed),
                                    translation(split_text), translation(pdf, &finish_stream), translation(merged)});
    Preferences prefs;
    prefs.language = Language::English;
    prefs.translation_profiles.entries.front().connection = {true, server.origin() + L"/v1/chat/completions", L"fixture"};
    TranslationHistory history;
    {
        TranslateWindow panel(owner, prefs, &history);
        check(panel.open(nullptr, {120, 120}), "Open the native translation window");
        const auto window = panel.window();
        const auto source = FindWindowExW(window, nullptr, L"EDIT", nullptr);
        const auto result = GetNextDlgTabItem(window, named_button(window, L"Read source"), FALSE);
        const auto merge = named_button(window, L"Merge lines"), split = named_button(window, L"Split identifiers");
        const auto copy = named_button(window, L"Copy translation");
        const auto run = FindWindowExW(window, FindWindowExW(window, nullptr, L"BUTTON", L"Translate"), L"BUTTON", L"Translate");
        check(run && source && GetNextDlgTabItem(window, source, FALSE) == merge && GetNextDlgTabItem(window, merge, FALSE) == split,
              "Tab from source to merge and split");
        const auto expect = [&](size_t requests, std::wstring_view value) {
            check(until(panel, [&] { return server.request_count() == requests && IsWindowEnabled(copy) &&
                                           text(run) == L"Translate" && text(source) == value; }), "Submit and finish the exact displayed source");
        };
        const auto click = [](HWND button) { SendMessageW(button, BM_CLICK, 0, 0); };
        edit(source, pdf);
        if (keyboard) {
            SetFocus(source); key(VK_TAB);
            check(until(panel, [&] { return GetFocus() == merge; }), "Tab reaches merge on the desktop");
            key(VK_SPACE);
        } else click(merge);
        expect(1, merged);
        check(SendMessageW(merge, BM_GETCHECK, 0, 0) == BST_CHECKED, "Expose the merge toggle state");
        click(merge); expect(2, pdf);
        click(merge); expect(3, merged);
        edit(source, changed);
        check(!IsWindowEnabled(copy), "Editing invalidates the previous result");
        click(merge); expect(4, changed);
        if (keyboard) {
            SetFocus(merge); key(VK_TAB);
            check(until(panel, [&] { return GetFocus() == split; }), "Tab reaches code splitting on the desktop");
            key(VK_SPACE);
        } else click(split);
        expect(5, split_text);
        click(split);
        check(IsWindowEnabled(copy), "Already split identifiers keep the completed translation");
        std::wstring long_identifier;
        for (int i = 0; i < 2600; ++i) long_identifier += L"aBaB";
        edit(source, long_identifier.c_str()); click(split);
        check(text(source) == long_identifier && text(run) == L"Translate", "Preserve all source text when splitting would exceed the limit");
        history.clear();
        edit(source, pdf); click(run);
        check(until(panel, [&] { return server.request_count() == 6 && text(result) == L"Old partial"; }),
              "Display a partial response from the slow request");
        click(merge); click(merge); click(merge);
        finish_stream = true;
        check(!IsWindowEnabled(copy) && text(result).empty(), "Clear the stale translation while restarting");
        expect(7, merged);
        check(history.entries().size() == 1 && history.entries().front().source == merged &&
              history.entries().front().results.front().text == L"Updated translation", "Discard stale results and save only the last requested format");
        check_layout(window, merge, split, source, 96);
        check_layout(window, merge, split, source, 144);
    }
    Preferences reopened;
    reopened.load();
    reopened.language = Language::Chinese;
    TranslateWindow panel(owner, reopened);
    check(panel.open(nullptr, {120, 120}), "Reopen with persisted preferences");
    const auto merge = named_button(panel.window(), L"合并断行"), split = named_button(panel.window(), L"拆分标识符");
    check(SendMessageW(merge, BM_GETCHECK, 0, 0) == BST_CHECKED, "Reload only the formatting preference in a new window");
    check_layout(panel.window(), merge, split, FindWindowExW(panel.window(), nullptr, L"EDIT", nullptr), 144);
}
} // namespace

int main(int argc, char**) {
    const bool keyboard = argc > 1;
    if (keyboard && !GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0)) return 77;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(OleInitialize(nullptr))) return 1;
    struct Ole { ~Ole() { OleUninitialize(); } } ole;
    WSADATA sockets{};
    if (WSAStartup(MAKEWORD(2, 2), &sockets)) return 1;
    struct Wsa { ~Wsa() { WSACleanup(); } } wsa;
    try {
        Registry registry; registry.isolate();
        check(set_result_window_pinned(ResultWindowKind::TextTranslation, true), "Keep the isolated test panel open");
        const auto owner = CreateWindowExW(0, L"STATIC", L"WSnip test", WS_OVERLAPPED, 0, 0, 10, 10, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        check(owner != nullptr, "Create the test owner");
        exercise(owner, keyboard);
        DestroyWindow(owner);
        std::puts("Translation source formatting, restore, streaming restart, accessibility, bounded input and persistence passed");
    } catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
