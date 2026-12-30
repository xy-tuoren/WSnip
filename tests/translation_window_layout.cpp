#include "win/translate_window.hpp"
#include "result_picker_layout.hpp"
#include "win/language_picker.hpp"
#include "win/selection_view.hpp"

#include <algorithm>
#include <oleacc.h>
#include <stdexcept>

namespace {
using namespace wsnip;
using namespace wsnip::win;
using wsnip::tests::check_picker_tip;
using wsnip::tests::check_picker_width;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void check_control_name(HWND control, LPCWSTR name) {
    ComPtr<IAccessible> accessible;
    check(SUCCEEDED(AccessibleObjectFromWindow(control, static_cast<DWORD>(OBJID_CLIENT), IID_IAccessible,
                    reinterpret_cast<void**>(accessible.GetAddressOf()))), "Read the control through MSAA");
    VARIANT self{};
    self.vt = VT_I4;
    self.lVal = CHILDID_SELF;
    BSTR label{};
    const bool matches = SUCCEEDED(accessible->get_accName(self, &label)) && label && std::wstring_view(label) == name;
    SysFreeString(label);
    check(matches, "Keep the complete localized accessible name of a control");
}

HWND button(HWND panel, LPCWSTR name) {
    auto control = FindWindowExW(panel, nullptr, L"BUTTON", name);
    check(control && (GetWindowLongPtrW(control, GWL_STYLE) & WS_TABSTOP), "Keep the toolbar actions keyboard reachable");
    check_control_name(control, name);
    return control;
}

Rect frame(HWND parent, HWND child) {
    RECT pixels{};
    check(GetWindowRect(child, &pixels), "Measure an existing translation control");
    MapWindowPoints(nullptr, parent, reinterpret_cast<POINT*>(&pixels), 2);
    return rect(pixels);
}

void check_task_hint(HWND panel, HWND hint) {
    wchar_t caption[128]{};
    const int length = GetWindowTextW(hint, caption, static_cast<int>(std::size(caption)));
    const auto dc = GetDC(hint);
    const auto old = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(hint, WM_GETFONT, 0, 0)));
    SIZE extent{};
    const bool measured = GetTextExtentPoint32W(dc, caption, length, &extent);
    SelectObject(dc, old);
    ReleaseDC(hint, dc);
    const auto box = frame(panel, hint);
    check(length && measured && extent.cx <= box.width() && extent.cy <= box.height(),
          "Keep the task guidance readable next to or above the footer actions");
}

void check_controls(HWND panel, int dpi) {
    RECT client{};
    GetClientRect(panel, &client);
    SCROLLINFO scroll{};
    if (GetWindowLongPtrW(panel, GWL_STYLE) & WS_VSCROLL) {
        scroll.cbSize = sizeof(scroll);
        scroll.fMask = SIF_ALL;
        check(GetScrollInfo(panel, SB_VERT, &scroll) && static_cast<int>(scroll.nPage) == client.bottom,
              "Size the scroll viewport to the visible page");
    }
    const int bottom = std::max(static_cast<int>(client.bottom), scroll.nMax + 1);
    std::vector<Rect> visible;
    for (auto child = GetWindow(panel, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        // Check the intended layout, including when a build worker's entire desktop is hidden.
        if (!(GetWindowLongPtrW(child, GWL_STYLE) & WS_VISIBLE)) continue;
        const auto box = frame(panel, child);
        check(!box.empty() && box.left >= 0 && box.top + scroll.nPos >= 0 &&
              box.right <= client.right && box.bottom + scroll.nPos <= bottom,
              "Every visible translation control stays within the reachable page");
        for (auto prior : visible) {
            check(box.left >= prior.right || box.right <= prior.left || box.top >= prior.bottom || box.bottom <= prior.top,
                  "Keep translation buttons, labels and edit areas separate");
        }
        visible.push_back(box);
        wchar_t type[64]{};
        GetClassNameW(child, type, static_cast<int>(std::size(type)));
        if (_wcsicmp(type, L"BUTTON")) continue;
        check(box.width() >= dip(25, dpi) && box.height() >= dip(24, dpi), "Retain the minimum button target size");
        if (box.width() <= dip(31, dpi)) continue; // Compact icon with a full accessible caption.
        wchar_t caption[128]{};
        const auto length = GetWindowTextW(child, caption, static_cast<int>(std::size(caption)));
        const auto dc = GetDC(child);
        const auto old = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(child, WM_GETFONT, 0, 0)));
        SIZE extent{};
        GetTextExtentPoint32W(dc, caption, length, &extent);
        SelectObject(dc, old);
        ReleaseDC(child, dc);
        check(box.width() >= extent.cx + dip(4, dpi) && box.height() >= extent.cy, "The entire button caption fits");
    }
    check(visible.size() >= 20, "Build the complete translation window");
}
} // namespace

