#include "loopback_http.hpp"
#include "win/screen.hpp"
#include "win/messages.hpp"
#include "win/settings.hpp"
#include "win/settings_control_ids.hpp"

#include <commctrl.h>
#include <cwchar>

using namespace wsnip;
using namespace wsnip::tests;
using namespace wsnip::win;

namespace {
Rect client_bounds(HWND target, HWND window) {
    RECT bounds{};
    GetWindowRect(target, &bounds);
    MapWindowPoints(nullptr, window, reinterpret_cast<POINT*>(&bounds), 2);
    return rect(bounds);
}

bool visible_in_form(HWND window, HWND control) {
    RECT client{};
    GetClientRect(window, &client);
    const auto bounds = client_bounds(control, window);
    return !bounds.empty() && intersect(rect(client), bounds) == bounds;
}

void shrink_and_scroll(Settings& settings) {
    const auto window = settings.window();
    const auto field = GetDlgItem(window, LanguageId);
    const auto close = GetDlgItem(window, CloseId);
    const auto originally_scrolled = Point{GetScrollPos(window, SB_HORZ), GetScrollPos(window, SB_VERT)};
    const auto tabs = GetDlgItem(window, Tabs);
    const auto start = client_bounds(close, window);
    RECT original{};
    GetWindowRect(window, &original);
    SetWindowPos(window, nullptr, 0, 0, 560, 340, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER);
    const auto scroll_style = WS_HSCROLL | WS_VSCROLL;
    check((GetWindowLongPtrW(window, GWL_STYLE) & scroll_style) == scroll_style,
          "Offer both scroll axes when the work area is smaller than the form");
    check(!visible_in_form(window, close), "Exercise a footer initially outside the client area");
    SetFocus(close);
    check(GetFocus() == close && visible_in_form(window, close), "Keyboard focus reveals the whole Close button");
    SetFocus(field);
    const auto label = GetWindow(field, GW_HWNDPREV);
    const auto pair = client_bounds(field, window).right - client_bounds(label, window).left;
    RECT available{};
    GetClientRect(window, &available);
    if (pair + MulDiv(12, static_cast<int>(GetDpiForWindow(window)), 96) <= available.right)
        check(visible_in_form(window, field) && visible_in_form(window, label), "Keep the focused field and its label together");
    SetFocus(tabs);
    check(GetScrollPos(window, SB_VERT) == 0 && GetScrollPos(window, SB_HORZ) == 0, "Focusing the tab strip returns to the start");
    const auto selected = SendMessageW(field, CB_GETCURSEL, 0, 0);
    MSG wheel{};
    wheel.hwnd = field;
    wheel.message = WM_MOUSEWHEEL;
    wheel.wParam = MAKEWPARAM(0, -WHEEL_DELTA / 2);
    check(settings.route(wheel) && settings.route(wheel), "Scroll the page over a closed selector");
    UINT lines{};
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
    check(!lines || GetScrollPos(window, SB_VERT) > 0, "Honor partial wheel input on the clipped page");
    check(SendMessageW(field, CB_GETCURSEL, 0, 0) == selected, "Scrolling cannot edit the interface language");
    SendMessageW(window, WM_VSCROLL, SB_BOTTOM, 0);
    SendMessageW(window, WM_HSCROLL, SB_RIGHT, 0);
    check(visible_in_form(window, close), "Reach the last action with native scrollbars");
    SendMessageW(window, WM_HSCROLL, SB_LINELEFT, 0);
    SendMessageW(window, WM_VSCROLL, SB_PAGEUP, 0);
    check(!visible_in_form(window, close), "Respond to native page and line requests");
    SendMessageW(window, WM_VSCROLL, SB_BOTTOM, 0);
    check(settings.open(3), "Open the last service tab in a narrow window");
    const auto strip = GetDlgItem(window, Tabs);
    RECT item{}, client{};
    check(TabCtrl_GetItemRect(strip, 3, &item), "Read the selected tab rectangle");
    MapWindowPoints(strip, window, reinterpret_cast<POINT*>(&item), 2);
    GetClientRect(window, &client);
    check(intersect(rect(item), rect(client)) == rect(item), "Reveal the selected tab, even on the far right");
    check(settings.open(0), "Return to the general page on the narrow monitor");
    SetWindowPos(window, nullptr, 0, 0, original.right - original.left, original.bottom - original.top,
                 SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER);
    check(client_bounds(GetDlgItem(window, CloseId), window) == start &&
          Point{GetScrollPos(window, SB_HORZ), GetScrollPos(window, SB_VERT)} == originally_scrolled,
          "Restore the exact layout without accumulating scroll drift");
}

void scale_while_editing(Settings& settings, Preferences& prefs) {
    const auto window = settings.window();
    const auto before = prefs.watermark;
    const auto edit = GetDlgItem(window, WatermarkId);
    SetFocus(edit);
    SetWindowTextW(edit, L"pending-mark");
    SendMessageW(edit, EM_SETSEL, 2, 8);
    RECT proposed{};
    GetWindowRect(window, &proposed);
    const auto work = work_area({static_cast<int>(proposed.left), static_cast<int>(proposed.top)});
    const int dpi = std::max(240, MulDiv(work.height() + 128, 96, 539));
    SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&proposed));
    RECT expanded{};
    GetWindowRect(window, &expanded);
    check(rect(expanded) == intersect(rect(expanded), work) && (GetWindowLongPtrW(window, GWL_STYLE) & WS_VSCROLL),
          "Constrain the window to the target monitor while keeping the requested DPI");
    const auto after = GetDlgItem(window, WatermarkId);
    wchar_t value[32]{};
    GetWindowTextW(after, value, static_cast<int>(std::size(value)));
    check(GetFocus() == after && visible_in_form(window, after) && std::wstring_view(value) == L"pending-mark" &&
              SendMessageW(after, EM_GETSEL, 0, 0) == MAKELONG(2, 8) && prefs.watermark == before,
          "Restore the uncommitted watermark, active selection and focus after a monitor change");
    SetWindowTextW(after, before.c_str());
    const int actual = static_cast<int>(GetDpiForWindow(window));
    SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(actual, actual), reinterpret_cast<LPARAM>(&proposed));
    check(visible_in_form(window, GetDlgItem(window, WatermarkId)), "Keep the input visible when returning to the original monitor");

    check(settings.open(2), "Open the editable OCR thresholds");
    COMBOBOXINFO combo{};
    combo.cbSize = sizeof(combo);
    check(GetComboBoxInfo(GetDlgItem(window, OcrAutoLineLimit), &combo) && combo.hwndItem, "Find nested threshold edit");
    SetFocus(combo.hwndItem);
    SetWindowTextW(combo.hwndItem, L"47");
    SendMessageW(combo.hwndItem, EM_SETSEL, 0, 1);
    SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(144, 144), reinterpret_cast<LPARAM>(&proposed));
    check(GetComboBoxInfo(GetDlgItem(window, OcrAutoLineLimit), &combo) && combo.hwndItem && GetFocus() == combo.hwndItem,
          "Keep focus inside the editable combo on the new display");
    GetWindowTextW(combo.hwndItem, value, static_cast<int>(std::size(value)));
    check(std::wstring_view(value) == L"47" && SendMessageW(combo.hwndItem, EM_GETSEL, 0, 0) == MAKELONG(0, 1),
          "Keep the partially selected threshold draft");
    SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(actual, actual), reinterpret_cast<LPARAM>(&proposed));
    check(settings.open(0), "Return to general settings after changing monitors");
}
} // namespace

