#include "language_picker_fixture.hpp"
#include "hosted-desktop/synthetic_view.hpp"
#include "result_picker_layout.hpp"

#include "win/screen.hpp"
#include "win/language_picker.hpp"
#include "win/messages.hpp"
#include "win/result_window_frame.hpp"
#include "win/service_json.hpp"
#include "win/translate_window.hpp"
#include "win/translation_direction.hpp"
#include "win/translation_selection.hpp"

#include <cstdio>
#include <fstream>
#include <oleacc.h>

void rich_edit_undo_tests();
void translation_window_layout_tests(HWND owner);
void translation_parallel_layout_tests(HWND panel, HWND source, HWND output, HWND definition);

namespace {
using namespace wsnip;
using namespace wsnip::tests;
using namespace wsnip::win;
using namespace std::chrono_literals;

void source_privacy_cases() {
    for (const auto path : {LR"(C:\Tools\BITWARDEN.Exe)", L"1Password.exe", L"AgileBits.OnePassword.Desktop.exe",
             L"Dashlane.exe", L"Enpass.exe", L"KeePass.exe", L"KeePassXC.exe", L"LastPass.exe", L"CredentialUIBroker.exe"})
        check(private_translation_image(path), "Apply vault privacy to normal edit fields as well as password fields");
    for (const auto path : {LR"(C:\KeePassXC.exe\editor.exe)", L"NotKeePassXC.exe", L"msedge.exe", L"notepad.exe"})
        check(!private_translation_image(path), "Match only the full executable filename, independent of its folder");
    check(!allows_external_text(0) && !allows_external_text(MAXDWORD), "Skip a text source if its owner cannot be identified");
}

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

int font_height(HWND control) {
    LOGFONTW font{};
    const auto handle = reinterpret_cast<HFONT>(SendMessageW(control, WM_GETFONT, 0, 0));
    check(GetObjectW(handle, sizeof(font), &font) != 0, "Read the editor font");
    return -font.lfHeight;
}

void key(WORD code, WORD modifier = 0) {
    INPUT events[4]{};
    UINT count = 0;
    const auto add = [&](WORD vk, DWORD flags) {
        events[count].type = INPUT_KEYBOARD;
        events[count].ki.wVk = vk;
        events[count++].ki.dwFlags = flags;
    };
    if (modifier) add(modifier, 0);
    add(code, 0);
    add(code, KEYEVENTF_KEYUP);
    if (modifier) add(modifier, KEYEVENTF_KEYUP);
    check(SendInput(count, events, sizeof(INPUT)) == count, "Send keyboard input to the text window");
}

HWND named_button(HWND panel, const wchar_t* label) {
    const auto control = FindWindowExW(panel, nullptr, L"BUTTON", label);
    check(control && (GetWindowLongPtrW(control, GWL_STYLE) & WS_VISIBLE), "Find native formatting control");
    ComPtr<IAccessible> accessible;
    check(SUCCEEDED(AccessibleObjectFromWindow(control, static_cast<DWORD>(OBJID_CLIENT), IID_IAccessible,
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

void check_layout(HWND panel, HWND merge, HWND split, HWND source, int dpi, int width = 645) {
    RECT frame{};
    GetWindowRect(panel, &frame);
    const RECT scaled{frame.left, frame.top, frame.left + MulDiv(width, dpi, 96), frame.top + MulDiv(410, dpi, 96)};
    SendMessageW(panel, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&scaled));
    RECT a{}, b{}, field{}, overlap{};
    GetWindowRect(merge, &a); GetWindowRect(split, &b); GetWindowRect(source, &field);
    check(!IntersectRect(&overlap, &a, &b) && !IntersectRect(&overlap, &b, &field) && b.right <= field.right &&
          field.bottom - field.top >= MulDiv(30, dpi, 96), "Fit source tools at the minimum width and keep the source usable");
    const auto from = FindWindowExW(panel, nullptr, L"COMBOBOX", nullptr);
    const auto swap = GetNextDlgTabItem(panel, from, FALSE);
    const auto to = FindWindowExW(panel, from, L"COMBOBOX", nullptr);
    RECT first{}, middle{}, last{}, bounds{};
    GetWindowRect(from, &first); GetWindowRect(swap, &middle); GetWindowRect(to, &last); GetWindowRect(panel, &bounds);
    check(GetNextDlgTabItem(panel, swap, FALSE) == to && first.right <= middle.left && middle.right <= last.left &&
          first.left > bounds.left && last.right < bounds.right && first.top == last.top && middle.top == first.top,
          "Keep both language pickers and the swap button in reading and tab order");
    for (const auto control : {merge, split, swap}) {
        auto dc = GetDC(control);
        const auto old = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(control, WM_GETFONT, 0, 0)));
        const auto label = text(control);
        SIZE size{}; GetTextExtentPoint32W(dc, label.data(), static_cast<int>(label.size()), &size);
        SelectObject(dc, old); ReleaseDC(control, dc);
        RECT client{}; GetClientRect(control, &client);
        check(client.right >= size.cx + MulDiv(8, dpi, 96) && client.bottom > size.cy, "Keep the entire control caption visible");
    }
}

LoopbackHttp::Exchange translation(std::wstring_view source, std::atomic<bool>* finish_stream = nullptr,
                                   std::wstring_view answer = L"Updated translation") {
    const auto expected = "{\"role\":\"user\",\"content\":" + quote_json_utf8(utf8_from_wide(source)) + '}';
    const auto body = "{\"choices\":[{\"message\":{\"content\":" + quote_json_utf8(utf8_from_wide(answer)) + "}}]}";
    return {[finish_stream, body](SOCKET client) {
        if (finish_stream) {
            write_all(client, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n");
            write_all(client, "data: {\"choices\":[{\"delta\":{\"content\":\"Old partial\"}}]}\n\n");
            for (int i = 0; i < 600 && !finish_stream->load(); ++i) std::this_thread::sleep_for(10ms);
            write_all(client, "data: [DONE]\n\n");
        } else {
            write_all(client, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n");
            write_all(client, body);
        }
    }, [expected](std::string_view request) { return request.find(expected) != request.npos; }};
}

Rect window_bounds(HWND window) {
    RECT bounds{};
    check(GetWindowRect(window, &bounds), "Measure a text translation window");
    return rect(bounds);
}

struct TestDictionary {
    wchar_t name[MAX_PATH]{};
    void install() {
        wchar_t directory[MAX_PATH]{};
        const auto length = GetTempPathW(MAX_PATH, directory);
        check(length > 0 && length < MAX_PATH && GetTempFileNameW(directory, L"dic", 0, name), "Create the dictionary fixture");
        std::ofstream file(std::filesystem::path{name}, std::ios::binary | std::ios::trunc);
        file << "Compare\t/kəmˈpeə/\tinspect differences\n"
                "serendipity\t/ˌserənˈdipədē/\tnoun the occurrence and development of events by chance in a happy or beneficial way.\n";
        file.close();
        check(file && store_local_dictionary_path(name), "Register the fixture in the isolated profile");
    }
    ~TestDictionary() {
        store_local_dictionary_path({});
        if (*name) DeleteFileW(name);
    }
};

void text_height_cases(HWND owner, bool chinese, bool views) {
    constexpr auto kind = ResultWindowKind::TextTranslation;
    // Registry::isolate redirected HKCU to this process's temporary test key.
    const auto reset = [] {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, L"Software\\WSnip", L"TextTranslationFrameV1");
        check(!load_result_window_frame(ResultWindowKind::TextTranslation), "Start from an unmodified text window");
    };
    reset();
    TestDictionary dictionary;
    dictionary.install();
    constexpr auto sentence = L"When is the library open?";
    constexpr auto word = L"serendipity";
    constexpr auto meaning = L"机缘巧合；意外发现珍奇事物的运气。";
    std::wstring original = L"Library schedule";
    std::wstring translated = L"图书馆开放时间";
    for (int i = 1; i <= 16; ++i) {
        original += L"\r\nReading room " + std::to_wstring(i) + L" is open from nine until five.";
        translated += L"\n第 " + std::to_wstring(i) + L" 阅览室，上午九点至下午五点。";
    }
    LoopbackHttp server(std::vector{translation(sentence, nullptr, translated), translation(word, nullptr, meaning)});
    Preferences prefs;
    prefs.language = chinese ? Language::Chinese : Language::English;
    prefs.appearance = chinese ? Appearance::Dark : Appearance::Light;
    prefs.surface_style = SurfaceStyle::Classic;
    auto& service = prefs.translation_profiles.entries.front();
    service.name = prefs.label(L"本地示例", L"Local sample");
    service.connection = {true, server.origin() + L"/v1/chat/completions", L"fixture"};
    TranslationHistory history;
    TranslateWindow panel(owner, prefs, &history);
    check(panel.open(nullptr, {120, 120}), "Open a new text window");
    const auto window = panel.window();
    const auto dpi = static_cast<int>(GetDpiForWindow(window));
    const auto unit = [dpi](int n) { return MulDiv(n, dpi, 96); };
    const auto area = work_area({120, 120});
    const auto source = FindWindowExW(window, nullptr, L"EDIT", nullptr);
    const auto result = GetNextDlgTabItem(window, named_button(window, prefs.label(L"朗读原文", L"Read source")), FALSE);
    const auto caption = prefs.label(L"翻译", L"Translate");
    const auto run = FindWindowExW(window, FindWindowExW(window, nullptr, L"BUTTON", caption), L"BUTTON", caption);
    check(source && result && run, "Find the default translation controls");
    const auto settle = [&] {
        check(until(panel, [] { return true; }), "Apply pending layout changes");
    };
    const auto snapshot = [&](const wchar_t* label) {
        if (!views) return;
        check(until(panel, [&] { return GetForegroundWindow() == window; }), "The text fixture owns the foreground");
        desktop_test::save_view(window, std::wstring(chinese ? L"zh-dark-" : L"en-light-") + label);
    };
    edit(source, sentence);
    settle();
    const auto compact = window_bounds(window), input = window_bounds(source), output = window_bounds(result);
    check(input.bottom < output.top && compact.width() <= unit(466), "Open with two stacked cards");
    snapshot(L"first-text");
    if (chinese) SendMessageW(source, WM_IME_STARTCOMPOSITION, 0, 0);
    edit(source, original.c_str());
    settle();
    if (chinese) {
        check(window_bounds(window) == compact, "Keep the palette still during input method composition");
        SendMessageW(source, WM_IME_ENDCOMPOSITION, 0, 0);
        settle();
    }
    const auto expanded = window_bounds(window);
    if (area.height() >= unit(600)) {
        check(expanded.height() > compact.height() + unit(40) && window_bounds(source).height() > input.height() + unit(40),
              "A long source must grow the compact window and its input card");
    }
    check(intersect(area, expanded) == expanded && expanded.width() == compact.width() &&
          window_bounds(source).height() <= unit(168) && (GetWindowLongPtrW(source, GWL_STYLE) & WS_VSCROLL),
          "Keep the long input bounded, scrollable and on screen");
    snapshot(L"long-source");
    edit(source, sentence);
    settle();
    check(window_bounds(window).height() == compact.height(), "Return to the short source height");
    SendMessageW(run, BM_CLICK, 0, 0);
    check(until(panel, [&] { return history.entries().size() == 1 && GetWindowTextLengthW(result) > 0; }),
          "Receive the tall fixture through the isolated service");
    settle();
    const auto complete = window_bounds(window);
    if (area.height() >= unit(600)) {
        check(complete.height() > compact.height() + unit(66) && window_bounds(result).height() > output.height() + unit(66) &&
              window_bounds(source).height() <= input.height() + unit(6), "Allocate long translations to the output card");
    }
    check(intersect(area, complete) == complete && complete.height() <= unit(680) &&
          text(source) == sentence && server.request_count() == 1, "Fit a result without another request");
    if (!high_contrast() && area.height() >= unit(850) && dpi == 96) {
        SCROLLINFO info{};
        info.cbSize = sizeof(info);
        info.fMask = SIF_RANGE | SIF_PAGE;
        check(!(GetWindowLongPtrW(result, GWL_STYLE) & WS_VSCROLL) ||
              (GetScrollInfo(result, SB_VERT, &info) && info.nMax <= static_cast<int>(info.nPage)),
              "Use the actual Chinese line spacing before making the translation scroll");
        const auto from = FindWindowExW(window, nullptr, L"COMBOBOX", nullptr);
        const auto to = FindWindowExW(window, from, L"COMBOBOX", nullptr);
        const auto services = FindWindowExW(window, to, L"COMBOBOX", nullptr);
        check(window_bounds(from).top == window_bounds(services).top, "Fit short selectors on one line at the default width");
        for (auto combo : {from, to, services}) check_picker_width(combo, dpi);
    }
    snapshot(L"long-result");
    SendMessageW(named_button(window, prefs.label(L"清空", L"Clear")), BM_CLICK, 0, 0);
    settle();
    check(window_bounds(window).height() == compact.height(), "Shrink the cleared window");
    edit(source, word);
    SendMessageW(run, BM_CLICK, 0, 0);
    const auto definition = FindWindowExW(window, source, L"EDIT", nullptr);
    check(until(panel, [&] { return history.entries().size() == 2 && text(result) == meaning &&
          definition && text(definition).starts_with(L"noun the occurrence"); }), "Translate the dictionary sample");
    settle();
    check(window_bounds(source).bottom < window_bounds(definition).top &&
          window_bounds(definition).bottom < window_bounds(result).top &&
          SendMessageW(definition, EM_GETFIRSTVISIBLELINE, 0, 0) == 0, "Fit the word, first definition line and translation");
    snapshot(L"word-text");
    SendMessageW(named_button(window, prefs.label(L"收起释义", L"Hide definition")), BM_CLICK, 0, 0);
    settle();
    check(!(GetWindowLongPtrW(definition, GWL_STYLE) & WS_VISIBLE) && text(result) == meaning &&
          window_bounds(window).height() == compact.height() && server.request_count() == 2,
          "Closing a definition restores the small result without another request");
    const int next = dpi == 144 ? 96 : 144;
    const int height = MulDiv(compact.height(), next, dpi);
    const RECT scaled{area.left, area.bottom - height, area.left + MulDiv(compact.width(), next, dpi), area.bottom};
    SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(next, next), reinterpret_cast<LPARAM>(&scaled));
    edit(source, original.c_str());
    settle();
    check(intersect(window_bounds(window), area) == window_bounds(window), "Fit a long input near the new display's lower edge");
    SendMessageW(window, WM_CLOSE, 0, 0);
    check(!load_result_window_frame(kind), "A DPI transition and automatic height must not become a user preference");

    // Resize the next instance by hand. Both this window and a fresh instance must keep it.
    Rect manual{};
    for (const bool restore : {false, true}) {
        TranslateWindow fixed(owner, prefs);
        check(fixed.open(nullptr, {120, 120}), "Open a resizable text window");
        const auto handle = fixed.window();
        if (!restore) {
            RECT target{area.left, area.top, area.left + unit(490), area.top + std::min(unit(510), area.height())};
            SendMessageW(handle, WM_SIZING, WMSZ_BOTTOMRIGHT, reinterpret_cast<LPARAM>(&target));
            check(SetWindowPos(handle, nullptr, target.left, target.top, target.right - target.left, target.bottom - target.top,
                               SWP_NOZORDER | SWP_NOACTIVATE), "Set a manual frame");
            SendMessageW(handle, WM_EXITSIZEMOVE, 0, 0);
            manual = window_bounds(handle);
        }
        const auto field = FindWindowExW(handle, nullptr, L"EDIT", nullptr);
        for (const auto value : {original.c_str(), sentence}) {
            edit(field, value);
            check(until(fixed, [] { return true; }) && window_bounds(handle) == manual, "Honor the user-selected frame");
        }
        SendMessageW(handle, WM_CLOSE, 0, 0);
    }
    reset();
    std::puts("Compact input, tall result, dictionary, DPI and manual size passed.");
}

void hosted_translation_views(HWND owner) {
    check(desktop_test::hosted_view_desktop() && SetCursorPos(2, 2), "Require the hosted translation fixture desktop");
    constexpr auto sentence = L"The library closes at six on Friday. You can return books at the side entrance.";
    constexpr auto translated = L"图书馆本周五下午六点闭馆。你可以在侧门还书。";
    for (const bool chinese : {true, false}) {
        text_height_cases(owner, chinese, true);
        LoopbackHttp server(std::vector{translation(sentence, nullptr, translated)});
        Preferences prefs;
        prefs.language = chinese ? Language::Chinese : Language::English;
        prefs.appearance = chinese ? Appearance::Dark : Appearance::Light;
        prefs.surface_style = SurfaceStyle::Classic;
        auto& service = prefs.translation_profiles.entries.front();
        service.name = prefs.label(L"本地示例", L"Local sample");
        service.connection = {true, server.origin() + L"/v1/chat/completions", L"fixture"};
        TranslationHistory history;
        TranslateWindow panel(owner, prefs, &history);
        check(panel.open(nullptr, {140, 140}), "Open the text translation fixture");
        const auto window = panel.window();
        desktop_test::size_view(window, 840, 482);
        const auto source = FindWindowExW(window, nullptr, L"EDIT", nullptr);
        const auto result = GetNextDlgTabItem(window, named_button(window, prefs.label(L"朗读原文", L"Read source")), FALSE);
        check(source && result && until(panel, [&] { return GetForegroundWindow() == window; }), "Focus text translation");
        SetFocus(source);
        edit(source, sentence);
        check(GetFocus() == source && desktop_test::hosted_view_desktop(), "Send the shortcut only to our edit");
        key(VK_RETURN, VK_CONTROL);
        check(until(panel, [&] { return server.request_count() == 1 && text(result) == translated; }),
              "Ctrl+Enter translates through the isolated sample server");
        const std::wstring prefix = chinese ? L"zh-dark-" : L"en-light-";
        for (bool narrow : {false, true}) {
            if (narrow) desktop_test::size_view(window, 490, 565);
            const auto after = GetTickCount64() + 250;
            check(until(panel, [&] { return GetTickCount64() > after; }) && text(source) == sentence &&
                  text(result) == translated && server.request_count() == 1,
                  "Retain both texts at the new width without a second request");
            desktop_test::save_view(window, prefix + (narrow ? L"compact-text" : L"regular-text"));
        }
        SendMessageW(window, WM_CLOSE, 0, 0);
    }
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
        const auto dark = named_button(window, L"Dark mode");
        const auto pin = named_button(window, L"Keep on top");
        if (!high_contrast()) check(GetNextDlgTabItem(window, dark, FALSE) == pin, "Place appearance before pinning in the Tab order");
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
        if (!high_contrast()) {
            const auto expected = dark_appearance(prefs.appearance) ? Appearance::Light : Appearance::Dark;
            if (keyboard) {
                SetFocus(GetNextDlgTabItem(window, dark, TRUE));
                key(VK_TAB);
                check(until(panel, [&] { return GetFocus() == dark; }), "Tab reaches appearance on the desktop");
                key(VK_SPACE);
            } else click(dark);
            check(until(panel, [&] { return prefs.appearance == expected; }), "Choose the opposite appearance while streaming");
            SendMessageW(window, appearance_changed, 0, 0);
            Preferences saved;
            saved.load();
            check(saved.appearance == expected && text(source) == pdf && text(result) == L"Old partial" && !IsWindowEnabled(copy) &&
                  SendMessageW(dark, BM_GETCHECK, 0, 0) == (expected == Appearance::Dark ? BST_CHECKED : BST_UNCHECKED),
                  "Keep the source and active result while applying the saved appearance");
        }
        if (keyboard) {
            SetFocus(source);
            SendMessageW(source, EM_SETSEL, 2, 7);
            const auto original_height = font_height(source);
            key(VK_ADD, VK_CONTROL);
            check(until(panel, [&] { return font_height(source) > original_height; }) && font_height(result) == font_height(source),
                  "Apply numpad zoom to the text source and translation together");
            DWORD start{}, end{};
            SendMessageW(source, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
            check(start == 2 && end == 7 && text(source) == pdf && text(result) == L"Old partial" &&
                  GetFocus() == source && server.request_count() == 6, "Keep the editor and in-flight text while enlarging both panes");
        }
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
    named_button(panel.window(), L"互换语种");
    named_button(panel.window(), L"深色外观");
    SendMessageW(named_button(panel.window(), L"润色"), BM_CLICK, 0, 0);
    named_button(panel.window(), L"自然");
    named_button(panel.window(), L"简洁");
    named_button(panel.window(), L"专业");
    SendMessageW(named_button(panel.window(), L"翻译"), BM_CLICK, 0, 0);
    if (keyboard) {
        const auto source = FindWindowExW(panel.window(), nullptr, L"EDIT", nullptr);
        check(font_height(source) == MulDiv(default_result_editor_size + 1, static_cast<int>(GetDpiForWindow(panel.window())), 96),
              "Restore the text translation size after closing the window");
        SetFocus(source);
        key(VK_OEM_MINUS, VK_CONTROL);
        check(until(panel, [&] { return result_editor_font_size(ResultWindowKind::TextTranslation) == default_result_editor_size; }),
              "Decrease and store the text translation size using Ctrl+minus");
    }
    check_layout(panel.window(), merge, split, FindWindowExW(panel.window(), nullptr, L"EDIT", nullptr), 144);
    check_layout(panel.window(), merge, split, FindWindowExW(panel.window(), nullptr, L"EDIT", nullptr), 96, 865);
}
void direction_cases() {
    const auto pair = [](int source, int target, std::wstring_view sample, std::wstring_view expected_from, std::wstring_view expected_to) {
        const auto direction = resolve_text_direction(source, target, sample);
        check(direction && translation_languages[direction->source].tag == expected_from && translation_languages[direction->target].tag == expected_to,
              "Resolve the selected source and target from the original sample");
    };
    pair(0, automatic_translation_target, L"hello world", L"en-US", L"zh-CN");
    pair(0, automatic_translation_target, L"中文 abc!!!", L"zh-CN", L"en-US");
    pair(0, automatic_translation_target, L"漢字を読む", L"ja-JP", L"zh-CN");
    pair(0, automatic_translation_target, L"한글 문장", L"ko-KR", L"zh-CN");
    pair(3, automatic_translation_target, L"an explicit Traditional Chinese source", L"zh-TW", L"en-US");
    pair(11, automatic_translation_target, L"English text with a manually chosen source", L"yue-HK", L"en-US");
    pair(12, automatic_translation_target, L"古文", L"lzh", L"en-US");
    pair(0, 15, L"Hello", L"en-US", L"ar-SA");
    pair(0, 1, L"English", L"zh-CN", L"en-US");
    pair(0, 0, L"中文", L"en-US", L"zh-CN");
    const std::array<std::wstring, 2> chinese_image{L"Header", L"这是截图上的中文正文"};
    const std::array<std::wstring, 2> japanese_image{L"漢字", L"を読む"};
    check(automatic_block_translation_target(chinese_image) == 1 && automatic_block_translation_target(japanese_image) == 0,
          "Use letters from all OCR blocks to choose one target for the entire capture");
    const auto same = resolve_text_direction(3, 2, L"")->swapped();
    check(same.source == 2 && same.target == 1, "Reverse equal explicit Chinese choices into English");
    check(!resolve_text_direction(-1, 0, L"") && !resolve_text_direction(0, automatic_translation_target + 1, L""),
          "Reject unselected or out-of-range pickers");
}

LoopbackHttp::Exchange directed(std::wstring_view source, std::string from, std::string to, std::wstring_view answer,
                                std::atomic<bool>* finish_stream = nullptr) {
    auto exchange = translation(source, finish_stream, answer);
    exchange.verify = [check_source = std::move(exchange.verify), from = std::move(from), to = std::move(to)](std::string_view request) {
        return check_source(request) && request.find("Translate the user's text into " + to + ".") != request.npos &&
               (from.empty() ? request.find("The source language is ") == request.npos : request.find("The source language is " + from + ".") != request.npos);
    };
    return exchange;
}

void swap_in_window(HWND owner, bool keyboard) {
    constexpr auto english = "English", chinese = "Simplified Chinese", japanese = "Japanese";
    std::atomic<bool> finish_stream{};
    const std::wstring too_long(translation_text_limit + 1, L'a');
    LoopbackHttp server(std::vector{directed(L"Map window", "", chinese, L" \n窗口映射\n "),
        directed(L"窗口映射", chinese, english, L"Window mapping"), directed(L"窗口映射", chinese, english, L"Window mapping"),
        directed(L"短い文", japanese, english, L"", &finish_stream), directed(L"短い文", english, japanese, L"Reversed"),
        directed(L"短い文", english, "French", too_long)});
    Preferences prefs;
    prefs.language = Language::English;
    prefs.translation_profiles.entries.front().connection = {true, server.origin() + L"/v1/chat/completions", L"fixture"};
    TranslationHistory history;
    TranslateWindow panel(owner, prefs, &history);
    check(panel.open(nullptr, {120, 120}), "Open language swap test window");
    const auto window = panel.window();
    const auto source = FindWindowExW(window, nullptr, L"EDIT", nullptr);
    const auto result = GetNextDlgTabItem(window, named_button(window, L"Read source"), FALSE);
    const auto from = FindWindowExW(window, nullptr, L"COMBOBOX", nullptr), to = FindWindowExW(window, from, L"COMBOBOX", nullptr);
    const auto swap = named_button(window, L"Swap languages"), merge = named_button(window, L"Merge lines");
    const auto copy = named_button(window, L"Copy translation");
    const auto run = FindWindowExW(window, FindWindowExW(window, nullptr, L"BUTTON", L"Translate"), L"BUTTON", L"Translate");
    const auto selected = [](HWND control) { return SendMessageW(control, CB_GETCURSEL, 0, 0); };
    const auto choose = [&](HWND control, int index) {
        check(SendMessageW(control, CB_SETCURSEL, index, 0) == index, "Select language");
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(control), CBN_SELCHANGE), reinterpret_cast<LPARAM>(control));
    };
    const auto click = [](HWND button) { SendMessageW(button, BM_CLICK, 0, 0); };
    const auto expect = [&](size_t count, std::wstring_view expected) {
        check(until(panel, [&] { return server.request_count() == count && text(run) == L"Translate" && IsWindowEnabled(copy) && text(source) == expected; }),
              "Send the exact source and language pair and finish translation");
    };
    check(SendMessageW(from, CB_FINDSTRINGEXACT, static_cast<WPARAM>(-1), reinterpret_cast<LPARAM>(L"Cantonese")) == 11 &&
          SendMessageW(to, CB_FINDSTRINGEXACT, static_cast<WPARAM>(-1), reinterpret_cast<LPARAM>(L"Classical Chinese")) == 11 &&
          SendMessageW(to, CB_FINDSTRINGEXACT, static_cast<WPARAM>(-1), reinterpret_cast<LPARAM>(L"Arabic")) == 15,
          "Keep source and target indices aligned with the additional languages in the text window");
    check(selected(from) == 0 && language_choice(to) == automatic_translation_target, "Start with detection and bilingual translation");
    click(swap);
    check(selected(from) == 1 && selected(to) == 1 && server.request_count() == 0 && text(run) == L"Translate", "Swap empty input without a request");
    choose(from, 0); choose(to, common_translation_language_count);
    edit(source, L"Map\r\nwindow"); click(merge); expect(1, L"Map window");
    check(history.entries().size() == 1 && history.entries()[0].to == automatic_translation_target, "Keep the automatic target in history");
    if (keyboard) {
        SetFocus(from); key(VK_TAB);
        check(until(panel, [&] { return GetFocus() == swap; }), "Tab from the source picker to Swap languages");
        key(VK_SPACE);
    } else click(swap);
    expect(2, L"窗口映射");
    check(selected(from) == 1 && selected(to) == 1 && text(result) == L"Window mapping", "Promote the completed translation and reverse its direction");
    click(merge); expect(3, L"窗口映射"); // A swap discarded the pre-merge PDF snapshot.
    edit(source, L""); choose(from, 4); choose(to, 1);
    history.clear(); edit(source, L"短い文"); click(run);
    check(until(panel, [&] { return text(result) == L"Old partial" && IsWindowEnabled(swap); }), "Allow swapping while streaming");
    click(swap); click(swap); click(swap);
    finish_stream = true;
    check(text(source) == L"短い文" && text(result).empty() && !IsWindowEnabled(copy), "Keep the original when the selected result is partial");
    expect(5, L"短い文");
    check(selected(from) == 2 && selected(to) == 3 && history.entries().size() == 1 && history.entries()[0].results[0].text == L"Reversed",
          "Coalesce the swaps and record only the final direction");
    check(prefs.translation_target_choice() == 1, "Reversing a pair in the text window preserves the last manually chosen target");
    choose(to, 5); expect(6, L"短い文");
    click(swap);
    check(selected(from) == 2 && selected(to) == 5 && text(source) == L"短い文" && text(result) == too_long && IsWindowEnabled(copy),
          "Preserve the source, selectors and complete result when promotion would exceed the input limit");
    Preferences restored; restored.load();
    check(restored.translation_target_choice() == 5 && restored.input_translation_target == 0, "Reload the explicit target separately from input translation");
    TranslateWindow second(owner, restored);
    check(second.open(nullptr, {120, 120}), "Open a second translation window using the same preferences");
    const auto second_from = FindWindowExW(second.window(), nullptr, L"COMBOBOX", nullptr);
    check(selected(second_from) == 0 && selected(FindWindowExW(second.window(), second_from, L"COMBOBOX", nullptr)) == 5,
          "Reopen with automatic source and the last explicitly selected target");
}

void search_in_window(HWND owner) {
    LoopbackHttp server(std::vector{directed(L"Map window", "", "Hebrew", L"מפה"),
                                    directed(L"מפה", "Hebrew", "English", L"Map")});
    Preferences prefs;
    prefs.language = Language::English;
    prefs.translation_profiles.entries.front().connection = {true, server.origin() + L"/v1/chat/completions", L"fixture"};
    TranslationHistory history;
    TranslateWindow panel(owner, prefs, &history);
    check(panel.open(nullptr, {120, 120}), "Open the translation language search fixture");
    const auto window = panel.window(), source = FindWindowExW(window, nullptr, L"EDIT", nullptr);
    const auto from = FindWindowExW(window, nullptr, L"COMBOBOX", nullptr), to = FindWindowExW(window, from, L"COMBOBOX", nullptr);
    const auto copy = named_button(window, L"Copy translation");
    edit(source, L"Map window");
    const auto open = [&](const wchar_t* query, bool confirm) { search_from_combo(to, query, L"he", confirm, L"Search all languages…"); };
    open(L"  he  ", false);
    check(text(to) == L"Auto translate" && prefs.translation_target == 0 && history.entries().empty() && !IsWindowEnabled(copy),
          "Cancel preserves the automatic target and pending source");
    open(L"עברית", true);
    check(until(panel, [&] { return server.request_count() == 1 && IsWindowEnabled(copy); }), "Submit the selected Hebrew target");
    const int hebrew = language_choice(to);
    check(hebrew >= common_translation_language_count && text(to) == L"Hebrew" && history.entries().front().to == hebrew,
          "Show the extended target and store its logical value in history");
    open(L"HE", false);
    check(text(to) == L"Hebrew" && IsWindowEnabled(copy) && history.entries().size() == 1,
          "Cancel also preserves a completed translation and its selected extended language");
    SendMessageW(named_button(window, L"Swap languages"), BM_CLICK, 0, 0);
    check(until(panel, [&] { return server.request_count() == 2 && IsWindowEnabled(copy); }) && text(from) == L"Hebrew" &&
          text(source) == L"מפה" && text(to) == L"English", "Use the extended language as the source when reversing a translation");
    Preferences loaded;
    loaded.load();
    check(loaded.translation_target_choice() == hebrew, "Reload the saved extended target independently of the temporary swap");
}

void custom_style_in_window(HWND owner) {
    constexpr auto style = L"地道学术英文";
    LoopbackHttp server(std::vector{directed(L"short note", "", utf8_from_wide(style), L"Result in style"),
                                    directed(L"short note", "", "English", L"Standard result")});
    Preferences prefs;
    prefs.language = Language::English;
    prefs.translation_profiles.entries.front().connection = {true, server.origin() + L"/v1/chat/completions", L"fixture"};
    TranslationHistory history;
    TranslateWindow panel(owner, prefs, &history);
    check(panel.open(nullptr, {120, 120}), "Open the custom target fixture");
    const auto window = panel.window(), source = FindWindowExW(window, nullptr, L"EDIT", nullptr);
    const auto from = FindWindowExW(window, nullptr, L"COMBOBOX", nullptr), to = FindWindowExW(window, from, L"COMBOBOX", nullptr);
    const auto copy = named_button(window, L"Copy translation");
    edit(source, L"short note");
    search_from_combo(to, style, nullptr, true, L"Search all languages…");
    check(until(panel, [&] { return server.request_count() == 1 && IsWindowEnabled(copy); }) && language_style(to) == style,
          "Send the full custom style in the model prompt");
    Preferences loaded;
    loaded.load();
    check(loaded.translation_target == 2 && loaded.translation_style == style && history.entries().size() == 1 && history.entries()[0].style == style,
          "Save the style and fallback language and keep them in translation history");
    SendMessageW(named_button(window, L"Swap languages"), BM_CLICK, 0, 0);
    check(text(source) == L"short note" && IsWindowEnabled(copy) && language_style(to) == style,
          "Explain a custom style cannot be used as a source while retaining the completed result");
    search_from_combo(to, L"he", L"he", false, L"Search all languages…");
    check(language_style(to) == style && IsWindowEnabled(copy), "Cancel a new search and retain the style");
    search_from_combo(to, L"en", L"en-US", true, L"Search all languages…");
    check(until(panel, [&] { return server.request_count() == 2 && IsWindowEnabled(copy); }) && language_style(to).empty() &&
          history.entries().size() == 2 && history.entries()[0].style.empty(), "Keep standard and styled results as distinct history entries");
    loaded.load();
    check(loaded.translation_style.empty() && loaded.translation_target == 2, "Selecting the base language clears the saved style");
}

void polish_in_window(HWND owner, bool keyboard) {
    std::atomic<bool> release{};
    const auto request = [&](std::string_view instruction, std::wstring_view answer, bool streaming = false) {
        auto exchange = translation(L"Please check my note", streaming ? &release : nullptr, answer);
        exchange.verify = [verify = std::move(exchange.verify), instruction](std::string_view body) {
            return verify(body) && body.find(instruction) != body.npos;
        };
        return exchange;
    };
    LoopbackHttp server(std::vector{request("in the original language for clarity. Use fluent, natural", L"Natural result"),
                                    request("in the original language for clarity. Be concise", L"", true),
                                    request("in the original language for clarity. Use courteous, professional", L"Formal result"),
                                    request("sentence or code in English.", L"Explanation")});
    Preferences prefs;
    prefs.language = Language::English;
    prefs.translation_profiles.entries.front().connection = {true, server.origin() + L"/v1/chat/completions", L"fixture"};
    TranslationHistory history;
    TranslateWindow panel(owner, prefs, &history);
    check(panel.open(nullptr, {120, 120}), "Open the polishing fixture");
    const auto window = panel.window(), source = FindWindowExW(window, nullptr, L"EDIT", nullptr);
    const auto from = FindWindowExW(window, nullptr, L"COMBOBOX", nullptr), to = FindWindowExW(window, from, L"COMBOBOX", nullptr);
    const auto run = FindWindowExW(window, named_button(window, L"Translate"), L"BUTTON", L"Translate");
    const auto result = GetNextDlgTabItem(window, named_button(window, L"Read source"), FALSE);
    const auto click = [](HWND button) { SendMessageW(button, BM_CLICK, 0, 0); };
    click(named_button(window, L"Polish"));
    const auto natural = named_button(window, L"Natural"), concise = named_button(window, L"Concise");
    const auto professional = named_button(window, L"Professional"), copy = named_button(window, L"Copy result");
    check(text(to) == L"Same as source" && SendMessageW(natural, BM_GETCHECK, 0, 0) == BST_CHECKED &&
          GetNextDlgTabItem(window, natural, FALSE) == to && !IsWindowVisible(from), "Use one Tab stop for the tone group");
    for (const auto dpi : {96, 144}) {
        RECT frame{};
        GetWindowRect(window, &frame);
        const RECT scaled{frame.left, frame.top, frame.left + MulDiv(645, dpi, 96), frame.top + MulDiv(410, dpi, 96)};
        SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&scaled));
        RECT a{}, b{}, c{}, field{}, target{};
        GetWindowRect(natural, &a); GetWindowRect(concise, &b); GetWindowRect(professional, &c);
        GetWindowRect(source, &field); GetWindowRect(to, &target);
        check(a.left == field.left && a.right <= b.left && b.right <= c.left && c.right <= field.right &&
              c.bottom <= field.top && c.right < target.left && a.top == target.top, "Fit tones and output language on one row");
    }
    edit(source, L"Please check my note");
    click(run);
    check(until(panel, [&] { return text(result) == L"Natural result" && history.entries().size() == 1; }),
          "Request natural polishing without changing languages");
    if (keyboard) {
        SetFocus(natural);
        key(VK_RIGHT);
    } else click(concise);
    check(until(panel, [&] { return text(result) == L"Old partial"; }), "Stream the concise revision");
    click(professional);
    release = true;
    check(!IsWindowEnabled(copy) && text(result).empty(), "Clear partial output before switching tone");
    check(until(panel, [&] { return text(result) == L"Formal result" && history.entries().size() == 2; }) &&
          history.entries()[0].tone == PolishTone::Professional && history.entries()[1].tone == PolishTone::Natural,
          "Never file canceled output under the new tone");
    click(professional);
    check(IsWindowEnabled(copy) && text(result) == L"Formal result", "Reselecting the same tone leaves the result intact");
    click(named_button(window, L"Explain"));
    check(!IsWindowVisible(natural) && IsWindowVisible(from) && text(to) == L"App language", "Hide polishing controls outside polish mode");
    click(run);
    check(until(panel, [&] { return text(result) == L"Explanation" && history.entries().size() == 3; }),
          "Explain English in the app language instead of flipping to Chinese");
    click(named_button(window, L"Translate"));
    check(text(to) == L"Auto translate" && server.request_count() == 4, "Restore the translation target without another request");
}

