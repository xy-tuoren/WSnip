#include "win/settings.hpp"
#include "win/filename_settings.hpp"
#include "win/messages.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>

namespace wsnip::win {
namespace {
constexpr auto settings_class = L"WSnip.Settings";
constexpr int width = 746;
constexpr int height = 507;
constexpr auto use_dark_caption = 20u;
enum ControlId {
    Tabs = 90, AppearanceId, LanguageId, SnapId, HintsId, LaunchId, DelayId, FormatId, FolderId, BrowseId, OpenFolderId, WatermarkId,
    ResetId, CloseId, RecordingCursorId, OcrPresentationId, OcrLanguageId, TranslationEnabled, TranslationEndpoint,
    TranslationModel, TranslationKey, SaveTranslation, ClearTranslationKey, TranslationStatus, FullscreenActionId,
    FilenameTemplateId, SaveAt100PercentId, QuickPreviewId, ClipboardPathsId, TranslationProtocolId, ShortcutFirst = 140,
};
constexpr std::array tabs_zh{L"通用", L"快捷键", L"识字与翻译", L"模型与服务"};
constexpr std::array tabs_en{L"General", L"Shortcuts", L"OCR & translation", L"Models & services"};
constexpr std::array shortcut_zh{L"区域截图", L"桌面贴图", L"截取当前显示器", L"延时截图", L"重截上次选区", L"显示 / 隐藏贴图", L"区域录屏", L"顶部暂存架", L"划词与文本翻译"};
constexpr std::array shortcut_en{L"Region capture", L"Pin to desktop", L"Capture current display", L"Delayed capture", L"Repeat last region", L"Show / hide pins", L"Region recording", L"Capture shelf", L"Text translation"};
static_assert(shortcut_en.size() == default_hotkeys.size() && shortcut_zh.size() == default_hotkeys.size());

TranslationProtocol chosen_protocol(HWND settings) {
    const auto index = SendDlgItemMessageW(settings, TranslationProtocolId, CB_GETCURSEL, 0, 0);
    return index >= 0 && index < static_cast<LPARAM>(TranslationProtocol::Count)
        ? static_cast<TranslationProtocol>(index) : TranslationProtocol::ChatCompletions;
}

void set_endpoint_hint(HWND settings, TranslationProtocol protocol) {
    constexpr std::array hints{L"https://…/v1/chat/completions", L"https://…/v1/responses", L"https://…/v1/messages"};
    static_assert(hints.size() == static_cast<size_t>(TranslationProtocol::Count));
    SendDlgItemMessageW(settings, TranslationEndpoint, EM_SETCUEBANNER, FALSE,
                        reinterpret_cast<LPARAM>(hints[static_cast<size_t>(protocol)]));
}

void clear_key_edit(HWND settings) {
    SetDlgItemTextW(settings, TranslationKey, L"");
    SendDlgItemMessageW(settings, TranslationKey, EM_EMPTYUNDOBUFFER, 0, 0);
}

UINT hotkey_flags(UINT native) {
    UINT result = 0;
    if (native & MOD_CONTROL) result |= HOTKEYF_CONTROL;
    if (native & MOD_ALT) result |= HOTKEYF_ALT;
    if (native & MOD_SHIFT) result |= HOTKEYF_SHIFT;
    return result;
}

Hotkey hotkey_from_native(WORD value) {
    const auto flags = HIBYTE(value);
    UINT mods = 0;
    if (flags & HOTKEYF_CONTROL) mods |= MOD_CONTROL;
    if (flags & HOTKEYF_ALT) mods |= MOD_ALT;
    if (flags & HOTKEYF_SHIFT) mods |= MOD_SHIFT;
    return {mods, LOBYTE(value)};
}
} // namespace

Settings::Settings(HWND host, Preferences& preferences, RegisterShortcut register_shortcut)
    : host_(host), prefs_(preferences), register_shortcut_(std::move(register_shortcut)) {}

Settings::~Settings() {
    if (hwnd_) DestroyWindow(hwnd_);
    if (font_) DeleteObject(font_);
}

int Settings::units(int value) const { return dip(value, dpi_); }

bool Settings::open(int tab) {
    const bool change_tab = tab >= 0 && tab != selected_tab_;
    if (change_tab) selected_tab_ = tab;
    if (hwnd_) {
        if (change_tab) build();
        ShowWindow(hwnd_, SW_RESTORE);
        SetForegroundWindow(hwnd_);
        return true;
    }
    if (!graphics_.open()) return false;
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hIcon = LoadIconW(cls.hInstance, MAKEINTRESOURCEW(101));
    cls.lpszClassName = settings_class;
    cls.lpfnWndProc = dispatch;
    RegisterClassExW(&cls);
    const auto mouse = screen_cursor();
    dpi_ = monitor_dpi(mouse);
    const auto area = work_area(mouse);
    constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    RECT frame{0, 0, units(width), units(height)};
    AdjustWindowRectExForDpi(&frame, style, FALSE, 0, static_cast<UINT>(dpi_));
    const auto w = frame.right - frame.left, h = frame.bottom - frame.top;
    hwnd_ = CreateWindowExW(0, settings_class, prefs_.label(L"WSnip 设置", L"WSnip settings"), style,
                            area.left + std::max(0, (area.width() - static_cast<int>(w)) / 2),
                            area.top + std::max(0, (area.height() - static_cast<int>(h)) / 2),
                            w, h, nullptr, nullptr, cls.hInstance, this);
    if (!hwnd_) return false;
    build();
    ShowWindow(hwnd_, SW_SHOWNORMAL);
    SetForegroundWindow(hwnd_);
    SetFocus(tab_);
    return true;
}

LRESULT CALLBACK Settings::dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* settings = static_cast<Settings*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        settings->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(settings));
    }
    auto* settings = reinterpret_cast<Settings*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!settings) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == WM_NCDESTROY) {
        settings->hwnd_ = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    try {
        return settings->message(msg, wp, lp);
    } catch (...) {
        settings->close();
        return msg == WM_NCCREATE ? FALSE : 0;
    }
}