void settings_presentation(bool chinese) {
    Preferences prefs;
    prefs.language = chinese ? Language::Chinese : Language::English;
    prefs.appearance = Appearance::Light;
    const HotkeyRegistrations registered{};
    Settings settings(nullptr, prefs, registered, [](Preferences) { return PreferenceChange{}; }, [] {});
    check(settings.open(0), "Open the native settings form");
    const auto window = settings.window();
    const auto dpi = static_cast<int>(GetDpiForWindow(window));
    for (int page = 0; page < 4; ++page) {
        check(settings.open(page), "Select a native settings page");
        const auto tabs = GetDlgItem(window, Tabs);
        check(TabCtrl_GetItemCount(tabs) == 4 && TabCtrl_GetCurSel(tabs) == page, "Retain the four native tabs");
        wchar_t name[80]{};
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = name;
        item.cchTextMax = static_cast<int>(std::size(name));
        check(TabCtrl_GetItem(tabs, page, &item) && name[0] && !std::wcschr(name, L'&'),
              "Express the complete tab title without a Win32 accelerator prefix");
        RECT header{};
        GetWindowRect(tabs, &header);
        for (auto child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
            // Measure the controls requested by the page even if its desktop is not currently displayed.
            if (settings_header_item(GetDlgCtrlID(child)) || !(GetWindowLongPtrW(child, GWL_STYLE) & WS_VISIBLE)) continue;
            RECT bounds{};
            GetWindowRect(child, &bounds);
            check(bounds.top >= header.bottom, "Keep every control below the tab strip on all four pages");
            wchar_t type[24]{};
            GetClassNameW(child, type, static_cast<int>(std::size(type)));
            if (_wcsicmp(type, WC_BUTTONW) != 0) continue;
            wchar_t value[256]{};
            GetWindowTextW(child, value, static_cast<int>(std::size(value)));
            const std::wstring_view text(value);
            if (text.empty()) continue;
            const auto dc = GetDC(child);
            const auto saved = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(child, WM_GETFONT, 0, 0)));
            SIZE extent{};
            GetTextExtentPoint32W(dc, text.data(), static_cast<int>(text.size()), &extent);
            SelectObject(dc, saved);
            ReleaseDC(child, dc);
            const bool box = (GetWindowLongPtrW(child, GWL_STYLE) & BS_TYPEMASK) == BS_AUTOCHECKBOX;
            check(extent.cx + MulDiv(box ? 22 : 6, dpi, 96) <= bounds.right - bounds.left,
                  "Show every setting action without clipping");
        }
    }
    check(settings.open(3), "Open Models and services page");
    check(GetDlgItem(window, MoveTranslationServiceUp) != nullptr && GetDlgItem(window, MoveTranslationServiceDown) != nullptr,
          "Expose service reorder buttons on the Models and services page");
    check(settings.open(2), "Open OCR and translation page");
    check(GetDlgItem(window, CustomizeSelectionActionsId) != nullptr && GetDlgItem(window, SpeechVoiceId) != nullptr,
          "Expose the selection action bar customize button and preferred speech voice selector");
    check(settings.open(0), "Return to the general page");
    check(GetDlgItem(window, QuickTipsId) != nullptr && GetDlgItem(window, RecordingAudioTracksId) != nullptr,
          "Expose the Quick tips button and separate MP4 audio tracks toggle in General settings");
    const auto surface = GetDlgItem(window, SurfaceStyleId);
    check(surface && SendMessageW(surface, CB_GETCOUNT, 0, 0) == 3 && SendMessageW(surface, CB_GETCURSEL, 0, 0) == 0,
          "Expose Classic/Frosted/Glass surface styles in General settings");
    SendMessageW(surface, CB_SETCURSEL, static_cast<WPARAM>(SurfaceStyle::Frosted), 0);
    SendMessageW(window, WM_COMMAND, MAKEWPARAM(SurfaceStyleId, CBN_SELCHANGE), reinterpret_cast<LPARAM>(surface));
    check(prefs.surface_style == SurfaceStyle::Frosted, "Update surface style when selected");
    shrink_and_scroll(settings);
    scale_while_editing(settings, prefs);
    if (!high_contrast()) {
        const auto box = GetDlgItem(window, WatermarkId);
        for (auto theme : {Appearance::Dark, Appearance::Light}) {
            prefs.appearance = theme;
            SendMessageW(window, WM_THEMECHANGED, 0, 0);
            const auto dc = GetDC(box);
            SendMessageW(window, WM_CTLCOLOREDIT, reinterpret_cast<WPARAM>(dc), reinterpret_cast<LPARAM>(box));
            const int contrast = GetGValue(GetTextColor(dc)) - GetGValue(GetBkColor(dc));
            ReleaseDC(box, dc);
            check(theme == Appearance::Dark ? contrast > 100 : contrast < -100,
                  "Switch form colors and keep native edit text legible in both themes");
            check(GetDlgItem(window, WatermarkId) == box, "Keep the focused form intact when changing theme");
        }
    }
}