void swap_compared_result(HWND owner, bool check_compact_layout = false) {
    const auto reverse = [&](std::wstring_view answer) {
        auto exchange = directed(L"乙", "Simplified Chinese", "English", answer);
        // The layout case drives 16 native resizes before the user requests the reverse translation.
        if (check_compact_layout) exchange.accept_timeout = 30s;
        return exchange;
    };
    LoopbackHttp first(std::vector{directed(L"Compare", "", "Simplified Chinese", L"甲"), reverse(L"First reverse")});
    LoopbackHttp second(std::vector{directed(L"Compare", "", "Simplified Chinese", L"乙"), reverse(L"Second reverse")});
    Preferences prefs;
    prefs.language = Language::English;
    const auto service = [](const wchar_t* name, const LoopbackHttp& server) {
        NamedTranslationProfile entry{name, {true, server.origin() + L"/v1/chat/completions", L"fixture"}};
        check(SUCCEEDED(CoCreateGuid(&entry.connection.credential_scope)), "Create a test service identity");
        return entry;
    };
    prefs.translation_profiles.entries = {service(L"First", first), service(L"Second", second)};
    TranslateWindow panel(owner, prefs);
    check(panel.open(nullptr, {120, 120}), "Open the parallel translation window");
    const auto window = panel.window();
    const auto from = FindWindowExW(window, nullptr, L"COMBOBOX", nullptr);
    const auto to = FindWindowExW(window, from, L"COMBOBOX", nullptr);
    const auto services = FindWindowExW(window, to, L"COMBOBOX", nullptr);
    const auto results = FindWindowExW(window, services, L"COMBOBOX", nullptr);
    const auto source = FindWindowExW(window, nullptr, L"EDIT", nullptr);
    const auto run = FindWindowExW(window, FindWindowExW(window, nullptr, L"BUTTON", L"Translate"), L"BUTTON", L"Translate");
    const auto choose = [&](HWND control, int index) {
        check(SendMessageW(control, CB_SETCURSEL, index, 0) == index, "Select a parallel service or result");
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(control), CBN_SELCHANGE), reinterpret_cast<LPARAM>(control));
    };
    choose(services, 2); edit(source, L"Compare"); SendMessageW(run, BM_CLICK, 0, 0);
    check(until(panel, [&] { return first.request_count() == 1 && second.request_count() == 1 && text(run) == L"Translate"; }), "Finish both initial translations");
    if (check_compact_layout) {
        const auto definition = FindWindowExW(window, source, L"EDIT", nullptr);
        const auto headword = FindWindowExW(window, nullptr, L"STATIC", L"Compare");
        const auto reading = FindWindowExW(window, nullptr, L"STATIC", L"/kəmˈpeə/");
        // The entire top-level window may be hidden on a non-interactive build worker.
        check(headword && (GetWindowLongPtrW(headword, GWL_STYLE) & WS_VISIBLE), "Show the dictionary headword as the card caption");
        check(reading && (GetWindowLongPtrW(reading, GWL_STYLE) & WS_VISIBLE), "Keep the pronunciation next to the headword");
        check(GetWindowLongPtrW(headword, GWL_STYLE) & SS_NOPREFIX, "Display literal ampersands in the headword");
        check(definition && text(definition) == L"inspect differences", "Start the dictionary editor with the definition");
        check(SendMessageW(definition, EM_GETFIRSTVISIBLELINE, 0, 0) == 0, "Show the first definition line with both responses");
        translation_parallel_layout_tests(window, source, GetNextDlgTabItem(window, results, FALSE), definition);
    }
    choose(results, 1);
    SendMessageW(named_button(window, L"Swap languages"), BM_CLICK, 0, 0);
    check(until(panel, [&] { return first.request_count() == 2 && second.request_count() == 2 && text(run) == L"Translate" && text(source) == L"乙"; }),
          "Send the selected comparison result to both services for the reverse translation");
}

