#include "loopback_http.hpp"
#include "win/screen.hpp"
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
            if (child == tabs || !IsWindowVisible(child)) continue;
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