void translation_parallel_layout_tests(HWND panel, HWND source, HWND output, HWND definition) {
    for (int dpi : {96, 144, 192, 96}) {
        for (int width : {410, 645, 865, 410}) {
            const RECT next{30, 30, 30 + dip(width, dpi), 30 + dip(410, dpi)};
            SendMessageW(panel, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&next));
            check_controls(panel, dpi);
            for (const auto edit : {source, definition, output})
                check(frame(panel, edit).height() >= dip(26, dpi), "Keep at least a line in each of the three editors");
            const auto dismiss = button(panel, L"Hide definition");
            check(frame(panel, source).bottom + dip(12, dpi) <= frame(panel, dismiss).top &&
                  frame(panel, dismiss).bottom <= frame(panel, definition).top,
                  "Keep the dictionary in a separate card below the source");
            if (GetWindowLongPtrW(panel, GWL_STYLE) & WS_VSCROLL) {
                SendMessageW(panel, WM_VSCROLL, SB_BOTTOM, 0);
                RECT area{};
                GetClientRect(panel, &area);
                check(frame(panel, button(panel, L"Copy translation")).bottom <= area.bottom, "Reveal the footer");
                SendMessageW(panel, WM_VSCROLL, SB_TOP, 0);
                check(frame(panel, button(panel, L"Keep on top")).top >= 0, "Scroll back to the header");
            }
        }
    }
}

