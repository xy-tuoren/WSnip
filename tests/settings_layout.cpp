#include "loopback_http.hpp"
#include "win/screen.hpp"
#include "win/messages.hpp"
#include "win/quick_tips.hpp"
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

int vertical_offset(HWND window) {
    return GetScrollPos(GetDlgItem(window, PageScrollbarId), SB_CTL);
}

bool has_page_scrollbar(HWND window) {
    const auto bar = GetDlgItem(window, PageScrollbarId);
    return bar && (GetWindowLongPtrW(bar, GWL_STYLE) & WS_VISIBLE) &&
           !(GetWindowLongPtrW(window, GWL_STYLE) & WS_VSCROLL);
}

bool visible_in_form(HWND window, HWND control) {
    RECT client{};
    GetClientRect(window, &client);
    const auto bounds = client_bounds(control, window);
    return !bounds.empty() && intersect(rect(client), bounds) == bounds;
}

struct TipsCheck {
    static constexpr UINT inspect = WM_APP + 301;
    bool found{}, responsive{true}, readable{}, compact{true}, scrollable{true};
    static LRESULT CALLBACK callback(HWND host, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref) {
        if (msg != inspect) return DefSubclassProc(host, msg, wp, lp);
        auto& test = *reinterpret_cast<TipsCheck*>(ref);
        HWND window{};
        EnumThreadWindows(GetCurrentThreadId(), [](HWND item, LPARAM data) -> BOOL {
            wchar_t name[32]{};
            GetClassNameW(item, name, static_cast<int>(std::size(name)));
            if (std::wcscmp(name, L"WSnip.QuickTips")) return TRUE;
            *reinterpret_cast<HWND*>(data) = item;
            return FALSE;
        }, reinterpret_cast<LPARAM>(&window));
        if (!window) { PostQuitMessage(1); return 0; }
        const auto ok = GetDlgItem(window, IDOK);
        // The regular test suite can run on a noninteractive desktop.
        // The hosted portable test separately waits for the visible modal.
        test.found = ok && (GetWindowLongPtrW(ok, GWL_STYLE) & WS_VISIBLE);
        for (int dpi : {96, 144, 192, 96}) {
            const auto u = [dpi](int n) { return MulDiv(n, dpi, 96); };
            RECT proposed{};
            GetWindowRect(window, &proposed);
            SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&proposed));
            const auto button = client_bounds(ok, window);
            test.responsive &= button.height() == u(30) && visible_in_form(window, ok);
            RECT outer{0, 0, u(362), u(350)};
            AdjustWindowRectExForDpi(&outer, static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE)), FALSE,
                                     static_cast<DWORD>(GetWindowLongPtrW(window, GWL_EXSTYLE)), GetDpiForWindow(window));
            SetWindowPos(window, nullptr, 0, 0, outer.right - outer.left, outer.bottom - outer.top,
                         SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE);
            test.compact &= visible_in_form(window, ok);
            SendMessageW(window, WM_KEYDOWN, VK_END, 1);
            test.scrollable &= GetScrollPos(window, SB_VERT) > 0;
            SendMessageW(window, WM_KEYDOWN, VK_HOME, 1);
            test.scrollable &= GetScrollPos(window, SB_VERT) == 0;
        }
        ComPtr<IAccessible> accessible;
        if (SUCCEEDED(AccessibleObjectFromWindow(ok, msaa::client_id, IID_IAccessible,
                    reinterpret_cast<void**>(accessible.GetAddressOf())))) {
            VARIANT self{};
            self.vt = VT_I4;
            self.lVal = CHILDID_SELF;
            BSTR text{};
            accessible->get_accDescription(self, &text);
            test.readable = text && std::wcsstr(text, L"Esc") && std::wcsstr(text, L"Ctrl+V");
            SysFreeString(text);
        }
        PostMessageW(window, WM_CLOSE, 0, 0);
        return 0;
    }
};

// Native STATIC children paint with GDI on top of a Direct2D card. Compare both surfaces at
// the same client position, including when this test runs without an input desktop.
void check_card_background(HWND window, const Preferences& prefs) {
    if (high_contrast()) return;
    const auto label = FindWindowExW(window, nullptr, L"STATIC", prefs.label(L"外观模式", L"Appearance"));
    check(label != nullptr, "Find the first label on the appearance card");
    const auto bounds = client_bounds(label, window);
    RECT client{};
    GetClientRect(window, &client);
    BgraDib buffer;
    check(buffer.resize({static_cast<int>(client.right), static_cast<int>(client.bottom)}), "Allocate a page image");
    const auto image = buffer.dc();
    SendMessageW(window, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(image), PRF_CLIENT);
    const auto card = GetPixel(image, bounds.left + bounds.width() / 2, bounds.top + bounds.height() / 2);
    SendMessageW(window, WM_CTLCOLORSTATIC, reinterpret_cast<WPARAM>(image), reinterpret_cast<LPARAM>(label));
    const auto background = GetBkColor(image);
    check(card != CLR_INVALID && std::abs(GetRValue(card) - GetRValue(background)) <= 1 &&
          std::abs(GetGValue(card) - GetGValue(background)) <= 1 && std::abs(GetBValue(card) - GetBValue(background)) <= 1,
          "Native label backgrounds must match the painted card");
}

