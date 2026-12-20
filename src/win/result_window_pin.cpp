#include "win/result_window_pin.hpp"

#include "win/brief_notice.hpp"
#include "win/messages.hpp"

namespace wsnip::win {

bool ResultWindowPin::create(HWND owner, int id, ResultWindowKind kind, const Preferences& prefs) {
    window_ = owner;
    kind_ = kind;
    control_ = CreateWindowExW(0, L"BUTTON", prefs.label(L"窗口置顶", L"Keep on top"),
        WS_CHILD | WS_TABSTOP | BS_AUTOCHECKBOX | BS_PUSHLIKE, 0, 0, 1, 1, window_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    return control_ != nullptr;
}

void ResultWindowPin::reload() {
    pinned_ = result_window_pinned(kind_);
    SendMessageW(control_, BM_SETCHECK, pinned_ ? BST_CHECKED : BST_UNCHECKED, 0);
    if (pinned_) KillTimer(window_, dismiss_timer);
    update_level();
}

bool ResultWindowPin::toggle() {
    const bool checked = SendMessageW(control_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    if (!set_result_window_pinned(kind_, checked)) {
        SendMessageW(control_, BM_SETCHECK, pinned_ ? BST_CHECKED : BST_UNCHECKED, 0);
        return false;
    }
    pinned_ = checked;
    if (pinned_) KillTimer(window_, dismiss_timer);
    update_level();
    if (const auto host = GetWindow(window_, GW_OWNER)) PostMessageW(host, result_window_pin_changed, 0, 0);
    return true;
}

void ResultWindowPin::update_level() const {
    // The focused panel must also sit above WSnip's pinned images.
    const bool topmost = pinned_ || active_;
    if (((GetWindowLongPtrW(window_, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0) == topmost) return;
    SetWindowPos(window_, topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
        SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
}

void ResultWindowPin::activation_changed(bool active) {
    active_ = active;
    update_level();
    if (active_) {
        activated_ = true;
        KillTimer(window_, dismiss_timer);
    } else if (activated_ && !pinned_ && kind_ != ResultWindowKind::Formula) {
        SetTimer(window_, dismiss_timer, 80, nullptr);
    }
}

void ResultWindowPin::await_activation() {
    activated_ = false;
    KillTimer(window_, dismiss_timer);
}

bool ResultWindowPin::should_dismiss() const {
    KillTimer(window_, dismiss_timer);
    if (!activated_ || active_ || pinned_ || kind_ == ResultWindowKind::Formula ||
        !IsWindowVisible(window_) || !IsWindowEnabled(window_) || IsIconic(window_)) return false;
    DWORD owner{};
    GetWindowThreadProcessId(GetForegroundWindow(), &owner);
    if (owner == GetCurrentProcessId()) return false;
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    constexpr auto menu = GUI_INMENUMODE | GUI_SYSTEMMENUMODE | GUI_POPUPMENUMODE | GUI_INMOVESIZE;
    return !GetGUIThreadInfo(GetCurrentThreadId(), &info) || !(info.flags & menu);
}

void ResultWindowPin::notify_copy(BriefNotice& notice, const Preferences& prefs, const wchar_t* zh, const wchar_t* en) const {
    RECT bounds{};
    if (GetWindowRect(window_, &bounds)) {
        const Point anchor{(bounds.left + bounds.right) / 2, (bounds.top + bounds.bottom) / 2};
        notice.present(prefs.label(zh, en), anchor, prefs.appearance, prefs.notification_tenths, prefs.surface_style);
    }
}

} // namespace wsnip::win
