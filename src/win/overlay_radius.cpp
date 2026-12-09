#include "win/overlay.hpp"
#include "wsnip_ids.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <utility>

namespace wsnip::win {
namespace {
void position_radius_dialog(HWND dialog, HWND anchor_window, Rect button) {
    POINT anchor{button.right, button.top};
    ClientToScreen(anchor_window, &anchor);
    const auto work = work_area(point(anchor));
    const int gap = dip(9, monitor_dpi(point(anchor)));
    RECT frame{};
    GetWindowRect(dialog, &frame);
    const int width = frame.right - frame.left, height = frame.bottom - frame.top;
    const int left = anchor.x + gap + width <= work.right ? anchor.x + gap : anchor.x - button.width() - gap - width;
    const int x = std::clamp(left, work.left, std::max(work.left, work.right - width));
    const int y = std::clamp(static_cast<int>(anchor.y), work.top, std::max(work.top, work.bottom - height));
    SetWindowPos(dialog, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void show_percent(HWND dialog, int value) {
    wchar_t label[6]{};
    swprintf_s(label, L"%d%%", value);
    SetDlgItemTextW(dialog, IDC_RADIUS_VALUE, label);
}
} // namespace

int Overlay::effective_radius() const {
    if (!regular_capture()) return radius_;
    return radius_for(selection_);
}

int Overlay::radius_for(Rect region) const {
    if (region.empty()) return 0;
    const auto short_side = std::min(region.width(), region.height());
    return std::min(short_side / 2, MulDiv(short_side, radius_percent_, 200));
}

void Overlay::refresh_rounded_geometry(Rect active, int radius) {
    if (rounded_bounds_ == active && rounded_radius_ == radius) return;
    rounded_mask_.Reset();
    rounded_corners_.Reset();
    rounded_bounds_ = active;
    rounded_radius_ = radius;
    auto& factory = *graphics_.d2d.Get();
    const auto round = D2D1::RoundedRect(box(active), static_cast<float>(radius), static_cast<float>(radius));
    ComPtr<ID2D1RectangleGeometry> square;
    if (FAILED(factory.CreateRoundedRectangleGeometry(round, &rounded_mask_)) ||
        FAILED(factory.CreateRectangleGeometry(box(active), &square))) return;
    // The inner rounded rectangle cancels the outer rectangle under the even-odd fill rule.
    ID2D1Geometry* shapes[]{square.Get(), rounded_mask_.Get()};
    factory.CreateGeometryGroup(D2D1_FILL_MODE_ALTERNATE, shapes, 2, &rounded_corners_);
}

void Overlay::set_radius_percent(int value) {
    value = std::clamp(value, 0, 100);
    if (std::exchange(radius_percent_, value) == value) return;
    if (radius_dialog_) {
        const auto current = SendDlgItemMessageW(radius_dialog_, IDC_RADIUS_SLIDER, TBM_GETPOS, 0, 0);
        if (current != value) SendDlgItemMessageW(radius_dialog_, IDC_RADIUS_SLIDER, TBM_SETPOS, TRUE, value);
        show_percent(radius_dialog_, value);
    }
    invalidate(unite(selection_, ui_bounds()));
}

void Overlay::remember_radius_percent() {
    if (!regular_capture() || prefs_.capture_radius_percent == radius_percent_) return;
    const auto previous = std::exchange(prefs_.capture_radius_percent, radius_percent_);
    if (prefs_.save()) return;
    prefs_.capture_radius_percent = previous;
    if (!ended_) set_window_status(prefs_.label(L"圆角比例未能保存。", L"Couldn't save the corner radius."));
}

void Overlay::close_radius_dialog() {
    if (const auto dialog = std::exchange(radius_dialog_, nullptr)) DestroyWindow(dialog);
    remember_radius_percent();
    if (!ended_) {
        SetFocus(hwnd_);
        invalidate(ui_bounds());
    }
}

void Overlay::toggle_radius_dialog(bool reset) {
    if (ended_ || selection_.empty() || tools_.in_place || drag_ != Drag::None) return;
    if (reset) set_radius_percent(0);
    if (reset || radius_dialog_) { close_radius_dialog(); return; }
    end_text(true);
    const auto window = CreateDialogParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_CAPTURE_RADIUS), hwnd_,
                                          radius_dialog_message, reinterpret_cast<LPARAM>(this));
    if (!window) return;
    ShowWindow(window, SW_SHOW);
    SetFocus(GetDlgItem(window, IDC_RADIUS_SLIDER));
    invalidate(ui_bounds());
}

bool Overlay::route(MSG& message) {
    if (!radius_dialog_ || (message.hwnd != radius_dialog_ && !IsChild(radius_dialog_, message.hwnd))) return false;
    if (message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN) {
        const bool control = GetKeyState(VK_CONTROL) < 0;
        const bool alt = GetKeyState(VK_MENU) < 0;
        const auto action = canvas_action(canvas_keys(), static_cast<UINT>(message.wParam));
        if (!control && action == CanvasAction::Radius) {
            if (!(message.lParam & (1LL << 30))) toggle_radius_dialog(alt);
            return true;
        }
        if (!control && !alt && action == CanvasAction::Cancel) { finish({}); return true; }
    }
    return IsDialogMessageW(radius_dialog_, &message) != FALSE;
}

INT_PTR CALLBACK Overlay::radius_dialog_message(HWND dialog, UINT message, WPARAM wp, LPARAM lp) try {
    if (message == WM_INITDIALOG) {
        auto& overlay = *reinterpret_cast<Overlay*>(lp);
        SetWindowLongPtrW(dialog, DWLP_USER, lp);
        overlay.radius_dialog_ = dialog;
        const auto& prefs = overlay.prefs_;
        SetWindowTextW(dialog, prefs.label(L"导出圆角", L"Rounded corners"));
        const auto description = prefs.label(L"圆角比例", L"Corner radius");
        SetDlgItemTextW(dialog, IDC_RADIUS_LABEL, description);
        SetDlgItemTextW(dialog, IDOK, prefs.label(L"完成", L"Done"));
        const auto slider = GetDlgItem(dialog, IDC_RADIUS_SLIDER);
        SendMessageW(slider, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100));
        SendMessageW(slider, TBM_SETPAGESIZE, 0, 10);
        SendMessageW(slider, TBM_SETPOS, TRUE, overlay.radius_percent_);
        if (overlay.accessibility_)
            overlay.accessibility_->SetHwndPropStr(slider, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF,
                                                   accessibility_name, description);
        show_percent(dialog, overlay.radius_percent_);
        const BOOL dark = prefs.appearance == Appearance::Dark || (prefs.appearance == Appearance::System && system_dark());
        DwmSetWindowAttribute(dialog, 20, &dark, sizeof(dark));
        set_excluded_from_capture(dialog);
        position_radius_dialog(dialog, overlay.hwnd_, overlay.layout_.frame(Item::Radius));
        return TRUE;
    }
    auto* overlay = reinterpret_cast<Overlay*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!overlay) return FALSE;
    switch (message) {
    case WM_HSCROLL:
        if (reinterpret_cast<HWND>(lp) == GetDlgItem(dialog, IDC_RADIUS_SLIDER)) {
            overlay->set_radius_percent(static_cast<int>(SendMessageW(reinterpret_cast<HWND>(lp), TBM_GETPOS, 0, 0)));
            return TRUE;
        }
        break;
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL) { overlay->close_radius_dialog(); return TRUE; }
        break;
    case WM_CLOSE: overlay->close_radius_dialog(); return TRUE;
    case WM_DESTROY:
        if (overlay->accessibility_)
            overlay->accessibility_->ClearHwndProps(GetDlgItem(dialog, IDC_RADIUS_SLIDER), static_cast<DWORD>(OBJID_CLIENT),
                                                    CHILDID_SELF, &accessibility_name, 1);
        break;
    case WM_NCDESTROY:
        if (overlay->radius_dialog_ == dialog) overlay->radius_dialog_ = nullptr;
        break;
    }
    return FALSE;
} catch (...) {
    DestroyWindow(dialog);
    return FALSE;
}

} // namespace wsnip::win