void check_selected_icon(HWND window, HWND tabs, int index, int dpi, const Preferences& prefs) {
    const auto u = [dpi](int n) { return MulDiv(n, dpi, 96); };
    RECT form{}, strip{}, tab{};
    GetClientRect(window, &form);
    if (high_contrast() || form.right < u(780)) return;
    GetClientRect(tabs, &strip);
    check(TabCtrl_GetItemRect(tabs, index, &tab), "Read the selected tab bounds");
    BgraDib buffer;
    check(buffer.resize({static_cast<int>(strip.right), static_cast<int>(strip.bottom)}), "Allocate a tab image");
    SendMessageW(tabs, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(buffer.dc()), PRF_CLIENT);
    // Look inside the pill, away from the blue keyboard focus outline. A long caption
    // must not displace the icon when its font weight changes on selection.
    const int middle = static_cast<int>(strip.bottom) / 2;
    const auto accent = to_colorref(UiTheme::load(prefs.appearance, prefs.surface_style).accent);
    int accent_pixels = 0;
    for (int y = middle - u(6); y <= middle + u(6); ++y) {
        for (int x = static_cast<int>(tab.left) + u(5); x < tab.left + u(30); ++x) {
            const auto pixel = GetPixel(buffer.dc(), x, y);
            if (std::abs(GetRValue(pixel) - GetRValue(accent)) <= 40 &&
                std::abs(GetGValue(pixel) - GetGValue(accent)) <= 40 &&
                std::abs(GetBValue(pixel) - GetBValue(accent)) <= 40)
                ++accent_pixels;
        }
    }
    check(accent_pixels >= 3, "Keep the selected tab icon visible on a full-width settings page");
}

void check_compact_form(Settings& settings, int dpi, bool chinese) {
    const auto window = settings.window();
    const auto u = [dpi](int n) { return MulDiv(n, dpi, 96); };
    const auto bounds = [window](int id) { return client_bounds(GetDlgItem(window, id), window); };
    RECT original{};
    GetWindowRect(window, &original);
    SetWindowPos(window, nullptr, 0, 0, u(500), u(340), SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER);
    for (int page : {0, 1, 2, 3}) {
        check(settings.open(page), "Open each page at minimum width");
        RECT client{};
        GetClientRect(window, &client);
        check(!(GetWindowLongPtrW(window, GWL_STYLE) & WS_HSCROLL), "Show complete rows at the minimum track width");
        const int limit = has_page_scrollbar(window) ? bounds(PageScrollbarId).left : static_cast<int>(client.right);
        for (auto item = GetWindow(window, GW_CHILD); item; item = GetWindow(item, GW_HWNDNEXT)) {
            const auto id = GetDlgCtrlID(item);
            if (settings_header_item(id) || settings_footer_item(id) || id == PageScrollbarId ||
                !(GetWindowLongPtrW(item, GWL_STYLE) & WS_VISIBLE)) continue;
            const auto box = client_bounds(item, window);
            check(box.left >= 0 && box.right <= limit && box.width() > 0, "Keep all settings rows beside the scrollbar");
        }
        if (page == 0) {
            check(bounds(AppearanceId).width() >= u(200) && bounds(CaptureToolId).width() >= u(158) &&
                  bounds(SelectionStatusId).right <= limit,
                  "Keep choices and switches on screen");
            if (!high_contrast() && !chinese) {
                const auto preview = GetDlgItem(window, QuickPreviewId);
                const int width = bounds(QuickPreviewId).width();
                const auto pick = [&](int tenth, int expected) {
                    SendMessageW(preview, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(width * tenth / 10, u(10)));
                    check(SendMessageW(preview, CB_GETCURSEL, 0, 0) == expected,
                          "The narrow Off segment leaves room for the two long English choices");
                };
                pick(1, 0);
                pick(3, 1);
                pick(9, 2);
                pick(3, 1);
            }
        } else if (page == 1) {
            check(bounds(ShortcutPresetChoice).width() >= u(128) &&
                  bounds(ShortcutPresetChoice).top >= bounds(CurrentShortcutPage).bottom &&
                  bounds(ShortcutPresetChoice).bottom <= bounds(GlobalShortcutsEnabled).top,
                  "Reflow shortcut presets below the page switcher");
        } else if (page == 2) {
            const auto limit_field = GetDlgItem(window, OcrAutoLineLimit);
            if (limit_field) check(client_bounds(GetWindow(limit_field, GW_HWNDPREV), window).right < bounds(OcrAutoLineLimit).left,
                                   "Leave space between each threshold and its label");
            check(bounds(CloudOcrSettings).right < bounds(TestOcr).left &&
                  bounds(FormulaWrapId).right < bounds(TestFormula).left, "Separate narrow recognition actions");
        } else {
            const auto details = GetDlgItem(window, ModelAdvanced);
            check(details && bounds(LlmPresetMenu).bottom <= bounds(TranslationProtocolId).top &&
                  bounds(TranslationEndpoint).bottom <= bounds(TranslationKey).top &&
                  bounds(TranslationKey).bottom <= bounds(TranslationModel).top &&
                  bounds(TranslationModel).bottom <= bounds(ModelAdvanced).top,
                  "Order preset, protocol, endpoint, key and model before the optional settings");
            if (!(GetWindowLongPtrW(GetDlgItem(window, TranslationName), GWL_STYLE) & WS_VISIBLE))
                SendMessageW(details, BM_CLICK, 0, 0);
            check(bounds(TranslationName).top > bounds(TranslationServiceListId).bottom &&
                  bounds(TranslationName).width() >= u(200), "Show the model editor below the service list");
            const auto save = GetDlgItem(window, SaveTranslation);
            SetFocus(save);
            check(GetFocus() == save && visible_in_form(window, save) && bounds(SaveTranslation).bottom <= bounds(QuickTipsId).top,
                  "Scroll to the lower service editor when focused");
            const auto field = GetDlgItem(window, TranslationName);
            SetFocus(field);
            SetWindowTextW(field, L"Narrow layout draft");
            SendMessageW(field, EM_SETSEL, 2, 7);
            for (int width : {720, 500}) {
                SetWindowPos(window, nullptr, 0, 0, u(width), u(340), SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER);
                wchar_t name[32]{};
                GetWindowTextW(field, name, static_cast<int>(std::size(name)));
                check(GetFocus() == field && visible_in_form(window, field) &&
                      bounds(TranslationName).top >= bounds(Tabs).bottom &&
                      bounds(TranslationName).bottom <= bounds(QuickTipsId).top &&
                      std::wstring_view(name) == L"Narrow layout draft" &&
                      SendMessageW(field, EM_GETSEL, 0, 0) == MAKELONG(2, 7),
                      "Resizing keeps the focused draft and its selection in the visible body");
            }
        }
    }
    check(settings.open(0), "Leave compact settings on the first page");
    SetWindowPos(window, nullptr, 0, 0, original.right - original.left, original.bottom - original.top,
                 SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER);
}

