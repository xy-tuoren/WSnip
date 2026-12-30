#include "win/settings.hpp"
#include "win/screen.hpp"
#include "win/settings_control_ids.hpp"

#include <commctrl.h>

namespace wsnip::win {

Rect Settings::fit_form(Rect work, const RECT* suggested) const {
    RECT outer{0, 0, units(form_width), units(form_height)};
    AdjustWindowRectExForDpi(&outer, integrated_frame, FALSE, 0, static_cast<UINT>(dpi_));
    outer.top = -1;
    auto width = static_cast<int>(outer.right - outer.left);
    auto height = static_cast<int>(outer.bottom - outer.top);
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

    offset_ = {MulDiv(offset_.x, dpi, dpi_), MulDiv(offset_.y, dpi, dpi_)};
    dpi_ = dpi;
    place_form(proposed);
    surface_.reset();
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

Rect Settings::body_view() const {
    RECT client{};
    GetClientRect(hwnd_, &client);
    const int top = units(stacked_header(client.right) ? stacked_header_height : header_height);
    return {0, top, static_cast<int>(client.right), std::max(top + 1, static_cast<int>(client.bottom) - units(footer_height))};
}

int Settings::page_width() const {
    return std::max(units(minimum_page_width), body_view().width());
}

int Settings::extra_page_height() const {
    // Keep the same native controls, tab order and drafts while resizing.
    if (page_width() >= units(minimum_width - 20)) return 0;
    if (selected_tab_ == 1 && !canvas_shortcuts_page_) return 40;
    if (selected_tab_ == 3) return 512;
    return 0;
}

int Settings::side_inset() const {
    const int extra = std::clamp(page_width() - units(minimum_width), 0, units(140));
    return units(16) + MulDiv(extra, 12, 140);
}

int Settings::sidebar_width() const {
    return std::clamp(page_width() - units(584), units(168), units(256));
}

Rect Settings::position(Rect area, Column column) const {
    const auto view = body_view();
    const bool footer = column == Column::Footer;
    const int width = page_width();
    int left = side_inset(), right = (footer ? view.width() : width) - left;
    const int extra = extra_page_height();
    if (column == Column::NumberEdit && !colors_.contrast) {
        area.top += 4;
        area.bottom -= 4;
    }
    if (column == Column::Services && !extra) right = left + sidebar_width();
    if (column == Column::Details) {
        if (extra) area = area.offset(0, extra);
        else left += sidebar_width() + units(14);
    }
    if (column == Column::Body && selected_tab_ == 1 && extra && area.top >= 26) {
        // Preset, apply and reset share the second row under the page switch.
        if (area.top == 26 && area.left > 0) area.left = 18;
        area = area.offset(0, extra);
    }
    // Shorten the right-hand group as one unit, keeping adjacent button
    // edges aligned. Switches and the numeric controls keep their target sizes.
    const bool small_picker = (area.left == -176 && area.right == -16) || area.right == -192;
    const int shrink = !small_picker && column == Column::Body && (selected_tab_ == 0 || selected_tab_ == 2)
        ? std::clamp(units(542) - width, 0, units(56)) : 0;
    const auto x = [&](int edge) {
        const auto inset = shrink ? MulDiv(shrink, std::clamp(-edge - 40, 0, 252), 252) : 0;
        return (edge < 0 ? right : left) + units(edge) + inset - (footer ? 0 : offset_.x);
    };
    const int top = footer ? view.bottom : view.top - offset_.y;
    return {x(area.left), top + units(area.top), x(area.right), top + units(area.bottom)};
}

void Settings::update_viewport() {
    if (updating_viewport_ || !hwnd_ || building_) return;
    updating_viewport_ = true;
    // The vertical bar lives in the right margin of the scrolling body. Switching
    // pages never changes the width or hit rectangles of the header and footer.
    const auto style = GetWindowLongPtrW(hwnd_, GWL_STYLE);
    const auto view = body_view();
    const int dy = GetSystemMetricsForDpi(SM_CYHSCROLL, dpi_);
    const int full_height = view.height() + ((style & WS_HSCROLL) ? dy : 0);
    const int width = units(minimum_page_width), height = units(page_height_ + extra_page_height());
    const int page_x = std::max(1, view.width());
    const bool horizontal = width > page_x;
    const int page_y = std::max(1, full_height - (horizontal ? dy : 0));
    extent_ = {std::max(0, width - page_x), std::max(0, height - page_y)};
    offset_ = {std::clamp(offset_.x, 0, extent_.x), std::clamp(offset_.y, 0, extent_.y)};
    const auto range = [&](int axis, int content, int page, int position) {
        SCROLLINFO info{sizeof(info), SIF_PAGE | SIF_RANGE | SIF_POS, 0, std::max(0, content - 1),
                        static_cast<UINT>(page), position, 0};
        if (axis == SB_VERT && scrollbar_) SetScrollInfo(scrollbar_, SB_CTL, &info, TRUE);
        else SetScrollInfo(hwnd_, axis, &info, TRUE);
    };
    range(SB_HORZ, width, page_x, offset_.x);
    range(SB_VERT, height, page_y, offset_.y);
    if (scrollbar_) {
        const int bar = std::min(side_inset(), colors_.contrast ? GetSystemMetricsForDpi(SM_CXVSCROLL, dpi_) : units(14));
        SetWindowPos(scrollbar_, nullptr, page_x - bar, view.top, bar, page_y,
                     SWP_NOACTIVATE | SWP_NOZORDER | (extent_.y ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    }
    wheel_ = {};
    layout_controls();
    updating_viewport_ = false;
}

void Settings::layout_controls(bool body_only) {
    const auto view = body_view();
    constexpr UINT flags = SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOCOPYBITS | SWP_NOREDRAW;
    const auto fixed = [body_only](const auto& item) {
        return settings_header_item(GetDlgCtrlID(item.window)) || (body_only && item.column == Column::Footer);
    };
    auto batch = BeginDeferWindowPos(static_cast<int>(children_.size()));
    for (const auto& item : children_) {
        if (!batch) break;
        if (fixed(item)) continue;
        const auto rect = position(item.bounds, item.column);
        batch = DeferWindowPos(batch, item.window, nullptr, rect.left, rect.top, rect.width(), rect.height(), flags);
    }
    if (!batch || !EndDeferWindowPos(batch)) {
        for (const auto& item : children_) {
            if (fixed(item)) continue;
            const auto rect = position(item.bounds, item.column);
            SetWindowPos(item.window, nullptr, rect.left, rect.top, rect.width(), rect.height(), flags);
        }
    }
    // The native controls remain focusable, including rows outside the viewport.
    // Clip their paint and hit tests so a partly visible row cannot cover either bar.
    for (auto& item : children_) {
        if (item.column == Column::Footer || settings_header_item(GetDlgCtrlID(item.window))) continue;
        const auto rect = position(item.bounds, item.column);
        const int height = item.field_height ? item.field_height : rect.height();
        const int first = std::clamp(view.top - rect.top, 0, height);
        const int last = std::clamp(view.bottom - rect.top, 0, height);
        const bool clipped = first != 0 || last != height;
        const Rect clip = clipped ? Rect{0, first, rect.width(), last} : Rect{};
        if (item.clip == clip) continue;
        const auto region = clipped ? CreateRectRgn(0, first, rect.width(), last) : nullptr;
        if (clipped && !region) continue;
        if (SetWindowRgn(item.window, region, FALSE)) item.clip = clip;
        else if (region) DeleteObject(region);
    }
    if (!body_only) {
        // refresh_header also lays out the caption buttons. Do this once per resize.
        if (header_.maximized != (IsZoomed(hwnd_) != FALSE)) refresh_header();
        else layout_header();
    }
    const auto body = native(view);
    RedrawWindow(hwnd_, body_only ? &body : nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

void Settings::set_offset(Point next) {
    next.x = std::clamp(next.x, 0, extent_.x);
    next.y = std::clamp(next.y, 0, extent_.y);
    if (next == offset_) return;
    hide_selection_help();
    const bool vertical_only = next.x == offset_.x;
    const bool vertical_changed = next.y != offset_.y;
    offset_ = next;
    if (!vertical_only) SetScrollPos(hwnd_, SB_HORZ, offset_.x, TRUE);
    if (vertical_changed) SetScrollPos(scrollbar_ ? scrollbar_ : hwnd_, scrollbar_ ? SB_CTL : SB_VERT, offset_.y, TRUE);
    layout_controls(vertical_only);
}

void Settings::scroll(int axis, int action) {
    hide_selection_help();
    SCROLLINFO info{};
    info.cbSize = sizeof(info);
    info.fMask = SIF_ALL;
    const auto bar = axis == SB_VERT ? scrollbar_ : nullptr;
    if (!GetScrollInfo(bar ? bar : hwnd_, bar ? SB_CTL : axis, &info)) return;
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

LRESULT CALLBACK Settings::paint_scrollbar(HWND window, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(window, paint_scrollbar, id);
    auto& owner = *reinterpret_cast<Settings*>(data);
    if (owner.colors_.contrast) return DefSubclassProc(window, msg, wp, lp);
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_MOUSEMOVE || msg == WM_MOUSELEAVE || msg == WM_CAPTURECHANGED) {
        if (msg == WM_MOUSEMOVE) {
            TRACKMOUSEEVENT leave{sizeof(leave), TME_LEAVE, window, 0};
            TrackMouseEvent(&leave);
        }
        InvalidateRect(window, nullptr, FALSE);
    }
    if (msg != WM_PAINT && msg != WM_PRINTCLIENT) return DefSubclassProc(window, msg, wp, lp);
    PAINTSTRUCT state{};
    const auto dc = msg == WM_PAINT ? BeginPaint(window, &state) : reinterpret_cast<HDC>(wp);
    RECT area{};
    GetClientRect(window, &area);
    const auto cursor = client_cursor(window);
    const bool hot = GetCapture() == window || PtInRect(&area, {cursor.x, cursor.y});
    if (dc) {
        const auto& theme = owner.colors_;
        if (auto* target = owner.ui_painter_.begin(dc, area)) {
            target->Clear(theme.canvas_bg);
            const float radius = static_cast<float>(owner.units(hot ? 4 : 2));
            const float cx = area.right * .5f;
            // GetScrollBarInfo can report the previous page's thumb until a
            // native paint. Use the same range and offset as the page itself.
            const int height = static_cast<int>(area.bottom);
            const int arrow = std::min(height / 2, GetSystemMetricsForDpi(SM_CYVSCROLL, owner.dpi_));
            const int track = height - 2 * arrow;
            const int range = owner.extent_.y;
            const int thumb = std::min(track, std::max(owner.units(8), MulDiv(track, height, height + range)));
            const int top = arrow + (range > 0 ? MulDiv(track - thumb, owner.offset_.y, range) : 0);
            auto ink = theme.ink_muted;
            ink.a = hot ? .92f : .48f;
            if (thumb > 0) {
                const auto box = D2D1::RectF(cx - radius, static_cast<float>(top),
                                             cx + radius, static_cast<float>(top + thumb));
                target->FillRoundedRectangle(D2D1::RoundedRect(box, radius, radius), owner.ui_painter_.brush(ink));
            }
            if (hot) {
                const float arm = static_cast<float>(owner.units(3));
                for (const int direction : {-1, 1}) {
                    const float y = direction < 0 ? arrow * .5f : area.bottom - arrow * .5f;
                    auto* brush = owner.ui_painter_.brush(theme.ink_secondary);
                    const float line = std::max(1.f, owner.dpi_ / 96.f);
                    target->DrawLine({cx - arm, y}, {cx, y + direction * arm}, brush, line);
                    target->DrawLine({cx + arm, y}, {cx, y + direction * arm}, brush, line);
                }
            }
            owner.ui_painter_.end();
        } else DefSubclassProc(window, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
    }
    if (msg == WM_PAINT) EndPaint(window, &state);
    return 0;
}

bool Settings::scroll_wheel(UINT message, WPARAM wp) {
    hide_selection_help();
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
        const auto page = horizontal ? static_cast<int>(visible.right) : body_view().height();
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
    if (settings_footer_item(GetDlgCtrlID(control))) return;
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
    const auto view = body_view();
    set_offset({offset_.x + shift(bounds.left, bounds.right, area.right),
                offset_.y + shift(bounds.top - view.top, bounds.bottom - view.top, view.height())});
}

LRESULT CALLBACK Settings::follow_focus(HWND window, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(window, follow_focus, id);
    auto& owner = *reinterpret_cast<Settings*>(data);
    if (msg == WM_SETFOCUS) owner.reveal(window);
    if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) {
        const int control = GetDlgCtrlID(window);
        if (const auto* number = capture_number_for(control); number && control == number->edit && !owner.colors_.contrast) {
            RECT row{};
            GetWindowRect(window, &row);
            MapWindowPoints(nullptr, owner.hwnd_, reinterpret_cast<POINT*>(&row), 2);
            InflateRect(&row, owner.units(56), owner.units(6));
            InvalidateRect(owner.hwnd_, &row, FALSE);
        }
    }
    if (msg == WM_KILLFOCUS && GetDlgCtrlID(window) == RevealTranslationKey)
        owner.reveal_translation_key(false);
    if (GetDlgCtrlID(window) == SelectionHelpId) {
        auto& header = owner.header_;
        if (msg == WM_MOUSEMOVE && !header.help_tracking) {
            TRACKMOUSEEVENT track{sizeof(track), TME_HOVER | TME_LEAVE, window, 300};
            header.help_tracking = TrackMouseEvent(&track) != FALSE;
        } else if (msg == WM_MOUSEHOVER && !header.help_window) {
            owner.show_selection_help(false);
        } else if (msg == WM_MOUSELEAVE) {
            header.help_tracking = false;
            if (!header.help_pinned) owner.hide_selection_help();
        } else if (msg == WM_KILLFOCUS) owner.hide_selection_help();
    }
    return DefSubclassProc(window, msg, wp, lp);
}

} // namespace wsnip::win
