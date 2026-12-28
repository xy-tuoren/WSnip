#include "win/selection_prompt.hpp"
#include "win/selection_view.hpp"
#include "win/hotkey_settings.hpp"

#include <stdexcept>

namespace {
using namespace wsnip;
using namespace wsnip::win;
using Prompt = SelectionPrompt;

void check(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

std::wstring accessible_name(HWND control) {
    ComPtr<IAccessible> accessible;
    check(SUCCEEDED(AccessibleObjectFromWindow(control, msaa::client_id, IID_IAccessible,
        reinterpret_cast<void**>(accessible.GetAddressOf()))), "Expose an accessible button");
    VARIANT self{};
    self.vt = VT_I4;
    self.lVal = CHILDID_SELF;
    BSTR value{};
    accessible->get_accName(self, &value);
    const std::wstring name = value ? value : L"";
    SysFreeString(value);
    return name;
}

bool displayed(HWND control) {
    return (GetWindowLongPtrW(control, GWL_STYLE) & WS_VISIBLE) != 0;
}

Rect bounds(HWND control) {
    RECT frame{};
    GetWindowRect(control, &frame);
    MapWindowPoints(nullptr, GetParent(control), reinterpret_cast<POINT*>(&frame), 2);
    return rect(frame);
}

void check_label(HWND label) {
    std::wstring text(static_cast<size_t>(GetWindowTextLengthW(label)) + 1, L'\0');
    text.resize(GetWindowTextW(label, text.data(), static_cast<int>(text.size())));
    const auto dc = GetDC(label);
    const auto old = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(label, WM_GETFONT, 0, 0)));
    RECT frame{};
    GetClientRect(label, &frame);
    auto needed = frame;
    DrawTextW(dc, text.c_str(), -1, &needed, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
    SelectObject(dc, old);
    ReleaseDC(label, dc);
    check(!text.empty() && needed.bottom <= frame.bottom && needed.right <= frame.right,
          "Show the entire label and clipboard warning without clipping");
}

void check_settings_width(HWND parent) {
    Preferences prefs;
    HotkeyRegistrations registered{};
    registered.fill(true);
    const auto dc = GetDC(parent);
    check(dc != nullptr, "Measure the settings hint with a native font");
    bool fits = true;
    for (int dpi : {96, 120, 144, 192, 240}) {
        const auto font = CreateFontW(-dip(14, dpi), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                      OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        const auto old = SelectObject(dc, font);
        for (auto language : {Language::English, Language::Chinese}) {
            prefs.language = language;
            for (auto key : {Hotkey{}, Hotkey{MOD_CONTROL | MOD_ALT, 'X'},
                             Hotkey{MOD_CONTROL | MOD_ALT | MOD_SHIFT, VK_SCROLL, true}}) {
                prefs.hotkeys[static_cast<size_t>(Shortcut::Translation)] = key;
                const auto label = selection_bar_help(prefs, registered);
                SIZE size{};
                fits = fits && font && label.find(prefs.label(L"增强划词", L"Enhanced Selection")) != label.npos &&
                       GetTextExtentPoint32W(dc, label.data(), static_cast<int>(label.size()), &size) &&
                       size.cx <= dip(554, dpi);
            }
        }
        SelectObject(dc, old);
        DeleteObject(font);
    }
    ReleaseDC(parent, dc);
    check(fits, "Keep tray guidance and long shortcuts within the selection settings column");
}

void exercise(HWND parent, bool chinese, const SelectionApp& app) {
    Prompt prompt;
    const auto control = [&](int id) { return GetDlgItem(parent, id); };
    const auto arrange = [&](int width, int dpi, bool parallel = false, bool feedback = false, int height = 282) {
        const auto u = [dpi](int n) { return dip(n, dpi); };
        const Rect text{0, 0, u(width), u(height)};
        const Rect status{0, u(height + 5), u(width - 230), u(height + 34)};
        return prompt.layout(text, status, u(width / 2 + 6), parallel, feedback, dpi, u(80));
    };
    const auto press = [&](int id, bool available = true) {
        check(prompt.click(control(id), available) == Prompt::Action::Changed, "Process a real prompt button");
    };
    check(!prompt.bind(parent, nullptr, app, false, chinese) && selection_rule(app) == SelectionRule::Unknown,
          "Ordinary UI Automation and manual paste do not trigger a suggestion");
    check(prompt.bind(parent, nullptr, app, true, chinese) && prompt.expanded(), "Show one offer for a verified source");
    check(arrange(410, 96, false, false, 110).missing_height > 0 && selection_rule(app) == SelectionRule::Unknown,
          "Measure before recording a suggestion in a short window");
    for (int dpi : {96, 144, 120, 192, 96}) {
        for (int width : {410, 760, 880, 410}) {
            for (bool parallel : {false, true}) {
                const auto result = arrange(width, dpi, parallel);
                const auto title = control(Prompt::Title), detail = control(Prompt::Detail);
                const auto toggle = control(Prompt::Toggle), dismiss = control(Prompt::Dismiss);
                check(!result.missing_height && result.result_bottom >= dip(80, dpi) &&
                      result.result_bottom < bounds(detail).top && (!parallel || result.source_bottom == result.result_bottom),
                      "Keep space for the result and put the parallel prompt below both cards");
                for (auto child : {title, detail, toggle, dismiss}) {
                    const auto frame = bounds(child);
                    check(displayed(child) && !frame.empty() && frame.top >= result.result_bottom && frame.bottom <= dip(282, dpi) &&
                          frame.left >= 0 && frame.right <= dip(width, dpi), "Keep all controls within their card");
                    if (child == title || child == detail) check_label(child);
                    else check(GetWindowLongPtrW(child, GWL_STYLE) & WS_TABSTOP, "Both actions are reachable by keyboard");
                }
                check(bounds(title).right <= bounds(toggle).left && bounds(toggle).right <= bounds(dismiss).left &&
                      bounds(title).bottom < bounds(detail).top && bounds(toggle).bottom < bounds(detail).top &&
                      bounds(toggle).height() == dip(30, dpi), "Separate the 30 DIP action, text and risk description");
            }
        }
    }
    check(selection_rule(app) == SelectionRule::Disabled && !displayed(control(Prompt::Manage)) &&
          accessible_name(control(Prompt::Toggle)).find(app.name) != std::wstring::npos &&
          accessible_name(control(Prompt::Dismiss)) == (chinese ? L"不再提示" : L"Don't suggest again"),
          "Keep the full source name for assistive technology and leave permission off");
    press(Prompt::Dismiss);
    check(arrange(410, 96).status_left > 0 && !prompt.expanded() && displayed(control(Prompt::Manage)) &&
          prompt.click(control(Prompt::Toggle), true) == Prompt::Action::Ignored, "A hidden button cannot grant permission");
    check(arrange(410, 96, false, true).status_left == 0 && !displayed(control(Prompt::Manage)),
          "Copy feedback temporarily gets the full status row");
    check(prompt.bind(parent, nullptr, app, true, chinese) && !prompt.expanded(), "Do not repeat the suggestion");
    arrange(760, 144);
    press(Prompt::Manage);
    arrange(760, 144);
    press(Prompt::Toggle);
    arrange(760, 144);
    check(selection_rule(app) == SelectionRule::Enabled && !displayed(control(Prompt::Detail)) &&
          accessible_name(control(Prompt::Toggle)).starts_with(chinese ? L"撤销" : L"Undo"), "Offer immediate Undo");
    press(Prompt::Toggle);
    check(!prompt.expanded() && selection_rule(app) == SelectionRule::Disabled, "Undo revokes only this permission");
    arrange(760, 144);
    press(Prompt::Manage);
    arrange(760, 144);
    press(Prompt::Toggle);
    check(prompt.bind(parent, nullptr, app, false, chinese) && !prompt.expanded(),
          "An enabled source stays manageable even after a read-only selection");
    arrange(410, 96);
    press(Prompt::Manage);
    arrange(410, 96);
    press(Prompt::Toggle);
    check(selection_rule(app) == SelectionRule::Disabled, "Turn off an existing grant");
    arrange(410, 96);
    press(Prompt::Manage, false);
    check(!prompt.active() && !control(Prompt::Toggle) && !control(Prompt::Manage), "Disabling the bar removes the prompt");
}
} // namespace

// Invoked with a redirected HKCU. A nonactivating, offscreen parent avoids touching other desktop applications.
void selection_prompt_tests() {
    check(SUCCEEDED(OleInitialize(nullptr)), "Initialize the accessibility apartment");
    struct Ole { ~Ole() { OleUninitialize(); } } ole;
    const auto parent = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP, -10000, -10000,
                                        1800, 700, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(parent != nullptr, "Create selection prompt host");
    struct Close { HWND window; ~Close() { DestroyWindow(window); } } close{parent};
    check_settings_width(parent);
    const auto short_name = selection_app_from_path(LR"(C:\Apps\Notes.exe)");
    const auto long_name = selection_app_from_path(LR"(C:\Apps\OneVeryLongApplicationNameWithoutAnyWordBreaksForTheCompactCard&Editor.exe)");
    check(short_name && long_name, "Prepare two independent fixture identities");
    Prompt hidden;
    check(!hidden.bind(parent, nullptr, *short_name, true, true) && selection_rule(*short_name) == SelectionRule::Unknown,
          "A hidden translation window cannot use its one-time offer");
    ShowWindow(parent, SW_SHOWNOACTIVATE);
    exercise(parent, true, *short_name);
    exercise(parent, false, *long_name);
}