LRESULT CALLBACK small_display(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    const auto result = DefSubclassProc(hwnd, msg, wp, lp);
    if (msg == WM_GETMINMAXINFO) reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize.x = 1;
    return result;
}

void shrink_and_scroll(Settings& settings, int compact_dpi = 0) {
    const auto window = settings.window();
    const auto field = GetDlgItem(window, LanguageId);
    const auto close = GetDlgItem(window, CloseId);
    const auto last = GetDlgItem(window, DiagnosticSettings);
    const auto originally_scrolled = Point{GetScrollPos(window, SB_HORZ), vertical_offset(window)};
    const auto tabs = GetDlgItem(window, Tabs);
    const auto start = client_bounds(close, window);
    RECT original{};
    GetWindowRect(window, &original);
    if (compact_dpi) check(SetWindowSubclass(window, small_display, 9, 0), "Simulate a work area below minimum width");
    const int width = compact_dpi ? MulDiv(440, compact_dpi, 96) : 560;
    SetWindowPos(window, nullptr, 0, 0, width, 340, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER);
    if (compact_dpi) RemoveWindowSubclass(window, small_display, 9);
    check(!!(GetWindowLongPtrW(window, GWL_STYLE) & WS_HSCROLL) == (compact_dpi != 0) && has_page_scrollbar(window),
          "Offer horizontal scrolling only below the compact form width");
    const auto pinned = client_bounds(close, window);
    check(visible_in_form(window, close) && !visible_in_form(window, last), "Only the page body scrolls past the fixed bars");
    const auto first = GetDlgItem(window, AppearanceId);
    const auto before = client_bounds(first, window);
    const auto bar = client_bounds(GetDlgItem(window, PageScrollbarId), window);
    check(bar.top >= client_bounds(tabs, window).bottom && bar.bottom <= client_bounds(GetDlgItem(window, QuickTipsId), window).top,
          "The page scrollbar stays between the two pinned bars");
    SetFocus(last);
    check(GetFocus() == last && visible_in_form(window, last) &&
          client_bounds(last, window).bottom <= client_bounds(GetDlgItem(window, QuickTipsId), window).top,
          "Keyboard focus reveals the last action above the footer");
    const auto region = CreateRectRgn(0, 0, 1, 1);
    const bool clipped = region && GetWindowRgn(first, region) == NULLREGION;
    if (region) DeleteObject(region);
    check(clipped && (GetWindowLongPtrW(first, GWL_STYLE) & WS_CLIPSIBLINGS),
          "Clip off-screen settings so native child controls cannot paint over the fixed bars");
    SetFocus(field);
    const auto label = GetWindow(field, GW_HWNDPREV);
    const auto pair = client_bounds(field, window).right - client_bounds(label, window).left;
    RECT available{};
    GetClientRect(window, &available);
    if (pair + MulDiv(12, static_cast<int>(GetDpiForWindow(window)), 96) <= available.right)
        check(visible_in_form(window, field) && visible_in_form(window, label), "Keep the focused field and its label together");
    SetFocus(tabs);
    check(vertical_offset(window) == 0 && GetScrollPos(window, SB_HORZ) == 0, "Focusing the tab strip returns to the start");
    check(client_bounds(first, window) == before, "Return scrolled controls to their original positions");
    const auto selected = SendMessageW(field, CB_GETCURSEL, 0, 0);
    MSG wheel{};
    wheel.hwnd = field;
    wheel.message = WM_MOUSEWHEEL;
    wheel.wParam = MAKEWPARAM(0, -WHEEL_DELTA / 2);
    check(settings.route(wheel) && settings.route(wheel), "Scroll the page over a closed selector");
    UINT lines{};
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
    check(!lines || vertical_offset(window) > 0, "Honor partial wheel input on the clipped page");
    check(SendMessageW(field, CB_GETCURSEL, 0, 0) == selected, "Scrolling cannot edit the interface language");
    SendMessageW(window, WM_VSCROLL, SB_BOTTOM, 0);
    SendMessageW(window, WM_HSCROLL, SB_RIGHT, 0);
    check(visible_in_form(window, last) && client_bounds(close, window) == pinned,
          "Reach the last action with native scrollbars without moving Close");
    SendMessageW(window, WM_HSCROLL, SB_LINELEFT, 0);
    SendMessageW(window, WM_VSCROLL, SB_PAGEUP, 0);
    check(!visible_in_form(window, last) && client_bounds(close, window) == pinned, "Respond to native page and line requests");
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
          Point{GetScrollPos(window, SB_HORZ), vertical_offset(window)} == originally_scrolled,
          "Restore the exact layout without accumulating scroll drift");
}