LRESULT Settings::message(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint(); return 0;
    case WM_CLOSE: close(); return 0;
    case WM_COMMAND:
        if (!building_) command(LOWORD(wp), HIWORD(wp), reinterpret_cast<HWND>(lp));
        return 0;
    case WM_NOTIFY:
        if (reinterpret_cast<NMHDR*>(lp)->hwndFrom == tab_ && reinterpret_cast<NMHDR*>(lp)->code == TCN_SELCHANGE) {
            selected_tab_ = std::max(0, TabCtrl_GetCurSel(tab_));
            PostMessageW(hwnd_, WM_APP + 41, 0, 0);
        }
        break;
    case WM_APP + 41: build(); SetFocus(tab_); return 0;
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED:
        InvalidateRect(hwnd_, nullptr, FALSE);
        break;
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wp);
        const auto placement = reinterpret_cast<const RECT*>(lp);
        SetWindowPos(hwnd_, nullptr, placement->left, placement->top, placement->right - placement->left,
                     placement->bottom - placement->top, SWP_NOACTIVATE | SWP_NOZORDER);
        surface_.reset();
        build();
        return 0;
    }
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

HWND Settings::child(const wchar_t* type, const wchar_t* text, Rect area, DWORD style, int id, DWORD extended) {
    const auto control = CreateWindowExW(extended, type, text, WS_CHILD | WS_VISIBLE | style,
                                          units(area.left), units(area.top), units(area.width()), units(area.height()),
                                          hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                          GetModuleHandleW(nullptr), nullptr);
    if (!control) return nullptr;
    SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
    children_.push_back({control});
    return control;
}

void Settings::label(const wchar_t* zh, const wchar_t* en, Rect area) {
    child(L"STATIC", prefs_.label(zh, en), area, SS_CENTERIMAGE);
}

void Settings::choice(int id, Rect area, std::initializer_list<const wchar_t*> names, int selected) {
    const auto control = child(WC_COMBOBOXW, L"", area, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, id);
    for (const auto name : names) SendMessageW(control, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name));
    SendMessageW(control, CB_SETCURSEL, static_cast<WPARAM>(selected), 0);
}

void Settings::check(int id, const wchar_t* zh, const wchar_t* en, Rect area, bool selected) {
    const auto control = child(L"BUTTON", prefs_.label(zh, en), area, BS_AUTOCHECKBOX | WS_TABSTOP, id);
    SendMessageW(control, BM_SETCHECK, selected ? BST_CHECKED : BST_UNCHECKED, 0);
}