void parallel_with_dictionary(HWND owner) {
    TestDictionary dictionary;
    dictionary.install();
    swap_compared_result(owner, true);
}
} // namespace

int main(int argc, char** argv) {
    const bool layout_only = argc == 2 && std::string_view(argv[1]) == "--layout-only";
    const bool views = argc == 2 && std::string_view(argv[1]) == "--hosted-views";
    if (views && !desktop_test::hosted_view_desktop()) return 77;
    const bool keyboard = !views && !layout_only && argc > 1;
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
        if (views) {
            hosted_translation_views(owner);
            DestroyWindow(owner);
            return 0;
        }
        if (layout_only) {
            text_height_cases(owner, false, false);
            text_height_cases(owner, true, false);
            translation_window_layout_tests(owner);
            parallel_with_dictionary(owner);
            DestroyWindow(owner);
            std::puts("Text translation layouts, focus and localized controls passed");
            return 0;
        }
        if (!keyboard) {
            source_privacy_cases();
            rich_edit_undo_tests();
        }
        direction_cases();
        exercise(owner, keyboard);
        swap_in_window(owner, keyboard);
        swap_compared_result(owner);
        polish_in_window(owner, keyboard);
        search_in_window(owner);
        custom_style_in_window(owner);
        DestroyWindow(owner);
        std::puts("Text formatting, language swap, automatic direction, streaming restart, accessibility and window isolation passed");
    } catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