void check_service_templates(HWND window, const Preferences& prefs) {
    const auto service_count = prefs.translation_profiles.entries.size();
    const auto backup_count = SendDlgItemMessageW(window, TranslationBackupId, CB_GETCOUNT, 0, 0);
    const auto saved = prefs.translation_profiles.primary;
    const auto button = [&](int id) { return GetDlgItem(window, id); };
    const auto choose = [&](int id) {
        check(button(id) && IsWindowEnabled(button(id)), "Expose the service action on an empty profile");
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(id, BN_CLICKED), reinterpret_cast<LPARAM>(button(id)));
    };
    constexpr TranslationProtocol protocols[]{TranslationProtocol::Offline, TranslationProtocol::GoogleDirect,
        TranslationProtocol::Tencent, TranslationProtocol::Baidu, TranslationProtocol::Microsoft, TranslationProtocol::DeepL};
    for (size_t i = 0; i < std::size(protocols); ++i) {
        SetDlgItemTextW(window, TranslationKey, L"fixture-only");
        choose(ServiceTemplateFirst + static_cast<int>(i));
        const auto protocol = protocols[i];
        check(SendDlgItemMessageW(window, TranslationProtocolId, CB_GETCURSEL, 0, 0) == static_cast<LRESULT>(protocol) &&
              GetWindowTextLengthW(button(TranslationName)) && !GetWindowTextLengthW(button(TranslationKey)) &&
              IsDlgButtonChecked(window, TranslationEnabled) == BST_UNCHECKED, "Start an independent, disabled draft without credentials");
        check(SendDlgItemMessageW(window, TranslationBackupId, CB_GETCOUNT, 0, 0) == backup_count &&
              !IsWindowEnabled(button(DefaultTranslationService)), "Keep drafts outside the default and backup choices");
        if (protocol == TranslationProtocol::DeepL || protocol == TranslationProtocol::Microsoft)
            check(GetWindowTextLengthW(button(TranslationEndpoint)) > 0, "Populate the provider's required endpoint");
        choose(RemoveTranslationService);
        check(prefs.translation_profiles.entries.size() == service_count && prefs.translation_profiles.primary == saved &&
              SendDlgItemMessageW(window, TranslationServiceListId, LB_GETCOUNT, 0, 0) == static_cast<LRESULT>(service_count),
              "Canceling a template keeps the original service list");
    }
}

void check_service_protocols(HWND window) {
    const auto combo = GetDlgItem(window, TranslationProtocolId);
    const auto chooser = [&](int index) {
        check(SendMessageW(combo, CB_SETCURSEL, index, 0) == index, "Select a translation protocol");
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(TranslationProtocolId, CBN_SELCHANGE), reinterpret_cast<LPARAM>(combo));
    };
    const int initial = static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0));
    const auto shown = [&](int id) {
        const auto control = GetDlgItem(window, id);
        return control && (GetWindowLongPtrW(control, GWL_STYLE) & WS_VISIBLE);
    };
    for (int index = 0; index < static_cast<int>(TranslationProtocol::Count); ++index) {
        chooser(index);
        const auto protocol = static_cast<TranslationProtocol>(index);
        const bool model = translation_uses_model(protocol);
        const bool key = protocol != TranslationProtocol::Offline && protocol != TranslationProtocol::GoogleDirect;
        check(shown(TranslationModel) == model && shown(ModelAdvanced) == model && shown(LlmPresetMenu) == model &&
              shown(TranslationKey) == key && shown(PasteTranslationKey) == key && shown(RevealTranslationKey) == key,
              "Show model and credential actions only for applicable protocols");
        check(!GetWindowTextLengthW(GetDlgItem(window, TranslationKey)) && !IsWindowEnabled(GetDlgItem(window, RevealTranslationKey)),
              "Changing protocol clears and masks the draft");
        std::vector<Rect> placed;
        for (const auto id : {ModelPresetLabel, LlmPresetMenu, OpenProviderConsole, TranslationProtocolId,
                 TranslationEndpointLabel, TranslationEndpoint, TranslationNameLabel, TranslationName, TranslationRegion,
                 TranslationAppId, TranslationTmtRegion, TranslationKeyLabel, TranslationKey, PasteTranslationKey,
                 RevealTranslationKey, ClearTranslationKey, TranslationModelLabel, TranslationModel, FetchTranslationModels,
                 PickTranslationModel, ModelAdvanced, ModelHeadersLabel, ModelHeaders, WebhookBody, WebhookPath,
                 OfflineSetupHint, TranslationPrivacy, WebhookPrivacy, TranslationStatus, TestTranslation,
                 TranslationEnabled, SaveTranslation}) {
            if (!shown(id)) continue;
            const auto bounds = client_bounds(GetDlgItem(window, id), window);
            check(!bounds.empty(), "Give each visible service field a usable area");
            for (auto previous : placed)
                check(intersect(previous, bounds).empty(), "Keep every provider's controls in separate rows and columns");
            placed.push_back(bounds);
        }
        if (key) SetDlgItemTextW(window, TranslationKey, L"test-only");
    }
    chooser(initial);
}

std::wstring control_caption(HWND control, LONG child = CHILDID_SELF, bool description = false) {
    ComPtr<IAccessible> accessible;
    check(SUCCEEDED(AccessibleObjectFromWindow(control, msaa::client_id, IID_IAccessible,
        reinterpret_cast<void**>(accessible.GetAddressOf()))), "Get the accessible settings control");
    VARIANT self{};
    self.vt = VT_I4;
    self.lVal = child;
    BSTR value{};
    if (description) accessible->get_accDescription(self, &value);
    else accessible->get_accName(self, &value);
    std::wstring text = value ? value : L"";
    SysFreeString(value);
    return text;
}