void Settings::button(int id, const wchar_t* zh, const wchar_t* en, Rect area) {
    child(L"BUTTON", prefs_.label(zh, en), area, BS_PUSHBUTTON | WS_TABSTOP, id);
}

void Settings::build() {
    building_ = true;
    const bool keep_translation_draft = selected_tab_ == 3 && GetDlgItem(hwnd_, TranslationEndpoint);
    auto profile = prefs_.translation;
    wchar_t endpoint[translation_endpoint_limit + 1]{}, model[translation_model_limit + 1]{}, key[translation_key_limit + 1]{};
    if (keep_translation_draft) {
        GetDlgItemTextW(hwnd_, TranslationEndpoint, endpoint, static_cast<int>(std::size(endpoint)));
        GetDlgItemTextW(hwnd_, TranslationModel, model, static_cast<int>(std::size(model)));
        GetDlgItemTextW(hwnd_, TranslationKey, key, static_cast<int>(std::size(key)));
        profile.endpoint = endpoint;
        profile.model = model;
        profile.enabled = IsDlgButtonChecked(hwnd_, TranslationEnabled) == BST_CHECKED;
        profile.protocol = chosen_protocol(hwnd_);
    }
    for (auto it = children_.rbegin(); it != children_.rend(); ++it) DestroyWindow(it->window);
    children_.clear();
    tab_ = folder_ = watermark_ = nullptr;
    if (font_) DeleteObject(font_);
    font_ = CreateFontW(-units(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    SetWindowTextW(hwnd_, prefs_.label(L"WSnip 设置", L"WSnip settings"));
    const BOOL dark = prefs_.appearance == Appearance::Dark || (prefs_.appearance == Appearance::System && system_dark());
    DwmSetWindowAttribute(hwnd_, use_dark_caption, &dark, sizeof(dark));
    tab_ = child(WC_TABCONTROLW, L"", {18, 62, 728, 455}, TCS_FIXEDWIDTH | WS_TABSTOP, Tabs);
    TabCtrl_SetItemSize(tab_, units(173), units(29));
    SetWindowPos(tab_, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    const auto& names = prefs_.chinese() ? tabs_zh : tabs_en;
    for (int i = 0; i < static_cast<int>(names.size()); ++i) {
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = const_cast<wchar_t*>(names[static_cast<size_t>(i)]);
        TabCtrl_InsertItem(tab_, i, &item);
    }
    TabCtrl_SetCurSel(tab_, selected_tab_);
    // Controls are siblings of the tab, ordered after it for dialog navigation.
    if (selected_tab_ == 0) {
        label(L"外观模式", L"Appearance", {38, 109, 260, 137});
        choice(AppearanceId, {287, 110, 535, 245}, {prefs_.label(L"跟随系统", L"System"), prefs_.label(L"明亮", L"Light"),
               prefs_.label(L"暗黑", L"Dark")}, static_cast<int>(prefs_.appearance));
        label(L"界面语言", L"Language", {38, 146, 260, 174});
        choice(LanguageId, {287, 147, 535, 279}, {prefs_.label(L"跟随系统", L"System"), L"简体中文", L"English"}, static_cast<int>(prefs_.language));
        check(SnapId, L"自动识别窗口", L"Snap to windows", {38, 189, 262, 217}, prefs_.auto_snap);
        check(HintsId, L"显示快捷键提示", L"Show shortcut hints", {287, 189, 515, 217}, prefs_.hints);
        check(LaunchId, L"登录时启动", L"Start at sign-in", {539, 189, 702, 217}, launches_at_sign_in());
        label(L"截图保存位置", L"Screenshot folder", {38, 223, 187, 251});
        folder_ = child(L"EDIT", prefs_.folder.c_str(), {190, 224, 554, 250}, ES_READONLY | ES_AUTOHSCROLL | WS_TABSTOP, FolderId, WS_EX_CLIENTEDGE);
        button(BrowseId, L"更改…", L"Change…", {562, 224, 639, 250});
        button(OpenFolderId, L"打开", L"Open", {644, 224, 708, 250});
        label(L"截图保存格式", L"Image format", {38, 256, 260, 284});
        const auto format = child(WC_COMBOBOXW, L"", {287, 258, 535, 421}, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, FormatId);
        const auto selected = effective_image_format(prefs_.format);
        for (const auto& item : image_export_formats()) {
            const auto index = SendMessageW(format, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item.name));
            if (index < 0) continue;
            SendMessageW(format, CB_SETITEMDATA, index, static_cast<LPARAM>(item.format));
            if (item.format == selected) SendMessageW(format, CB_SETCURSEL, index, 0);
        }
        button(FilenameTemplateId, L"文件名模板…", L"Filename template…", {550, 257, 708, 283});
        label(L"截取当前显示器后", L"After capturing the display", {38, 290, 260, 318});
        choice(FullscreenActionId, {287, 292, 535, 429}, {prefs_.label(L"仅复制", L"Copy only"), prefs_.label(L"仅保存", L"Save only"),
            prefs_.label(L"复制并保存", L"Copy and save")}, static_cast<int>(prefs_.fullscreen_action));
        label(L"延时截图倒计时", L"Capture delay", {38, 324, 260, 352});
        const auto delay = child(L"EDIT", std::to_wstring(prefs_.delay_seconds).c_str(), {287, 325, 351, 351},
                                 ES_NUMBER | WS_TABSTOP, DelayId, WS_EX_CLIENTEDGE);
        SendMessageW(delay, EM_SETLIMITTEXT, 2, 0);
        label(L"秒（1–60）", L"seconds (1–60)", {363, 323, 523, 351});
        label(L"快捷水印", L"Watermark", {38, 357, 260, 385});
        watermark_ = child(L"EDIT", prefs_.watermark.c_str(), {287, 358, 535, 384}, ES_AUTOHSCROLL | WS_TABSTOP,
                           WatermarkId, WS_EX_CLIENTEDGE);
        SendMessageW(watermark_, EM_SETLIMITTEXT, 120, 0);
        check(SaveAt100PercentId, L"按 100% 缩放尺寸保存截图", L"Save at 100% display scale", {38, 389, 374, 417}, prefs_.save_at_100_percent);
        check(RecordingCursorId, L"录屏显示鼠标光标", L"Show cursor in recordings", {402, 389, 708, 417}, prefs_.recording_cursor);
        label(L"右下角速览卡", L"Quick preview", {38, 420, 260, 448});
        choice(QuickPreviewId, {287, 421, 535, 551}, {prefs_.label(L"关闭", L"Off"),
            prefs_.label(L"保存、整屏与录屏", L"Saves, full screen and recordings"),
            prefs_.label(L"全部截图", L"All captures")}, static_cast<int>(prefs_.quick_preview));
        check(ClipboardPathsId, L"终端粘贴路径", L"Terminal paste paths", {550, 420, 711, 448}, prefs_.adaptive_image_clipboard);
    } else if (selected_tab_ == 1) {
        const auto& labels = prefs_.chinese() ? shortcut_zh : shortcut_en;
        for (int i = 0; i < static_cast<int>(labels.size()); ++i) {
            const int top = 110 + i * 35;
            child(L"STATIC", labels[i], {38, top, 271, top + 26}, SS_CENTERIMAGE);
            const auto control = child(HOTKEY_CLASSW, L"", {287, top, 526, top + 26}, WS_TABSTOP,
                                       ShortcutFirst + i, WS_EX_CLIENTEDGE);
            SendMessageW(control, HKM_SETRULES, HKCOMB_NONE | HKCOMB_S | HKCOMB_C | HKCOMB_A, HOTKEYF_CONTROL | HOTKEYF_ALT);
            update_hotkey_display(static_cast<size_t>(i), control);
        }
        button(ResetId, L"恢复默认", L"Reset defaults", {559, 109, 704, 137});
    } else if (selected_tab_ == 2) {
        label(L"识字结果", L"OCR presentation", {38, 109, 260, 137});
        choice(OcrPresentationId, {287, 110, 535, 235}, {prefs_.label(L"自动", L"Automatic"),
            prefs_.label(L"静默直拷", L"Copy text directly"), prefs_.label(L"双栏对照", L"Side-by-side review")},
            static_cast<int>(prefs_.ocr_presentation));
        label(L"识字语言", L"OCR language", {38, 153, 260, 181});
        choice(OcrLanguageId, {287, 154, 535, 279}, {prefs_.label(L"跟随 Windows", L"Follow Windows"),
            prefs_.label(L"简体中文", L"Chinese (Simplified)"), L"English"}, static_cast<int>(prefs_.ocr_language));
        label(L"按住 Alt 可临时切换展示方式。识字使用已安装的 Windows 语言包。",
              L"Hold Alt to switch modes. OCR uses the installed Windows language packs.", {38, 204, 698, 236});
    } else {
        label(L"翻译协议", L"Translation protocol", {38, 102, 212, 130});
        choice(TranslationProtocolId, {215, 103, 703, 234},
               {L"OpenAI Chat Completions", L"OpenAI Responses", L"Anthropic Messages"}, static_cast<int>(profile.protocol));
        check(TranslationEnabled, L"启用联网翻译", L"Enable online translation", {38, 134, 420, 162}, profile.enabled);
        label(L"完整接口地址", L"Full endpoint URL", {38, 172, 212, 201});
        const auto url = child(L"EDIT", profile.endpoint.c_str(), {215, 173, 703, 199}, WS_TABSTOP | ES_AUTOHSCROLL,
            TranslationEndpoint, WS_EX_CLIENTEDGE);
        SendMessageW(url, EM_SETLIMITTEXT, translation_endpoint_limit, 0);
        set_endpoint_hint(hwnd_, profile.protocol);
        label(L"模型名称", L"Model", {38, 211, 212, 239});
        const auto model_edit = child(L"EDIT", profile.model.c_str(), {215, 212, 703, 238}, WS_TABSTOP | ES_AUTOHSCROLL,
            TranslationModel, WS_EX_CLIENTEDGE);
        SendMessageW(model_edit, EM_SETLIMITTEXT, translation_model_limit, 0);
        label(L"API Key（如需）", L"API key (if required)", {38, 251, 212, 279});
        const auto key_edit = child(L"EDIT", key, {215, 252, 534, 278}, WS_TABSTOP | ES_PASSWORD | ES_AUTOHSCROLL,
            TranslationKey, WS_EX_CLIENTEDGE);
        SendMessageW(key_edit, EM_SETLIMITTEXT, translation_key_limit, 0);
        SendMessageW(key_edit, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(prefs_.label(L"留空保留该接口的密钥", L"Leave blank to keep the saved key")));
        button(ClearTranslationKey, L"清除已存密钥", L"Clear saved key", {545, 251, 702, 279});
        label(L"点击翻译时，原文会发送到这里配置的服务。", L"Translate sends the source text to the service configured here.",
              {38, 294, 704, 322});
        child(L"STATIC", prefs_.label(L"应用更改后会保存配置。", L"Choose Save service to apply changes."),
              {38, 350, 540, 379}, SS_CENTERIMAGE | SS_ENDELLIPSIS, TranslationStatus);
        button(SaveTranslation, L"保存服务", L"Save service", {548, 350, 703, 379});
    }
    SecureZeroMemory(key, sizeof(key));
    button(CloseId, L"关闭", L"Close", {638, 465, 727, 494});
    building_ = false;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void Settings::paint() {
    PAINTSTRUCT state{};
    BeginPaint(hwnd_, &state);
    if (surface_.open(graphics_, hwnd_, {}, false)) {
        auto& target = *surface_.target.Get();
        const auto palette = Palette::load(prefs_.appearance);
        target.BeginDraw();
        target.Clear(palette.panel);
        Painter pen(target, graphics_);
        pen.text({units(22), units(19)}, L"WSnip", static_cast<float>(units(22)), palette.ink, true);
        const Rect version{units(94), units(21), units(150), units(44)};
        pen.round(version, static_cast<float>(units(6)), palette.hover);
        pen.centered(version, L"v0.1.0", static_cast<float>(units(11)), palette.muted, true);
        pen.line({units(18), units(426)}, {units(728), units(426)}, palette.edge);
        pen.text({units(22), units(442)}, prefs_.label(L"设置自动保存", L"Settings are saved automatically"),
                 static_cast<float>(units(12)), palette.muted);
        if (FAILED(target.EndDraw())) surface_.reset();
    }
    EndPaint(hwnd_, &state);
}

void Settings::update_hotkey_display(size_t index, HWND control) {
    const auto value = prefs_.hotkeys[index];
    SendMessageW(control, HKM_SETHOTKEY, MAKEWORD(value.key, hotkey_flags(value.modifiers)), 0);
}

void Settings::command(int id, int notice, HWND control) {
    if (id == IDCANCEL || (id == CloseId && notice == BN_CLICKED)) { close(); return; }
    if (id == TranslationEndpoint && notice == EN_CHANGE) {
        if (GetWindowTextLengthW(GetDlgItem(hwnd_, TranslationKey))) clear_key_edit(hwnd_);
        return;
    }
    if (id == TranslationProtocolId && notice == CBN_SELCHANGE) {
        clear_key_edit(hwnd_);
        set_endpoint_hint(hwnd_, chosen_protocol(hwnd_));
        return;
    }
    if (id >= ShortcutFirst && id < ShortcutFirst + static_cast<int>(prefs_.hotkeys.size()) && notice == EN_CHANGE) {
        const auto index = static_cast<size_t>(id - ShortcutFirst);
        const auto shortcut = hotkey_from_native(static_cast<WORD>(SendMessageW(control, HKM_GETHOTKEY, 0, 0)));
        if (shortcut != prefs_.hotkeys[index] && !register_shortcut_(index, shortcut)) {
            building_ = true;
            update_hotkey_display(index, control);
            building_ = false;
            MessageBoxW(hwnd_, prefs_.label(L"这个组合键已被占用。", L"This shortcut is already in use."), L"WSnip", MB_OK | MB_ICONINFORMATION);
        }
        return;
    }
    if (id == ResetId && notice == BN_CLICKED) {
        for (size_t i = 0; i < default_hotkeys.size(); ++i) register_shortcut_(i, {});
        bool success = true;
        for (size_t i = 0; i < default_hotkeys.size(); ++i) success = register_shortcut_(i, default_hotkeys[i]) && success;
        PostMessageW(hwnd_, WM_APP + 41, 0, 0);
        if (!success) MessageBoxW(hwnd_, prefs_.label(L"部分默认组合键已被占用。", L"Some default shortcuts are already in use."),
                                  L"WSnip", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (notice == BN_CLICKED && (id == SaveTranslation || id == ClearTranslationKey)) {
        wchar_t endpoint[translation_endpoint_limit + 1]{};
        GetDlgItemTextW(hwnd_, TranslationEndpoint, endpoint, static_cast<int>(std::size(endpoint)));
        const auto status = GetDlgItem(hwnd_, TranslationStatus);
        const auto message = [&](const wchar_t* zh, const wchar_t* en) { SetWindowTextW(status, prefs_.label(zh, en)); };
        const auto protocol = chosen_protocol(hwnd_);
        if (id == ClearTranslationKey) {
            if (clear_translation_key({false, endpoint, {}, protocol})) {
                clear_key_edit(hwnd_);
                message(L"已清除翻译密钥。", L"The saved translation key was cleared.");
            } else message(L"无法从凭据管理器清除密钥。", L"Couldn't clear the key from Credential Manager.");
            return;
        }
        wchar_t model[translation_model_limit + 1]{};
        GetDlgItemTextW(hwnd_, TranslationModel, model, static_cast<int>(std::size(model)));
        const bool enabled = IsDlgButtonChecked(hwnd_, TranslationEnabled) == BST_CHECKED;
        TranslationProfile updated{enabled, endpoint, model, protocol};
        if (updated.enabled && !valid_translation_profile(updated)) {
            message(L"请输入 HTTPS 接口地址与模型名称。", L"Enter an HTTPS endpoint URL and a model name.");
            return;
        }
        wchar_t key[translation_key_limit + 1]{};
        GetDlgItemTextW(hwnd_, TranslationKey, key, static_cast<int>(std::size(key)));
        const bool saved = !*key || save_translation_key(updated, key);
        SecureZeroMemory(key, sizeof(key));
        if (!saved) { message(L"无法保存密钥，请核对地址和密钥。", L"Couldn't save the key. Check the endpoint and API key."); return; }
        clear_key_edit(hwnd_);
        prefs_.translation = std::move(updated);
        prefs_.save();
        message(L"翻译服务已保存。", L"Translation service saved.");
        return;
    }
    if (notice == CBN_SELCHANGE) {
        const auto selection = static_cast<int>(SendMessageW(control, CB_GETCURSEL, 0, 0));
        if (selection < 0) return;
        if (id == AppearanceId) {
            prefs_.appearance = static_cast<Appearance>(selection);
            PostMessageW(hwnd_, WM_APP + 41, 0, 0);
        } else if (id == LanguageId) {
            prefs_.language = static_cast<Language>(selection);
            PostMessageW(hwnd_, WM_APP + 41, 0, 0);
        } else if (id == FormatId) {
            const auto format = SendMessageW(control, CB_GETITEMDATA, static_cast<WPARAM>(selection), 0);
            if (format < 0 || format > static_cast<LPARAM>(ImageFormat::AVIF)) return;
            prefs_.format = static_cast<ImageFormat>(format);
        }
        else if (id == FullscreenActionId) prefs_.fullscreen_action = static_cast<FullscreenAction>(selection);
        else if (id == QuickPreviewId) prefs_.quick_preview = static_cast<QuickPreviewMode>(selection);
        else if (id == OcrPresentationId) prefs_.ocr_presentation = static_cast<OcrPresentation>(selection);
        else if (id == OcrLanguageId) prefs_.ocr_language = static_cast<OcrLanguage>(selection);
        else return;
    } else if (notice == BN_CLICKED) {
        if (id == ClipboardPathsId) {
            prefs_.adaptive_image_clipboard = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
            PostMessageW(host_, clipboard_preference_changed, 0, 0);
        } else if (id == SnapId || id == HintsId || id == LaunchId || id == RecordingCursorId || id == SaveAt100PercentId) {
            const bool checked = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
            if (id == SnapId) prefs_.auto_snap = checked;
            if (id == HintsId) prefs_.hints = checked;
            if (id == RecordingCursorId) prefs_.recording_cursor = checked;
            if (id == SaveAt100PercentId) prefs_.save_at_100_percent = checked;
            if (id == LaunchId && !set_launch_at_sign_in(checked)) {
                SendMessageW(control, BM_SETCHECK, checked ? BST_UNCHECKED : BST_CHECKED, 0);
                MessageBoxW(hwnd_, prefs_.label(L"无法更改登录启动设置。", L"Couldn't change the sign-in setting."), L"WSnip", MB_OK | MB_ICONWARNING);
            }
        } else if (id == FilenameTemplateId) {
            if (!edit_filename_template(hwnd_, prefs_)) return;
        } else if (id == BrowseId) {
            auto path = choose_folder(hwnd_, prefs_.folder, prefs_.chinese());
            if (path.empty()) return;
            prefs_.folder = std::move(path);
            SetWindowTextW(folder_, prefs_.folder.c_str());
        } else if (id == OpenFolderId) {
            std::error_code error;
            std::filesystem::create_directories(prefs_.folder, error);
            if (!error) ShellExecuteW(hwnd_, L"open", prefs_.folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return;
        } else return;
    } else if (notice == EN_KILLFOCUS && id == DelayId) {
        wchar_t input[4]{};
        GetWindowTextW(control, input, static_cast<int>(std::size(input)));
        if (*input) prefs_.delay_seconds = std::clamp(_wtoi(input), 1, 60);
        SetWindowTextW(control, std::to_wstring(prefs_.delay_seconds).c_str());
    } else if (notice == EN_KILLFOCUS && id == WatermarkId) {
        wchar_t input[121]{};
        GetWindowTextW(control, input, static_cast<int>(std::size(input)));
        prefs_.watermark = *input ? input : L"WSnip";
        SetWindowTextW(control, prefs_.watermark.c_str());
    } else return;
    prefs_.save();
}

void Settings::close() {
    if (closing_) return;
    closing_ = true;
    if (hwnd_) {
        SetFocus(hwnd_);
        ShowWindow(hwnd_, SW_HIDE);
        PostMessageW(host_, settings_closed, 0, reinterpret_cast<LPARAM>(hwnd_));
    }
}

} // namespace wsnip::win
