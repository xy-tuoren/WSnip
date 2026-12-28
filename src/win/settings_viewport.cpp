#include "win/settings.hpp"
#include "win/screen.hpp"
#include "win/settings_control_ids.hpp"

#include <commctrl.h>

namespace wsnip::win {

Rect Settings::fit_form(Rect work, const RECT* suggested) const {
    RECT outer{0, 0, units(form_width), units(form_height)};
    AdjustWindowRectExForDpi(&outer, frame_style, FALSE, 0, static_cast<UINT>(dpi_));
    auto width = static_cast<int>(outer.right - outer.left);
    auto height = static_cast<int>(outer.bottom - outer.top);
    // Reserve the bar's width if possible so a short screen needs only vertical scrolling.
    if (height > work.height()) width += GetSystemMetricsForDpi(SM_CXVSCROLL, dpi_);
    if (width > work.width()) height += GetSystemMetricsForDpi(SM_CYHSCROLL, dpi_);
    width = std::min(width, work.width());
    height = std::min(height, work.height());
    const int left = suggested ? std::clamp(static_cast<int>(suggested->left), work.left, work.right - width) :
                                 work.left + (work.width() - width) / 2;
    const int top = suggested ? std::clamp(static_cast<int>(suggested->top), work.top, work.bottom - height) :
                                work.top + (work.height() - height) / 2;
    return {left, top, left + width, top + height};
}

void Settings::place_form(const RECT& proposed) {
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    const auto work = GetMonitorInfoW(MonitorFromRect(&proposed, MONITOR_DEFAULTTONEAREST), &monitor)
        ? rect(monitor.rcWork) : work_area(screen_cursor());
    const auto frame = fit_form(work, &proposed);
    SetWindowPos(hwnd_, nullptr, frame.left, frame.top, frame.width(), frame.height(), SWP_NOACTIVATE | SWP_NOZORDER);
}

void Settings::change_dpi(int dpi, const RECT& proposed) {
    if (dpi <= 0) return;
    const auto focus = GetFocus();
    auto field = focus;
    while (field && field != hwnd_ && GetParent(field) != hwnd_) field = GetParent(field);
    const int id = field && field != hwnd_ ? GetDlgCtrlID(field) : 0;
    const bool threshold = id == OcrAutoLineLimit || id == OcrAutoCharacterLimit;
    const bool pending = threshold || id == WatermarkId || id == HistoryLimitId || id == NotificationDurationId || id == DelayId;
    wchar_t draft[watermark_text_limit + 1]{};
    if (pending) GetWindowTextW(field, draft, static_cast<int>(std::size(draft)));
    wchar_t type[32]{};
    if (id) GetClassNameW(focus, type, static_cast<int>(std::size(type)));
    const bool editing = _wcsicmp(type, WC_EDITW) == 0;
    DWORD first{}, last{};
    if (editing) SendMessageW(focus, EM_GETSEL, reinterpret_cast<WPARAM>(&first), reinterpret_cast<LPARAM>(&last));

    dpi_ = dpi;
    place_form(proposed);
    surface_.reset();
    update_viewport();
    build();
    if (!id) return;
    const auto replacement = GetDlgItem(hwnd_, id);
    if (!replacement) return;
    if (pending) SetWindowTextW(replacement, draft);
    SetFocus(replacement);
    const auto new_focus = GetFocus();
    if (editing && (new_focus == replacement || IsChild(replacement, new_focus)))
        SendMessageW(new_focus, EM_SETSEL, first, last);
}

void Settings::update_viewport() {
    if (updating_viewport_ || !hwnd_) return;
    updating_viewport_ = true;
    const int width = units(form_width), height = units(form_height);
    // A previous pair of scrollbars can keep each other alive after a monitor change.
    if (GetWindowLongPtrW(hwnd_, GWL_STYLE) & (WS_VSCROLL | WS_HSCROLL)) {
        // Reset the range too. Merely hiding a bar leaves the next identical SetScrollInfo a no-op.
        SCROLLINFO empty{sizeof(empty), SIF_PAGE | SIF_RANGE, 0, 0, 1, 0, 0};
        SetScrollInfo(hwnd_, SB_HORZ, &empty, FALSE);
        SetScrollInfo(hwnd_, SB_VERT, &empty, FALSE);
    }
    RECT visible{};
    GetClientRect(hwnd_, &visible);
    for (int pass = 0; pass < 3; ++pass) {
        const auto update = [&](int axis, int size, LONG page, int position) {
            SCROLLINFO info{sizeof(info), SIF_PAGE | SIF_RANGE | SIF_POS, 0, size - 1,
                            static_cast<UINT>(std::max(1L, page)), position, 0};
            SetScrollInfo(hwnd_, axis, &info, TRUE);
        };
        update(SB_HORZ, width, visible.right, offset_.x);
        update(SB_VERT, height, visible.bottom, offset_.y);
        const auto old = visible;
        GetClientRect(hwnd_, &visible);
        if (EqualRect(&old, &visible)) break;
    }
    extent_ = {std::max(0, width - static_cast<int>(visible.right)), std::max(0, height - static_cast<int>(visible.bottom))};
    wheel_ = {};
    set_offset(offset_);
    if (!building_) layout_header();
    updating_viewport_ = false;
}

void Settings::set_offset(Point next) {
    next.x = std::clamp(next.x, 0, extent_.x);
    next.y = std::clamp(next.y, 0, extent_.y);
    if (next == offset_) return;
    offset_ = next;
    SetScrollPos(hwnd_, SB_HORZ, offset_.x, TRUE);
    SetScrollPos(hwnd_, SB_VERT, offset_.y, TRUE);
    // Always place from the original DIP layout. Moving a clipped child incrementally can leave stale fragments.
    constexpr UINT flags = SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOCOPYBITS;
    const auto left = [&](const Control& child) {
        const auto shift = settings_header_item(GetDlgCtrlID(child.window)) ? std::min(next.x, header_.scroll_limit) : next.x;
        return child.origin.x - shift;
    };
    auto batch = BeginDeferWindowPos(static_cast<int>(children_.size()));
    for (const auto& child : children_) {
        if (!batch) break;
        batch = DeferWindowPos(batch, child.window, nullptr, left(child), child.origin.y - next.y, 0, 0, flags);
    }
    if (!batch || !EndDeferWindowPos(batch)) {
        for (const auto& child : children_)
            SetWindowPos(child.window, nullptr, left(child), child.origin.y - next.y, 0, 0, flags);
    }
    RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

void Settings::scroll(int axis, int action) {
    SCROLLINFO info{};
    info.cbSize = sizeof(info);
    info.fMask = SIF_ALL;
    if (!GetScrollInfo(hwnd_, axis, &info)) return;
    auto next = offset_;
    auto& position = axis == SB_HORZ ? next.x : next.y;
    const auto page = std::max(units(20), static_cast<int>(info.nPage) - units(30));
    switch (action) {
    case SB_LINEUP: position -= units(20); break;
    case SB_LINEDOWN: position += units(20); break;
    case SB_PAGEUP: position -= page; break;
    case SB_PAGEDOWN: position += page; break;
    case SB_THUMBTRACK: case SB_THUMBPOSITION: position = info.nTrackPos; break;
    case SB_TOP: position = 0; break;
    case SB_BOTTOM: position = info.nMax; break;
    default: return;
    }
    set_offset(next);
}

bool Settings::scroll_wheel(UINT message, WPARAM wp) {
    const bool horizontal = message == WM_MOUSEHWHEEL || (extent_.x && (!extent_.y || (LOWORD(wp) & MK_SHIFT)));
    if (!(horizontal ? extent_.x : extent_.y)) return false;
    auto& remainder = horizontal ? wheel_.x : wheel_.y;
    remainder += GET_WHEEL_DELTA_WPARAM(wp) * (message == WM_MOUSEHWHEEL ? 1 : -1);
    const int ticks = remainder / WHEEL_DELTA;
    remainder %= WHEEL_DELTA;
    if (ticks) {
        UINT amount = 3;
        SystemParametersInfoW(horizontal ? SPI_GETWHEELSCROLLCHARS : SPI_GETWHEELSCROLLLINES, 0, &amount, 0);
        RECT visible{};
        GetClientRect(hwnd_, &visible);
        const auto page = static_cast<int>(horizontal ? visible.right : visible.bottom);
        const auto distance = amount == WHEEL_PAGESCROLL ? page : std::min(page, units(18) * static_cast<int>(std::min(amount, 100u)));
        auto next = offset_;
        (horizontal ? next.x : next.y) += ticks * distance;
        set_offset(next);
    }
    return true;
}

void Settings::reveal(HWND control) {
    if (building_ || updating_viewport_ || (!extent_.x && !extent_.y)) return;
    RECT bounds{}, area{};
    GetClientRect(hwnd_, &area);
    if (settings_header_item(GetDlgCtrlID(control))) {
        if (control == tab_) {
            const int selected = TabCtrl_GetCurSel(tab_);
            if (selected <= 0 || !TabCtrl_GetItemRect(tab_, selected, &bounds)) { set_offset({}); return; }
            MapWindowPoints(tab_, hwnd_, reinterpret_cast<POINT*>(&bounds), 2);
        } else {
            GetWindowRect(control, &bounds);
            MapWindowPoints(nullptr, hwnd_, reinterpret_cast<POINT*>(&bounds), 2);
        }
        const int right = static_cast<int>(bounds.right) + std::min(header_.scroll_limit, offset_.x) + units(6);
        set_offset({right - static_cast<int>(area.right), 0});
        return;
    }
    GetWindowRect(control, &bounds);
    // Include the field's label when both fit. This matters after navigating back from the far-right buttons.
    if (extent_.x) {
        // Layout may run before the top-level window is shown. Check the sibling's own visibility.
        if (const auto label = GetWindow(control, GW_HWNDPREV); label && (GetWindowLongPtrW(label, GWL_STYLE) & WS_VISIBLE)) {
            RECT sibling{};
            wchar_t type[16]{};
            GetClassNameW(label, type, static_cast<int>(std::size(type)));
            GetWindowRect(label, &sibling);
            if (_wcsicmp(type, WC_STATICW) == 0 && sibling.right <= bounds.left &&
                sibling.top < bounds.bottom && sibling.bottom > bounds.top &&
                bounds.right - sibling.left + units(12) <= area.right)
                bounds.left = sibling.left;
        }
    }
    MapWindowPoints(nullptr, hwnd_, reinterpret_cast<POINT*>(&bounds), 2);
    const auto shift = [&](LONG a, LONG b, LONG space) {
        const int gap = units(6);
        return static_cast<int>(a < gap ? a - gap : std::max(0L, b + gap - space));
    };
    set_offset({offset_.x + shift(bounds.left, bounds.right, area.right),
                offset_.y + shift(bounds.top, bounds.bottom, area.bottom)});
}

LRESULT CALLBACK Settings::follow_focus(HWND window, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(window, follow_focus, id);
    if (msg == WM_SETFOCUS) reinterpret_cast<Settings*>(data)->reveal(window);
    return DefSubclassProc(window, msg, wp, lp);
}

} // namespace wsnip::win