void translation_window_layout_tests(HWND owner) {
    for (const bool chinese : {false, true}) {
        Preferences prefs;
        prefs.language = chinese ? Language::Chinese : Language::English;
        prefs.appearance = chinese ? Appearance::Light : Appearance::Dark;
        TranslationHistory history;
        TranslateWindow window(owner, prefs, &history);
        check(window.open(nullptr, {80, 80}), "Create a native translation layout");
        const auto panel = window.window();
        wsnip::tests::check_result_paint(panel);
        const auto source = FindWindowExW(panel, nullptr, L"EDIT", nullptr);
        const auto from = FindWindowExW(panel, nullptr, L"COMBOBOX", nullptr);
        const auto to = FindWindowExW(panel, from, L"COMBOBOX", nullptr);
        const auto services = FindWindowExW(panel, to, L"COMBOBOX", nullptr);
        check(from && to && services, "Build the language and service selectors");
        const auto speak = button(panel, prefs.label(L"朗读原文", L"Read source"));
        const auto results = GetNextDlgTabItem(panel, speak, FALSE);
        const auto settings = button(panel, prefs.label(L"服务设置", L"Service settings"));
        const auto pin = button(panel, prefs.label(L"窗口置顶", L"Keep on top"));
        const auto copy = button(panel, prefs.label(L"复制译文", L"Copy translation"));
        const auto clear = button(panel, prefs.label(L"清空", L"Clear"));
        const auto paste = button(panel, prefs.label(L"粘贴原文", L"Paste text"));
        const auto close = button(panel, prefs.label(L"关闭", L"Close"));
        button(panel, prefs.label(L"翻译历史", L"Translation history"));
        button(panel, prefs.label(L"深色外观", L"Dark mode"));
        button(panel, prefs.label(L"离线词典", L"Dictionary"));
        const auto ready = prefs.label(L"按 Ctrl+Enter 翻译。", L"Press Ctrl+Enter to translate.");
        const auto empty = prefs.label(L"输入或粘贴原文。", L"Enter or paste source text.");
        const auto empty_hint = [&] { return FindWindowExW(panel, nullptr, L"STATIC", empty); };
        check(empty_hint() != nullptr, "The idle editor has an input hint");
        SendMessageW(source, WM_IME_STARTCOMPOSITION, 0, 0);
        check(!empty_hint(), "Hide the empty input hint while an IME is composing");
        MSG composing_escape{source, WM_KEYDOWN, VK_ESCAPE, 0, 0, {}};
        MSG composing_tab{source, WM_KEYDOWN, VK_TAB, 0, 0, {}};
        const auto before_escape = IsWindowVisible(panel);
        check(!window.route(composing_escape), "Let the IME cancel the composition with Escape");
        check(!window.route(composing_tab), "Let the IME navigate candidates with Tab");
        check(IsWindow(panel) && IsWindowVisible(panel) == before_escape, "Keep the translation panel open while composing");
        SendMessageW(source, WM_IME_ENDCOMPOSITION, 0, 0);
        check(empty_hint() != nullptr, "Restore the empty hint after canceling composition");
        const auto has_scrollbar = [&] { return (GetWindowLongPtrW(source, GWL_STYLE) & WS_VSCROLL) != 0; };
        SendMessageW(source, WM_IME_STARTCOMPOSITION, 0, 0);
        SendMessageW(source, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L"Local layout fixture"));
        SendMessageW(source, WM_IME_ENDCOMPOSITION, 0, 0);
        const auto hint = FindWindowExW(panel, nullptr, L"STATIC", ready);
        check(hint != nullptr, "Typing replaces the empty-source prompt");
        check(!has_scrollbar(), "Keep a short source free of an inactive scrollbar");
        std::wstring long_text;
        for (int i = 0; i < 100; ++i) long_text += L"\r\nAnother line";
        SendMessageW(source, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(long_text.c_str()));
        check(has_scrollbar(), "Show a scrollbar for a source that overflows the editor");
        SendMessageW(source, EM_SETSEL, 0, -1);
        SendMessageW(source, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L""));
        check(!FindWindowExW(panel, nullptr, L"STATIC", ready), "Deleting the last character restores the empty state");
        check(!has_scrollbar(), "Clearing the source also clears its scrollbar");
        SendMessageW(source, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L"Local layout fixture"));
        const wchar_t* tasks[]{prefs.label(L"润色", L"Polish"), prefs.label(L"纠错", L"Correct"), prefs.label(L"解释", L"Explain")};
        for (int mode = 0; mode < 5; ++mode) {
            if (mode == 1) {
                auto& first = prefs.translation_profiles.entries.front();
                first.name = prefs.label(L"本地示例", L"Local sample");
                first.connection = {true, L"http://127.0.0.1:1/v1/chat/completions", L"fixture"};
                prefs.translation_profiles.entries.push_back({L"Second", {}});
                window.reload_services();
            }
            if (mode >= 2) {
                const auto task = FindWindowExW(panel, nullptr, L"BUTTON", tasks[mode - 2]);
                check(task && IsWindowEnabled(task), "Find an available task in the radio group");
                SendMessageW(task, BM_CLICK, 0, 0);
                check(SendMessageW(task, BM_GETCHECK, 0, 0) == BST_CHECKED, "Select the requested text task");
            }
            SetFocus(source);
            check(GetFocus() == source, "Focus the source editor before resizing");
            for (int dpi : {96, 144, 120, 192, 96}) {
                for (int width : {410, 480, 606, 645, 760, 865, 1120, 410}) {
                    const RECT next{30, 30, 30 + dip(width, dpi), 30 + dip(412, dpi)};
                    SendMessageW(panel, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&next));
                    RECT client{};
                    GetClientRect(panel, &client);
                    check_controls(panel, dpi);
                    check_task_hint(panel, hint);
                    const auto input = frame(panel, source), output = frame(panel, results);
                    if (mode == 1 && !high_contrast() && client.right >= dip(460, dpi)) {
                        const auto left = frame(panel, from), right = frame(panel, to), picker = frame(panel, services);
                        check(left.top == right.top && right.top == picker.top && right.right < picker.left &&
                              picker.width() >= dip(116, dpi), "Fit the three selectors in one row without clipping the service");
                        for (auto combo : {from, to, services}) check_picker_width(combo, dpi);
                        if (width == 865) {
                            if (dpi == 96) {
                                for (auto combo : {from, to, services}) check_picker_tip(panel, combo);
                                SendMessageW(services, CB_SETCURSEL, 1, 0);
                                check_picker_tip(panel, services);
                                SendMessageW(services, CB_SETCURSEL, 0, 0);
                            }
                            check_control_name(from, prefs.label(L"源语言", L"Source language"));
                            check_control_name(to, prefs.label(L"译文语言", L"Target language"));
                            check_control_name(services, prefs.label(L"翻译服务", L"Translation service"));
                        }
                    }
                    check(input.height() >= dip(30, dpi) && output.height() >= dip(30, dpi), "Retain usable source and result text");
                    if (client.right < dip(610, dpi))
                        check(input.bottom < output.top && input.left == output.left, "Stack the cards in a narrow client area");
                    else check(input.right < output.left, "Restore side-by-side cards as the window widens");
                    if (mode == 2) {
                        const auto last = FindWindowExW(panel, nullptr, L"BUTTON", prefs.label(L"专业", L"Professional"));
                        check(frame(panel, last).right == input.right, "Align the final tone with the source card");
                    }
                    check(frame(panel, settings).left < frame(panel, pin).left && frame(panel, pin).bottom < input.top,
                          "Keep tools together in the top row");
                    check(frame(panel, paste).right <= frame(panel, clear).left && frame(panel, clear).bottom <= input.top &&
                          frame(panel, copy).top > output.bottom, "Keep source actions with the input and copy below the result");
                    check(frame(panel, pin).right <= frame(panel, close).left && frame(panel, pin).top == frame(panel, close).top,
                          "Keep the close action last in the integrated title bar");
                    check(GetFocus() == source, "A DPI change must not steal focus");
                    if (GetWindowLongPtrW(panel, GWL_STYLE) & WS_VSCROLL) {
                        SendMessageW(panel, WM_VSCROLL, SB_BOTTOM, 0);
                        check(frame(panel, copy).bottom <= client.bottom, "Scroll to the copy action on a short desktop");
                        SendMessageW(panel, WM_VSCROLL, SB_TOP, 0);
                        check(frame(panel, pin).top >= 0, "Scroll back to the translation header");
                        SetFocus(pin);
                        MSG tab{pin, WM_KEYDOWN, VK_TAB, 0, 0, {}};
                        check(window.route(tab) && GetFocus() != pin && frame(panel, GetFocus()).bottom <= client.bottom,
                              "Tab reveals the next control even when it was scrolled out of view");
                        SetFocus(source);
                    }
                }
            }
            if (mode == 1 && !high_contrast()) {
                // Change the selected language while the compact window
                // stays open. An empty draft must not trigger a request.
                SendMessageW(source, EM_SETSEL, 0, -1);
                SendMessageW(source, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L""));
                const auto choose = [&](HWND combo, int row) {
                    check(SendMessageW(combo, CB_SETCURSEL, row, 0) == row, "Select a common language");
                    SendMessageW(panel, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(combo), CBN_SELCHANGE), reinterpret_cast<LPARAM>(combo));
                };
                const int automatic = static_cast<int>(SendMessageW(to, CB_GETCURSEL, 0, 0));
                for (int dpi : {96, 120, 144, 192, 96}) {
                    const RECT bounds{30, 30, 30 + dip(488, dpi), 30 + dip(612, dpi)};
                    SendMessageW(panel, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&bounds));
                    choose(to, 0);
                    check(language_choice(to) == 0, "Select Simplified Chinese in the text window");
                    for (auto combo : {from, to, services}) check_picker_width(combo, dpi);
                    choose(to, 1);
                    choose(from, 1);
                    check(language_choice(from) == 1, "Move Simplified Chinese to the source picker");
                    for (auto combo : {from, to, services}) check_picker_width(combo, dpi);
                    choose(from, 0);
                    choose(to, automatic);
                }
                prefs.translation_profiles.entries[1].name = L"Localization and editorial review for international projects";
                window.reload_services();
                choose(services, 1);
                check_picker_tip(panel, services);
                for (auto combo : {from, to}) check_picker_width(combo, 96);
                choose(services, 0);
                check_picker_width(services, 96);
                check_picker_tip(panel, services);
                SendMessageW(source, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L"Local layout fixture"));
            }
        }
    }
}