void check_capture_fields(Settings& settings, Preferences& prefs) {
    const auto window = settings.window();
    const auto field = [window](int id) { return GetDlgItem(window, id); };
    const auto check_number = [&](int edit, int decrease, int increase, int unit, const wchar_t* title, const wchar_t* hint) {
        check(control_caption(field(edit)) == title && control_caption(field(edit), CHILDID_SELF, true) == hint,
              "Expose a localized name and range or behavior for each edit");
        for (const auto button : {decrease, increase}) {
            const auto action = button == decrease ? prefs.label(L"，减少", L", decrease") : prefs.label(L"，增加", L", increase");
            check(control_caption(field(button)) == std::wstring(title) + action &&
                  control_caption(field(button), CHILDID_SELF, true) == hint &&
                  (GetWindowLongPtrW(field(button), GWL_STYLE) & WS_TABSTOP), "Name each action in the numeric stepper");
        }
        const auto minus = client_bounds(field(decrease), window);
        const auto value = client_bounds(field(edit), window);
        const auto suffix = client_bounds(field(unit), window);
        const auto plus = client_bounds(field(increase), window);
        check(minus.right == value.left && value.right <= suffix.left && suffix.right == plus.left &&
              minus.width() >= 27 && plus.width() >= 27 && minus.top == plus.top && minus.bottom == plus.bottom,
              "Keep a horizontal row with separate minus, input, unit and plus targets");
    };
    check_number(DelayId, DelayDecreaseId, DelayIncreaseId, DelayUnitId, prefs.label(L"延时截图倒计时", L"Capture delay"),
                 prefs.label(L"秒，1–60", L"sec, 1–60"));
    check_number(HistoryLimitId, HistoryDecreaseId, HistoryIncreaseId, HistoryUnitId, prefs.label(L"保留历史截图数量", L"Captures to keep"),
                 prefs.label(L"张，0 清空历史", L"shots, 0 clears history"));
    check_number(NotificationDurationId, NotificationDecreaseId, NotificationIncreaseId, NotificationUnitId,
                 prefs.label(L"通知停留时间", L"Notification duration"), prefs.label(L"秒，0 关闭", L"sec, 0 turns off"));
    const auto press = [&](int id, WPARAM key) {
        MSG msg{};
        msg.hwnd = field(id);
        msg.message = WM_KEYDOWN;
        msg.wParam = key;
        msg.lParam = 1;
        if (!settings.route(msg)) DispatchMessageW(&msg);
        SendMessageW(msg.hwnd, WM_KEYUP, key, 0xc0000001);
    };
    const auto typed = [&](int id, const wchar_t* value) {
        // A service desktop can make IsWindowVisible false for its entire
        // lifetime. Require both controls' own visibility and keep any live view.
        const auto edit = field(id);
        const auto visible = IsWindowVisible(window);
        SetFocus(edit);
        SetWindowTextW(edit, value);
        press(id, VK_RETURN);
        check(edit && GetFocus() == edit && field(id) == edit && (GetWindowLongPtrW(window, GWL_STYLE) & WS_VISIBLE) &&
              (GetWindowLongPtrW(edit, GWL_STYLE) & WS_VISIBLE) && visible_in_form(window, edit) &&
              (!visible || IsWindowVisible(window)), "Confirm a capture value without leaving its edit");
    };
    typed(DelayId, L"17");
    Preferences saved;
    saved.load();
    check(prefs.delay_seconds == 17 && saved.delay_seconds == 17, "Enter must persist the delay before a capture shortcut");
    press(DelayId, VK_UP);
    check(prefs.delay_seconds == 18, "Increment the delay one second at a time");
    press(DelayId, VK_DOWN);
    check(prefs.delay_seconds == 17, "Decrement the delay one second at a time");
    SendMessageW(field(DelayDecreaseId), BM_CLICK, 0, 0);
    check(prefs.delay_seconds == 16, "Apply one click of the minus button");
    SetFocus(field(DelayIncreaseId));
    press(DelayIncreaseId, VK_RETURN);
    check(prefs.delay_seconds == 17, "Reach the plus button from the keyboard and activate it once");
    typed(DelayId, L"99");
    press(DelayId, VK_UP);
    check(prefs.delay_seconds == 60, "Cap the countdown at sixty seconds");
    typed(DelayId, L"0");
    press(DelayId, VK_DOWN);
    typed(DelayId, L"");
    check(prefs.delay_seconds == 1 && GetWindowTextLengthW(field(DelayId)) == 1, "Restore the last valid number on empty input");

    const auto dpi = GetDpiForWindow(window);
    RECT frame{};
    GetWindowRect(window, &frame);
    SetWindowTextW(field(DelayId), L"31");
    SendMessageW(field(DelayId), EM_SETSEL, 0, 1);
    SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(144, 144), reinterpret_cast<LPARAM>(&frame));
    SetWindowPos(window, nullptr, 0, 0, 750, 620, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE);
    const auto delay = field(DelayId);
    check(GetFocus() == delay && prefs.delay_seconds == 1 && SendMessageW(delay, EM_GETSEL, 0, 0) == MAKELONG(0, 1),
          "Keep the uncommitted delay selection across a DPI change");
    const auto units = L"1–60";
    const auto label = FindWindowExW(window, nullptr, WC_STATICW, units);
    check(label != nullptr, "Show the allowed duration beside the delay input");
    const auto dc = GetDC(label);
    check(dc != nullptr, "Measure the countdown units");
    const auto old = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(label, WM_GETFONT, 0, 0)));
    SIZE extent{};
    const auto measured = GetTextExtentPoint32W(dc, units, static_cast<int>(std::wcslen(units)), &extent);
    if (old) SelectObject(dc, old);
    ReleaseDC(label, dc);
    check(measured && client_bounds(label, window).width() >= extent.cx &&
          intersect(client_bounds(delay, window), client_bounds(label, window)).empty(), "Keep the complete countdown range legible");
    SetFocus(field(Tabs));
    saved.load();
    check(saved.delay_seconds == 31, "Commit the restored delay when moving focus");
    SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&frame));

    typed(HistoryLimitId, L"17");
    press(HistoryLimitId, VK_UP);
    check(prefs.capture_history_limit == 22, "Keep history increments at five");
    typed(NotificationDurationId, L"4.5");
    press(NotificationDurationId, VK_UP);
    check(prefs.notification_tenths == 50, "Keep half-second notification increments below five seconds");
    press(NotificationDurationId, VK_UP);
    check(prefs.notification_tenths == 60, "Keep whole-second notification increments from five seconds");

    typed(WatermarkId, L"test-mark");
    saved.load();
    check(prefs.watermark == L"test-mark" && saved.watermark == prefs.watermark,
          "Enter must persist the watermark before the next capture");
    typed(WatermarkId, L"");
    saved.load();
    check(prefs.watermark == L"WSnip" && saved.watermark == prefs.watermark && GetWindowTextLengthW(field(WatermarkId)) == 5,
          "Show and save the default watermark when the input is empty");
}