void settings_header_tests(bool chinese) {
    Preferences prefs;
    prefs.language = chinese ? Language::Chinese : Language::English;
    prefs.appearance = Appearance::Light;
    HotkeyRegistrations registered{};
    const auto host = CreateWindowW(L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(host != nullptr, "Create a private host for update messages");
    struct Close { HWND host; ~Close() { DestroyWindow(host); } } close{host};
    Settings settings(host, prefs, registered, [&](Preferences next) {
        prefs.hotkeys = next.hotkeys;
        registered.fill(true);
        return PreferenceChange{ApplyPreferences::Saved};
    }, [] {});
    check(!settings_window_pinned() && settings.open(0), "Open an unpinned settings window");
    const auto window = settings.window();
    const auto button = [&](int id) { return GetDlgItem(window, id); };
    const auto click = [&](int id) { SendMessageW(button(id), BM_CLICK, 0, 0); };
    const auto caption = [&](int id, LONG child = CHILDID_SELF) {
        ComPtr<IAccessible> accessible;
        check(SUCCEEDED(AccessibleObjectFromWindow(button(id), msaa::client_id, IID_IAccessible,
            reinterpret_cast<void**>(accessible.GetAddressOf()))), "Get the accessible header control");
        VARIANT self{};
        self.vt = VT_I4;
        self.lVal = child;
        BSTR value{};
        accessible->get_accName(self, &value);
        std::wstring text = value ? value : L"";
        SysFreeString(value);
        return text;
    };
    for (auto dpi : {96, 144, 120, 192, 96}) {
        const auto u = [dpi](int n) { return MulDiv(n, dpi, 96); };
        RECT frame{};
        GetWindowRect(window, &frame);
        SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&frame));
        for (const int width : {780, 680, 620, 540, 780}) {
            RECT outer{0, 0, u(width), u(580)};
            AdjustWindowRectExForDpi(&outer, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, FALSE, 0, dpi);
            SetWindowPos(window, nullptr, -10000, -10000, outer.right - outer.left, outer.bottom - outer.top,
                         SWP_NOACTIVATE | SWP_NOZORDER);
            for (const auto update : {false, true, false}) {
                settings.set_available_update(update ? L"v9.8.7" : L"");
                const auto tabs = button(Tabs);
                const auto brand = client_bounds(button(UpdateSettings), window);
                const auto nav = client_bounds(tabs, window);
                const auto theme = client_bounds(button(HeaderThemeId), window);
                const auto project = client_bounds(button(HeaderProjectId), window);
                const auto pin = client_bounds(button(HeaderPinId), window);
                check(brand.right <= nav.left && nav.right <= theme.left && theme.right <= project.left &&
                      project.right <= pin.left && pin.right <= u(std::max(width, 780)), "Separate all header controls");
                RECT client{};
                GetClientRect(window, &client);
                // Windows can cap even a programmatic resize to the work area of a small test display.
                if (client.right >= u(600) && !high_contrast()) {
                    check(pin.right <= client.right, "Fit all actions at 620 DIP including the reserved scrollbar");
                } else if (pin.right > client.right) {
                    SetFocus(button(HeaderPinId));
                    check(visible_in_form(window, button(HeaderPinId)), "Reveal the pin button below the minimum width");
                    SetFocus(button(UpdateSettings));
                    check(visible_in_form(window, button(UpdateSettings)) && GetScrollPos(window, SB_HORZ) == 0,
                          "Return to the version action on an extremely small display");
                }
                check(nav.height() == u(34) && std::abs(nav.left - brand.right - (theme.left - nav.right)) <= 1,
                      "Center the 34 DIP native hit strip in the remaining space");
                for (int id : {UpdateSettings, Tabs, HeaderThemeId, HeaderProjectId, HeaderPinId}) {
                    const auto control = button(id);
                    const auto style = GetWindowLongPtrW(control, GWL_STYLE);
                    const auto box = client_bounds(control, window);
                    check((style & WS_TABSTOP) && (style & WS_VISIBLE) && std::abs(box.top + box.bottom - u(50)) <= 1,
                          "Keep all five keyboard entry points on the same centerline");
                }
                int shortest = nav.width(), longest = 0;
                for (int i = 0; i < 4; ++i) {
                    RECT slot{};
                    check(TabCtrl_GetItemRect(tabs, i, &slot) && slot.left >= 0 && slot.right <= nav.width() &&
                          slot.bottom - slot.top >= u(34), "Retain native tab bounds and target heights");
                    const int size = static_cast<int>(slot.right - slot.left);
                    shortest = std::min(shortest, size);
                    longest = std::max(longest, size);
                    for (const int row : {1, u(34) - 1}) {
                        TCHITTESTINFO info{};
                        info.pt = {(slot.left + slot.right) / 2, row};
                        check(TabCtrl_HitTest(tabs, &info) == i, "Hit the entire height of each native tab");
                    }
                }
                const auto scroller = FindWindowExW(tabs, nullptr, UPDOWN_CLASSW, nullptr);
                check(longest > shortest && (!scroller || !(GetWindowLongPtrW(scroller, GWL_STYLE) & WS_VISIBLE)),
                      "Size by caption and avoid the tab control's overflow buttons");
                check(!caption(HeaderThemeId).empty() && caption(HeaderProjectId).find(L"GitHub") != std::wstring::npos &&
                      !caption(HeaderPinId).empty() && (caption(UpdateSettings).find(L"9.8.7") != std::wstring::npos) == update,
                      "Expose a full localized description, including the current update action");
                click(UpdateSettings);
                MSG notice{};
                check(PeekMessageW(&notice, host, show_release_check, show_release_check, PM_REMOVE) &&
                      !!notice.wParam == update && reinterpret_cast<HWND>(notice.lParam) == window,
                      "Switch between checking and opening a release without accessing the network in tests");
            }
        }
    }
    click(HeaderPinId);
    check(settings_window_pinned() && (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST),
          "Pin settings independently of result windows");
    for (int page = 0; page < 4; ++page) {
        check(settings.open(page) && TabCtrl_GetCurSel(button(Tabs)) == page &&
              IsDlgButtonChecked(window, HeaderPinId) == BST_CHECKED, "Keep the header state across all pages");
        for (auto child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
            if (settings_header_item(GetDlgCtrlID(child)) || !(GetWindowLongPtrW(child, GWL_STYLE) & WS_VISIBLE)) continue;
            check(client_bounds(child, window).top >= 50, "Each visible page control starts below the single-row header");
        }
    }
    const auto name = button(TranslationName);
    SetWindowTextW(name, L"draft label");
    click(HeaderThemeId);
    wchar_t value[32]{};
    GetWindowTextW(name, value, 32);
    check(prefs.appearance == Appearance::Dark && std::wstring_view(value) == L"draft label",
          "Quick appearance switching preserves an unfinished service edit");
    click(HeaderPinId);
    check(!settings_window_pinned() && !(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST),
          "Unpin and persist the change");
    check(settings.open(0), "Return to the first page");
    const auto tabs = button(Tabs);
    SetFocus(tabs);
    SendMessageW(tabs, WM_KEYDOWN, VK_RIGHT, 1);
    MSG changed{};
    while (PeekMessageW(&changed, window, WM_APP + 41, WM_APP + 41, PM_REMOVE)) DispatchMessageW(&changed);
    check(TabCtrl_GetCurSel(button(Tabs)) == 1 && GetFocus() == button(Tabs),
          "Right arrow switches the page and returns focus to the rebuilt tab control");
    click(SwitchShortcutPage);
    check(settings.open(2) && caption(SelectionHelpId).find(prefs.label(L"增强划词", L"Enhanced Selection")) != std::wstring::npos &&
          !caption(OcrCloudNotice).empty(), "Keep selection guidance and the cloud upload notice accessible");
    click(SelectionShortcutId);
    while (PeekMessageW(&changed, window, WM_APP + 41, WM_APP + 41, PM_REMOVE)) DispatchMessageW(&changed);
    const auto shortcut = button(ShortcutFirst + static_cast<int>(Shortcut::Translation));
    check(shortcut && GetFocus() == shortcut && TabCtrl_GetCurSel(button(Tabs)) == 1,
          "Jump directly to the translation hotkey even after editing canvas shortcuts");
    const auto shortcut_value = [&] {
        ComPtr<IAccessible> accessible;
        check(SUCCEEDED(AccessibleObjectFromWindow(shortcut, msaa::client_id, IID_IAccessible,
            reinterpret_cast<void**>(accessible.GetAddressOf()))), "Read the translation hotkey");
        VARIANT self{};
        self.vt = VT_I4;
        self.lVal = CHILDID_SELF;
        BSTR value{};
        accessible->get_accValue(self, &value);
        std::wstring text = value ? value : L"";
        SysFreeString(value);
        return text;
    };
    constexpr auto index = static_cast<size_t>(Shortcut::Translation);
    check(caption(GetDlgCtrlID(shortcut)) == prefs.label(L"划词与文本翻译", L"Text translation") &&
          shortcut_value().find(prefs.label(L"冲突", L"conflict")) != std::wstring::npos,
          "Describe shortcut conflicts without relying on color");
    // SetKeyboardState updates only the current test thread's queue. No input is sent to the desktop.
    struct Keyboard {
        BYTE prior[256]{};
        ~Keyboard() { SetKeyboardState(prior); }
    } keyboard;
    BYTE keys[256]{};
    check(GetKeyboardState(keyboard.prior) && SetKeyboardState(keys), "Isolate the keyboard fixture");
    const auto initial = prefs.hotkeys[index];
    const auto tap_control = [&] {
        keys[VK_CONTROL] = keys[VK_LCONTROL] = 0x80;
        SetKeyboardState(keys);
        SendMessageW(shortcut, WM_KEYDOWN, VK_CONTROL, 1);
        keys[VK_CONTROL] = keys[VK_LCONTROL] = 0;
        SetKeyboardState(keys);
        SendMessageW(shortcut, WM_KEYUP, VK_CONTROL, 1);
    };
    tap_control();
    check(shortcut_value().starts_with(L"Ctrl …") && prefs.hotkeys[index] == initial, "Preview a first modifier tap");
    SetFocus(button(Tabs));
    check(prefs.hotkeys[index] == initial, "Leaving after a single modifier tap preserves the previous shortcut");
    SetFocus(shortcut);
    tap_control();
    tap_control();
    check(prefs.hotkeys[index].is_modifier_only() && prefs.hotkeys[index].double_tap && shortcut_value() == L"Ctrl×2",
          "Complete and announce a double modifier binding");
    SendMessageW(shortcut, WM_KEYDOWN, VK_F8, 1);
    check(shortcut_value().starts_with(L"F8 …") && prefs.hotkeys[index].is_modifier_only(),
          "The pending chord is visible before it is committed");
    SendMessageW(shortcut, WM_KEYDOWN, VK_F8, 1);
    check(shortcut_value() == L"F8 ×2" && prefs.hotkeys[index] == Hotkey{0, VK_F8, true},
          "Complete a second function-key tap without keeping the preview");
    SendMessageW(shortcut, WM_KEYDOWN, VK_F7, 1);
    SetFocus(button(Tabs));
    check(shortcut_value() == L"F7" && prefs.hotkeys[index] == Hotkey{0, VK_F7, false},
          "Leaving a pending function key commits it as a single shortcut");

    auto& profiles = prefs.translation_profiles;
    profiles.entries.resize(4);
    for (auto& entry : profiles.entries) {
        entry.connection.enabled = true;
        entry.connection.protocol = TranslationProtocol::Offline;
    }
    profiles.entries[0].name = L"Source";
    profiles.entries[1].name = L"Alternate";
    profiles.entries[2].connection.enabled = false;
    profiles.entries[3].connection.protocol = TranslationProtocol::ChatCompletions;
    profiles.primary = 0;
    check(settings.open(3), "Show distinct service states");
    const auto list = button(TranslationServiceListId);
    check(SendMessageW(list, LB_SETCURSEL, 1, 0) == 1, "Select a different service to edit");
    SendMessageW(window, WM_COMMAND, MAKEWPARAM(TranslationServiceListId, LBN_SELCHANGE), reinterpret_cast<LPARAM>(list));
    while (PeekMessageW(&changed, window, WM_APP + 67, WM_APP + 67, PM_REMOVE)) DispatchMessageW(&changed);
    check(profiles.primary == 0 && SendMessageW(button(TranslationServiceListId), LB_GETCURSEL, 0, 0) == 1,
          "Selecting a service to edit does not make it the default");
    for (const auto& [child_id, state] : std::array{std::pair{1, prefs.label(L"使用中", L"In use")},
                                                std::pair{2, prefs.label(L"已启用", L"Enabled")},
                                                std::pair{3, prefs.label(L"已停用", L"Disabled")},
                                                std::pair{4, prefs.label(L"待配置", L"Needs setup")}}) {
        check(caption(TranslationServiceListId, child_id).find(state) != std::wstring::npos,
              "Read the saved state of each service through the native accessible list");
    }
}
