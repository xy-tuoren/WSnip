#include "win/input_translation.hpp"

#include "win/screen.hpp"
#include "win/shelf_items.hpp"
#include "win/selection_view.hpp"
#include "win/translation_direction.hpp"
#include "win/translation_selection.hpp"
#include "win/ui_theme.hpp"

#include <commctrl.h>
#include <algorithm>

namespace wsnip::win {
namespace {
constexpr auto notice_class = L"WSnip.InputTranslation";
constexpr UINT_PTR dismiss_timer = 1;
constexpr int action_button = 1;

int language_for(std::wstring_view text, int target) {
    if (target > 0 && target <= static_cast<int>(std::size(translation_languages))) return target - 1;
    size_t han = 0, latin = 0;
    for (const auto unit : text) {
        if ((unit >= 0x3400 && unit <= 0x9fff) || (unit >= 0xf900 && unit <= 0xfaff)) ++han;
        else if ((unit >= L'a' && unit <= L'z') || (unit >= L'A' && unit <= L'Z')) ++latin;
        else if ((unit >= 0x3040 && unit <= 0x30ff) || (unit >= 0xac00 && unit <= 0xd7a3)) return 0;
    }
    return han && han * 2 >= latin ? 1 : 0;
}
} // namespace

InputTranslation::~InputTranslation() {
    worker_.request_stop();
    if (worker_.joinable()) worker_.join();
    dismiss();
}

void InputTranslation::invoke(HWND host, HWND foreground, Point anchor, const Preferences& prefs, ResolveReverse resolve_reverse) {
    if (worker_.joinable()) { cancel(); return; }
    host_ = host;
    anchor_ = anchor;
    chinese_ = prefs.chinese();
    appearance_ = prefs.appearance;
    surface_style_ = prefs.surface_style;
    reversed_target_ = -1;
    dismiss();
    const auto& profiles = prefs.translation_profiles;
    if (const auto reason = unready_default_service_reason(profiles, chinese_)) {
        notice(reason->c_str(), reason->c_str(), false);
        return;
    }
    const auto& service = profiles.default_service();
    GUITHREADINFO focus{};
    focus.cbSize = sizeof(focus);
    const auto thread = foreground ? GetWindowThreadProcessId(foreground, nullptr) : 0;
    if (!thread || !GetGUIThreadInfo(thread, &focus) || !focus.hwndFocus) {
        notice(L"请在支持的可编辑输入框内使用。", L"Use this shortcut in a supported editable field.", false);
        return;
    }
    notice(L"正在翻译并替换…", L"Translating and replacing…", true);
    std::optional<NamedTranslationProfile> backup;
    if (const auto* alternate = profiles.backup_for(service)) backup = *alternate;
    auto app_key = app_memory_key(foreground);
    worker_ = std::jthread([this, host, foreground, control = focus.hwndFocus, service, backup = std::move(backup),
                           target = prefs.input_translation_target, style = prefs.input_translation_style,
                           app_key = std::move(app_key), resolve_reverse = std::move(resolve_reverse)](std::stop_token stop) mutable {
        outcome_ = Outcome::Failed;
        reversed_target_ = -1;
        try { run(foreground, control, service, backup ? &*backup : nullptr, target, style, std::move(app_key), std::move(resolve_reverse), stop); } catch (...) {}
        PostMessageW(host, input_translation_done, 0, 0);
    });
}

void InputTranslation::cancel() {
    if (!worker_.request_stop()) return;
    if (caption_) SetWindowTextW(caption_, chinese_ ? L"正在取消…" : L"Canceling…");
    if (action_) EnableWindow(action_, FALSE);
}

void InputTranslation::run(HWND foreground, HWND focused_control, const NamedTranslationProfile& service,
                           const NamedTranslationProfile* backup, int target, std::wstring_view style,
                           std::string app_key, ResolveReverse resolve_reverse, std::stop_token stop) {
    if (stop.stop_requested()) { outcome_ = Outcome::Canceled; return; }
    bool privacy_blocked{};
    const auto selection = editable_input(foreground, focused_control, &privacy_blocked);
    if (!selection) { outcome_ = privacy_blocked ? Outcome::PrivateWindow : Outcome::Unavailable; return; }
    const auto original = selection->source();
    if (original.find_first_not_of(L" \t\r\n") == original.npos) { outcome_ = Outcome::Unavailable; return; }
    if (original.size() > translation_text_limit) { outcome_ = Outcome::TooLong; return; }
    int to = -1;
    if (target == reverse_last_translation_target) {
        if (resolve_reverse && !app_key.empty()) {
            const auto draft_code = detect_reliable_source_language(original);
            if (const auto resolved_code = resolve_reverse(app_key, draft_code)) {
                const int index = translation_language_index_for_code(*resolved_code);
                if (index >= 0) {
                    to = index;
                    reversed_target_ = index;
                }
            }
        }
        if (to < 0) to = language_for(original, 0);
    } else {
        to = language_for(original, target);
    }
    const auto effective_style = target == reverse_last_translation_target ? std::wstring_view{} : style;
    std::wstring translated;
    const auto [result, used_backup] = translate_with_backup(service, backup, stop, [&](const auto& profile) {
        return translate_text(profile, original, {}, translation_request_target(profile.protocol, translation_languages[to].en, effective_style), stop,
            [&](std::wstring_view piece) { translated.append(piece); });
    }, [&] { translated.clear(); });
    if (stop.stop_requested() || result.status == TranslateStatus::Canceled) { outcome_ = Outcome::Canceled; return; }
    if (result.status == TranslateStatus::OfflineUnavailable) { outcome_ = Outcome::OfflineUnavailable; return; }
    if (result.status == TranslateStatus::UnsupportedLanguage) { outcome_ = Outcome::UnsupportedLanguage; return; }
    if (result.status != TranslateStatus::Complete) { outcome_ = Outcome::Failed; return; }
    const auto& completed = used_backup ? *backup : service;
    if (GetForegroundWindow() != foreground) {
        outcome_ = Outcome::Changed;
        if (!translated.empty()) {
            copy_result_ = translated;
            record_ = TranslationHistoryEntry{std::wstring(original), TextTask::Translate, 0, to,
                                              {{completed.connection.credential_scope, completed.display_name(chinese_), std::move(translated)}}, std::wstring(effective_style)};
        }
        return;
    }
    const auto replaced = replace_selection(*selection, nullptr, translated, stop);
    switch (replaced) {
    case ReplaceSelectionStatus::Complete:
    case ReplaceSelectionStatus::PreserveUndo:
        outcome_ = replaced == ReplaceSelectionStatus::Complete ? Outcome::Complete : Outcome::PreserveUndo;
        record_ = TranslationHistoryEntry{std::wstring(original), TextTask::Translate, 0, to,
                                          {{completed.connection.credential_scope, completed.display_name(chinese_), std::move(translated)}}, std::wstring(effective_style)};
        break;
    case ReplaceSelectionStatus::Canceled: outcome_ = Outcome::Canceled; break;
    case ReplaceSelectionStatus::TargetChanged:
    case ReplaceSelectionStatus::InvalidText:
    case ReplaceSelectionStatus::Failed:
        outcome_ = replaced == ReplaceSelectionStatus::TargetChanged ? Outcome::Changed
                 : replaced == ReplaceSelectionStatus::InvalidText ? Outcome::InvalidText : Outcome::Failed;
        // Preserve the finished translation so the user can copy it with one click instead of losing it.
        if (!translated.empty()) {
            copy_result_ = translated;
            record_ = TranslationHistoryEntry{std::wstring(original), TextTask::Translate, 0, to,
                                              {{completed.connection.credential_scope, completed.display_name(chinese_), std::move(translated)}}, std::wstring(effective_style)};
        }
        break;
    }
}

void InputTranslation::finish(TranslationHistory& history) {
    if (!worker_.joinable()) return;
    worker_.join();
    if (record_) {
        if (outcome_ == Outcome::PreserveUndo) copy_result_ = record_->results.front().text;
        history.record(std::move(*record_));
        record_.reset();
    }
    switch (outcome_) {
    case Outcome::Complete:
        if (reversed_target_ >= 0 && reversed_target_ < automatic_translation_target) {
            const auto& lang = translation_languages[reversed_target_];
            const auto zh = std::wstring(L"已反译为") + lang.zh + L"。";
            const auto en = std::wstring(L"Translated to ") + lang.en + L".";
            notice(zh.c_str(), en.c_str(), false);
        } else {
            notice(L"已替换原文。", L"Text replaced.", false);
        }
        break;
    case Outcome::PreserveUndo:
        notice(L"已保留撤销记录。译文也在翻译历史中。",
               L"Undo history preserved. Translation saved in history.", false); break;
    case Outcome::Canceled: dismiss(); break;
    case Outcome::PrivateWindow: notice(L"隐私保护已跳过此窗口。", L"Text access skipped for privacy.", false); break;
    case Outcome::Unavailable: notice(L"请在支持的可编辑输入框内使用。", L"Use this shortcut in a supported editable field.", false); break;
    case Outcome::TooLong: notice(L"文字太长，请选中一段再试。", L"Select a shorter passage and try again.", false); break;
    case Outcome::Changed: notice(L"输入框或选区有变化。", L"The source field or selection changed.", false); break;
    case Outcome::InvalidText: notice(L"译文不符合原输入框的限制。", L"The translation exceeds the field's limits.", false); break;
    case Outcome::OfflineUnavailable:
        notice(L"请检查离线译包与语言模型。", L"Check the offline component and models.", false); break;
    case Outcome::UnsupportedLanguage:
        notice(L"请选择当前服务支持的语种再回填。", L"Choose a language supported by this service for replacement.", false); break;
    case Outcome::Failed: notice(L"未能翻译并替换，请核对输入框和服务。", L"Couldn't replace the text. Check the field and service.", false); break;
    }
}

void InputTranslation::notice(const wchar_t* zh, const wchar_t* en, bool active) {
    if (!window_) {
        const auto instance = GetModuleHandleW(nullptr);
        WNDCLASSW type{};
        type.lpfnWndProc = dispatch;
        type.hInstance = instance;
        type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        type.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
        type.lpszClassName = notice_class;
        if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
        const auto dpi = monitor_dpi(anchor_);
        dpi_ = dpi;
        const auto unit = [&](int n) { return dip(n, dpi); };
        const auto bounds = work_area(anchor_);
        const int width = std::min(unit(372), bounds.width()), height = std::min(unit(62), bounds.height());
        const int x = std::clamp(anchor_.x + unit(16), bounds.left, bounds.right - width);
        const int below = anchor_.y + unit(22);
        const int y = std::clamp(below + height <= bounds.bottom ? below : anchor_.y - height - unit(8), bounds.top, bounds.bottom - height);
        if (!CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, notice_class, L"WSnip", WS_POPUP | WS_BORDER,
                             x, y, width, height, host_, nullptr, instance, this)) return;
        apply_window_chrome(window_, appearance_, surface_style_, SurfaceRole::FloatingPanel, true);
        const auto theme = UiTheme::load(appearance_, surface_style_);
        background_color_ = theme.contrast ? GetSysColor(COLOR_WINDOW) : to_colorref(theme.card_bg);
        ink_color_ = theme.contrast ? GetSysColor(COLOR_WINDOWTEXT) : to_colorref(theme.ink_primary);
        if (background_) DeleteObject(background_);
        background_ = CreateSolidBrush(background_color_);
        set_excluded_from_capture(window_);
        const int edge = unit(12), button_width = unit(82), button_height = unit(30);
        caption_ = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT, edge, unit(10), width - edge * 2, height - unit(14),
                                 window_, nullptr, instance, nullptr);
        action_ = CreateWindowW(L"BUTTON", chinese_ ? L"取消" : L"Cancel", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                width - edge - button_width, (height - button_height) / 2, button_width, button_height,
                                window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(action_button)), instance, nullptr);
        if (!caption_ || !action_) { dismiss(); return; }
        font_ = CreateFontW(-unit(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        if (font_) {
            SendMessageW(caption_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
            SendMessageW(action_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
        }
    }
    RECT bounds{}, button{};
    GetClientRect(window_, &bounds);
    GetWindowRect(action_, &button);
    const int dpi = monitor_dpi(anchor_);
    const int margin = dip(12, dpi);
    const bool button_visible = active || !copy_result_.empty();
    const int right = bounds.right - margin - (button_visible ? button.right - button.left + margin : 0);
    SetWindowPos(caption_, nullptr, margin, dip(10, dpi), std::max(1, right - margin), bounds.bottom - margin,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowTextW(caption_, chinese_ ? zh : en);
    if (!copy_result_.empty()) {
        SetWindowTextW(action_, chinese_ ? L"复制译文" : L"Copy");
        EnableWindow(action_, TRUE);
    }
    ShowWindow(action_, button_visible ? SW_SHOWNA : SW_HIDE);
    ShowWindow(window_, SW_SHOWNOACTIVATE);
    if (!active && !SetTimer(window_, dismiss_timer, copy_result_.empty() ? 3200 : 12000, nullptr)) dismiss();
}

void InputTranslation::dismiss() {
    std::wstring{}.swap(copy_result_);
    if (window_) DestroyWindow(window_);
    if (font_) DeleteObject(font_);
    if (background_) DeleteObject(background_);
    caption_ = action_ = nullptr;
    font_ = nullptr;
    background_ = nullptr;
}

LRESULT CALLBACK InputTranslation::dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) {
        auto* self = static_cast<InputTranslation*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->window_ = window;
    }
    auto* self = reinterpret_cast<InputTranslation*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self) return DefWindowProcW(window, message, wp, lp);
    switch (message) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND:
        if (self->background_) {
            RECT rc{};
            GetClientRect(window, &rc);
            FillRect(reinterpret_cast<HDC>(wp), &rc, self->background_);
            return 1;
        }
        break;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        if (self->background_) {
            const auto dc = reinterpret_cast<HDC>(wp);
            SetTextColor(dc, self->ink_color_);
            SetBkColor(dc, self->background_color_);
            return reinterpret_cast<LRESULT>(self->background_);
        }
        break;
    case WM_NOTIFY:
        if (lp && reinterpret_cast<const NMHDR*>(lp)->code == NM_CUSTOMDRAW) {
            const auto& draw = *reinterpret_cast<const NMCUSTOMDRAW*>(lp);
            if (draw.dwDrawStage == CDDS_PREPAINT && draw.hdr.hwndFrom == self->action_) {
                const auto theme = UiTheme::load(self->appearance_, self->surface_style_);
                if (draw_themed_button_cd(draw, self->font_, theme, self->dpi_, theme.card_bg, !self->copy_result_.empty(), false))
                    return CDRF_SKIPDEFAULT;
            }
        }
        break;
    case WM_COMMAND:
        if (LOWORD(wp) == action_button && HIWORD(wp) == BN_CLICKED && reinterpret_cast<HWND>(lp) == self->action_) {
            if (self->copy_result_.empty()) self->cancel();
            else if (copy_text(window, self->copy_result_)) self->dismiss();
            else SetWindowTextW(self->caption_, self->chinese_ ? L"剪贴板忙，请再点一次复制。" : L"Clipboard busy. Try Copy again.");
            return 0;
        }
        break;
    case WM_TIMER:
        if (wp == dismiss_timer) { self->dismiss(); return 0; }
        break;
    case WM_NCDESTROY:
        self->window_ = nullptr;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        break;
    }
    return DefWindowProcW(window, message, wp, lp);
}

} // namespace wsnip::win