void check_recording_choices(Settings& settings, Preferences& prefs) {
    const auto window = settings.window();
    const auto field = [window](int id) { return GetDlgItem(window, id); };
    const auto set = [&](int id, int choice) {
        const auto control = field(id);
        check(control && (GetWindowLongPtrW(control, GWL_STYLE) & WS_TABSTOP) &&
              SendMessageW(control, CB_GETCOUNT, 0, 0) == 3 && !control_caption(control).empty(),
              "Expose three named recording presets to the keyboard");
        check(SendMessageW(control, CB_SETCURSEL, choice, 0) == choice, "Select a recording preset");
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(id, CBN_SELCHANGE), reinterpret_cast<LPARAM>(control));
    };
    const auto original_format = prefs.recording_format;
    for (int i = 0; i < 3; ++i) {
        set(GifRecordingPresetId, i);
        set(Mp4QualityId, (i + 1) % 3);
        set(Mp4RateId, (i + 2) % 3);
        Preferences saved;
        saved.load();
        const RecordingDefaults expected{static_cast<GifRecordingPreset>(i), static_cast<RecordingQuality>((i + 1) % 3),
                                         static_cast<RecordingFrameRate>((i + 2) % 3)};
        check(prefs.recording_defaults == expected && saved.recording_defaults == expected &&
              prefs.recording_format == original_format, "Save GIF, MP4 quality and rate independently of the panel format");
    }
    check(settings.open(1) && settings.open(0), "Reopen recording defaults");
    check(SendMessageW(field(GifRecordingPresetId), CB_GETCURSEL, 0, 0) == 2 &&
          SendMessageW(field(Mp4QualityId), CB_GETCURSEL, 0, 0) == 0 &&
          SendMessageW(field(Mp4RateId), CB_GETCURSEL, 0, 0) == 1, "Restore all three recording settings after tab changes");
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
    check(rect(expanded) == intersect(rect(expanded), work) && has_page_scrollbar(window),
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
    const auto capture = GetDlgItem(window, CaptureToolId);
    check(capture && (GetWindowLongPtrW(capture, GWL_STYLE) & WS_TABSTOP) &&
          SendMessageW(capture, CB_GETCOUNT, 0, 0) == static_cast<LRESULT>(std::size(capture_tool_choices)) &&
          SendMessageW(capture, CB_GETCURSEL, 0, 0) == 0, "Provide a keyboard accessible, initially disabled capture tool choice");
    const auto original = prefs.annotations;
    for (int index = static_cast<int>(std::size(capture_tool_choices)) - 1; index >= 0; --index) {
        check(SendMessageW(capture, CB_SETCURSEL, index, 0) == index, "Choose a capture tool");
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(CaptureToolId, CBN_SELCHANGE), reinterpret_cast<LPARAM>(capture));
        Preferences saved;
        saved.load();
        check(prefs.capture_tool_id == capture_tool_choices[index].id && saved.capture_tool_id == prefs.capture_tool_id &&
              saved.annotations == original, "Persist each capture tool without changing annotation history");
    }
    for (int page = 0; page < 4; ++page) {
        check(settings.open(page), "Select a native settings page");
        const auto tabs = GetDlgItem(window, Tabs);
        check(TabCtrl_GetItemCount(tabs) == 4 && TabCtrl_GetCurSel(tabs) == page, "Retain the four native tabs");
        check_selected_icon(window, tabs, page, dpi, prefs);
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
    const auto key = GetDlgItem(window, TranslationKey);
    wchar_t cue[128]{};
    check(Edit_GetCueBannerText(key, cue, static_cast<int>(std::size(cue))) && cue[0],
          "Explain what an empty credential field does");
    RECT edit_area{};
    SendMessageW(key, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&edit_area));
    const auto key_dc = GetDC(key);
    const auto saved = SelectObject(key_dc, reinterpret_cast<HFONT>(SendMessageW(key, WM_GETFONT, 0, 0)));
    SIZE hint{};
    const auto measured = GetTextExtentPoint32W(key_dc, cue, static_cast<int>(std::wcslen(cue)), &hint);
    SelectObject(key_dc, saved);
    ReleaseDC(key, key_dc);
    check(measured && hint.cx <= edit_area.right - edit_area.left, "Keep the complete credential hint visible");
    check(GetDlgItem(window, MoveTranslationServiceUp) != nullptr && GetDlgItem(window, MoveTranslationServiceDown) != nullptr,
          "Expose service reorder buttons on the Models and services page");
    check_service_protocols(window);
    check_service_templates(window, prefs);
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
    check_recording_choices(settings, prefs);
    check_capture_fields(settings, prefs);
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
    struct Close { HWND host; ~Close() { DestroyWindow(host); } } cleanup{host};
    TipsCheck tips;
    check(SetWindowSubclass(host, TipsCheck::callback, 1, reinterpret_cast<DWORD_PTR>(&tips)) &&
          PostMessageW(host, TipsCheck::inspect, 0, 0), "Prepare the Quick Tips dialog check");
    show_quick_tips(nullptr, prefs);
    RemoveWindowSubclass(host, TipsCheck::callback, 1);
    check(tips.found && tips.responsive, "Quick Tips resizes its confirmation button for each DPI");
    check(tips.compact && tips.scrollable, "All tips remain reachable with the keyboard on short displays");
    check(tips.readable, "Expose drawn tips to the focused control's accessible description");
    Settings settings(host, prefs, registered, [&](Preferences next) {
        if (prefs.hotkeys != next.hotkeys) registered.fill(true);
        prefs.hotkeys = next.hotkeys;
        prefs.canvas_keys = next.canvas_keys;
        return PreferenceChange{ApplyPreferences::Saved};
    }, [] {});
    check(!settings_window_pinned() && settings.open(0), "Open an unpinned settings window");
    const auto window = settings.window();
    ShowWindow(window, SW_MAXIMIZE);
    check(IsZoomed(window), "Maximize the settings window");
    check(settings.open(1) && IsZoomed(window) && settings.open(0) && IsZoomed(window),
          "Opening a different settings page must preserve maximization");
    ShowWindow(window, SW_MINIMIZE);
    check(IsIconic(window) && settings.open(0) && !IsIconic(window) && IsZoomed(window),
          "Reopen minimized settings at the last maximized size");
    ShowWindow(window, SW_RESTORE);
    check(!IsZoomed(window), "Restore the original settings window bounds");
    // Keep the small-display fixture in physical pixels. Windows clamps
    // it to the current minimum track size at higher system scales.
    const auto original_dpi = static_cast<int>(GetDpiForWindow(window));
    for (const int dpi : {144, 192, original_dpi}) {
        RECT frame{};
        GetWindowRect(window, &frame);
        SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&frame));
        check_compact_form(settings, dpi, chinese);
        shrink_and_scroll(settings);
        shrink_and_scroll(settings, dpi);
        GetWindowRect(window, &frame);
        SetWindowPos(window, nullptr, 0, 0, 560, 340, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER);
        for (bool update : {true, false}) {
            settings.set_available_update(update ? L"v9.8.7" : L"");
            std::vector<Rect> used;
            for (int id : {UpdateSettings, Tabs, HeaderThemeId, HeaderProjectId, HeaderPinId,
                           HeaderMinimizeId, HeaderMaximizeId, CloseId}) {
                const auto control = GetDlgItem(window, id);
                const auto bounds = client_bounds(control, window);
                check(visible_in_form(window, control) && !bounds.empty(), "Fit each header action on the narrow display");
                for (const auto& prior : used) check(intersect(bounds, prior).empty(), "Separate narrow header actions");
                used.push_back(bounds);
            }
        }
        SetWindowPos(window, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
                     SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER);
    }
    for (const auto style : {SurfaceStyle::Glass, SurfaceStyle::Frosted, SurfaceStyle::Classic}) {
        prefs.surface_style = style;
        for (const auto appearance : {Appearance::Dark, Appearance::Light}) {
            prefs.appearance = appearance;
            SendMessageW(window, WM_THEMECHANGED, 0, 0);
            check_card_background(window, prefs);
        }
    }
    const auto button = [&](int id) { return GetDlgItem(window, id); };
    const auto click = [&](int id) { SendMessageW(button(id), BM_CLICK, 0, 0); };
    const auto caption = [&](int id, LONG child = CHILDID_SELF, bool description = false) {
        return control_caption(button(id), child, description);
    };
    for (auto dpi : {96, 144, 120, 192, 96}) {
        const auto u = [dpi](int n) { return MulDiv(n, dpi, 96); };
        RECT frame{};
        GetWindowRect(window, &frame);
        SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&frame));
        for (const int width : {780, 680, 620, 540, 500, 780}) {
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
                const auto minimize = client_bounds(button(HeaderMinimizeId), window);
                const auto maximize = client_bounds(button(HeaderMaximizeId), window);
                const auto close = client_bounds(button(CloseId), window);
                const bool stacked = nav.top >= brand.bottom;
                check((stacked ? (brand.right <= theme.left && nav.top >= theme.bottom && nav.top >= close.bottom) :
                                  (brand.right <= nav.left && nav.right <= theme.left)) && theme.right <= project.left &&
                      project.right <= pin.left && pin.right <= minimize.left && minimize.right <= maximize.left &&
                      maximize.right <= close.left && close.right <= u(std::max(width, 780)), "Separate all header controls");
                RECT client{};
                GetClientRect(window, &client);
                // Windows can cap even a programmatic resize to the work area of a small test display.
                if (client.right >= u(470)) {
                    check(close.right <= client.right && nav.right <= client.right, "Fit actions above the compact page");
                } else if (close.right > client.right) {
                    SetFocus(button(CloseId));
                    check(visible_in_form(window, button(CloseId)), "Reveal the close button below the minimum width");
                    SetFocus(button(UpdateSettings));
                    check(visible_in_form(window, button(UpdateSettings)) && GetScrollPos(window, SB_HORZ) == 0,
                          "Return to the version action on an extremely small display");
                }
                check(nav.height() == u(34) &&
                      (std::abs(nav.left + nav.right - client.right) <= 1 ||
                       std::min(nav.left - brand.right, theme.left - nav.right) <= u(10)),
                      "Center the native hit strip until it reaches the brand or the window actions");
                for (int id : {UpdateSettings, Tabs, HeaderThemeId, HeaderProjectId, HeaderPinId, HeaderMinimizeId, HeaderMaximizeId, CloseId}) {
                    const auto control = button(id);
                    const auto style = GetWindowLongPtrW(control, GWL_STYLE);
                    const auto box = client_bounds(control, window);
                    const int center = !stacked ? u(50) : id == Tabs ? 2 * u(37) + u(34) : u(36);
                    check((style & WS_TABSTOP) && (style & WS_VISIBLE) && std::abs(box.top + box.bottom - center) <= 1,
                          "Keep keyboard entry points centered on each header row");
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
    const auto ruler = button(CanvasShortcutFirst + static_cast<int>(CanvasAction::Caliper));
    check(caption(CaliperShortcutLabel).find(L"Shift+Z") != std::wstring::npos, "Name the default alignment key");
    SendMessageW(ruler, WM_KEYDOWN, 'K', 1);
    check(caption(CaliperShortcutLabel).find(L"Shift+K") != std::wstring::npos, "Remapping the caliper updates its guide hint");
    SendMessageW(ruler, WM_KEYDOWN, VK_BACK, 1);
    check(caption(CaliperShortcutLabel).find(L"Shift+Z") != std::wstring::npos, "Reset both inspection shortcuts together");
    check(settings.open(2) && !caption(OcrCloudNotice).empty(), "Keep the cloud upload notice accessible");
    const auto shown = [](HWND control) { return (GetWindowLongPtrW(control, GWL_STYLE) & WS_VISIBLE) != 0; };
    const auto toggle = button(SelectionBubbleId), help = button(SelectionHelpId), ocr = button(OcrPresentationId);
    const auto span = [&] { return client_bounds(ocr, window).top - client_bounds(toggle, window).top; };
    const int collapsed = span();
    check(toggle && help && ocr && !prefs.selection_bubble && !shown(help) && !shown(button(SelectionCompactId)) &&
          !shown(button(SelectionSearchId)) && !shown(button(CustomizeSelectionActionsId)),
          "Collapse the inactive selection options and help");
    SetFocus(toggle);
    click(SelectionBubbleId);
    check(prefs.selection_bubble && shown(help) && shown(button(SelectionSearchId)) &&
          GetFocus() == toggle && button(OcrPresentationId) == ocr && span() > collapsed &&
          caption(SelectionHelpId).find(prefs.label(L"增强划词", L"Enhanced Selection")) != std::wstring::npos,
          "Expand the selection options without replacing the focused controls");
    const int expanded = span();
    const auto actions = prefs.selection_actions;
    const auto summary = button(SelectionActionsSummaryId);
    check(summary && shown(summary) &&
          caption(SelectionActionsSummaryId) == prefs.label(L"翻译 · 搜索 等 5 项", L"Translate · Search +3") &&
          caption(CustomizeSelectionActionsId, CHILDID_SELF, true) == caption(SelectionActionsSummaryId),
          "Preview primary actions and expose the summary on the keyboard-accessible button");
    prefs.selection_actions = {SelectionActionKind::Pin, SelectionActionKind::Copy, SelectionActionKind::Search};
    settings.refresh_selection_bubble();
    check(span() == expanded && button(SelectionActionsSummaryId) == summary &&
          caption(SelectionActionsSummaryId) == prefs.label(L"贴图 · 复制 · 搜索", L"Pin · Copy · Search"),
          "Reflect the new order even if the number of visible rows is unchanged");
    prefs.selection_actions = {SelectionActionKind::Translate};
    settings.refresh_selection_bubble();
    check(span() < expanded && span() > collapsed && !shown(button(SelectionSearchId)) &&
          caption(SelectionActionsSummaryId) == prefs.label(L"翻译", L"Translate") &&
          shown(button(CustomizeSelectionActionsId)), "Hide the engine when Search is not an action");
    prefs.selection_actions = actions;
    settings.refresh_selection_bubble();
    check(span() == expanded && shown(button(SelectionSearchId)), "Restore Search without layout drift");
    // The DPI checks position the form off screen. Return it to the work
    // area before testing the owned popup's screen coordinates.
    RECT work{};
    check(SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0) &&
          SetWindowPos(window, nullptr, work.left, work.top, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER),
          "Position the help fixture on the test display");
    SetFocus(help);
    const auto tip = [&] {
        for (auto popup = GetWindow(window, GW_HWNDFIRST); popup; popup = GetWindow(popup, GW_HWNDNEXT)) {
            if (GetWindow(popup, GW_OWNER) != window || !shown(popup)) continue;
            wchar_t type[80]{};
            GetClassNameW(popup, type, static_cast<int>(std::size(type)));
            if (!std::wcscmp(type, L"WSnip.SelectionHelp")) return popup;
        }
        return HWND{};
    };
    SendMessageW(help, WM_MOUSEHOVER, 0, 0);
    check(tip() && GetFocus() == help, "Hover explains how to get the selection bar");
    SendMessageW(help, WM_MOUSELEAVE, 0, 0);
    check(!tip(), "Dismiss hover guidance on leave");
    click(SelectionHelpId);
    SendMessageW(help, WM_MOUSELEAVE, 0, 0);
    check(tip() && GetFocus() == help && IsWindowEnabled(window), "Clicked guidance stays visible and non-modal");
    const auto guidance = client_bounds(tip(), window);
    const auto anchor = client_bounds(help, window);
    const auto row = client_bounds(toggle, window);
    check(guidance.left >= anchor.right && guidance.right <= row.right - 38 &&
          guidance.top <= anchor.top && guidance.bottom >= anchor.bottom,
          "Keep selection guidance between the help button and the switch, clear of the section header");
    click(SelectionHelpId);
    check(!tip(), "The second click dismisses the guidance");
    MSG enter{};
    enter.hwnd = help;
    enter.message = WM_KEYDOWN;
    enter.wParam = VK_RETURN;
    auto escape = enter;
    escape.wParam = VK_ESCAPE;
    check(settings.route(enter) && tip() && settings.route(escape) && !tip() && shown(window) &&
          GetFocus() == help, "Escape closes only the help, keeping keyboard focus");
    click(SelectionHelpId);
    SendMessageW(window, WM_VSCROLL, SB_LINEDOWN, 0);
    check(!tip(), "Do not leave the help floating when scrolling");
    click(SelectionHelpId);
    prefs.selection_bubble = false;
    settings.refresh_selection_bubble();
    check(!tip() && !shown(help) && !shown(summary) && span() == collapsed && GetFocus() == toggle,
          "An external change collapses the section and returns focus to the switch");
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
