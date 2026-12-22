#include "win/collage_studio.hpp"

#include <windowsx.h>
#include <limits>
#include <utility>

namespace wsnip::win {
namespace {
constexpr UINT_PTR scroll_timer = 0x5753; // Owned by the list window, only during a drag at an edge.

int source_hit(HWND list, POINT point) {
    LVHITTESTINFO hit{};
    hit.pt = point;
    return ListView_HitTest(list, &hit);
}

void track_leave(HWND window) {
    TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, window, 0};
    TrackMouseEvent(&tracking);
}
} // namespace

void CollageStudio::populate_sources(int selected) {
    const auto list = control(Sources);
    cancel_source_gesture();
    show_source_actions(-1);
    synchronizing_ = true;
    SendMessageW(list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(list);
    ListView_SetImageList(list, nullptr, LVSIL_NORMAL);
    if (thumbnails_) ImageList_Destroy(thumbnails_);
    const Point size{units(104), units(55)};
    thumbnails_ = ImageList_Create(size.x, size.y, ILC_COLOR32, static_cast<int>(prepared_.size()), 1);
    for (int i = 0; i < static_cast<int>(prepared_.size()); ++i) {
        const auto& input = *prepared_[static_cast<size_t>(i)];
        const auto name = std::to_wstring(i + 1) + L". " + input.source.name;
        LVITEMW row{};
        row.mask = LVIF_TEXT | LVIF_IMAGE;
        row.iItem = i;
        row.iImage = I_IMAGENONE;
        row.pszText = const_cast<wchar_t*>(name.c_str());
        if (thumbnails_) {
            if (const auto thumbnail = fit_thumbnail_bitmap(input.preview, size)) {
                row.iImage = ImageList_Add(thumbnails_, thumbnail, nullptr);
                DeleteObject(thumbnail);
            }
        }
        ListView_InsertItem(list, &row);
    }
    if (thumbnails_) ListView_SetImageList(list, thumbnails_, LVSIL_NORMAL);
    ListView_Arrange(list, LVA_DEFAULT);
    if (selected >= 0 && selected < static_cast<int>(prepared_.size())) {
        ListView_SetItemState(list, selected, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(list, selected, FALSE);
    }
    SendMessageW(list, WM_SETREDRAW, TRUE, 0);
    synchronizing_ = false;
    InvalidateRect(list, nullptr, TRUE);
    update_controls();
}

void CollageStudio::move_source(int from, int to) {
    const int count = static_cast<int>(prepared_.size());
    if (closing_ || dialog_open_ || annotator_ || viewer_.window() || applying_or_opening_editor() ||
        from == to || from < 0 || to < 0 || from >= count || to >= count) return;
    const auto focus = GetFocus();
    stash_annotation();
    const auto first = prepared_.begin();
    if (from < to) std::rotate(first + from, first + from + 1, first + to + 1);
    else std::rotate(first + to, first + from, first + from + 1);
    populate_sources(to);
    update_plan();
    if (focus == control(Sources) || ((focus == control(Earlier) || focus == control(Later)) && !IsWindowEnabled(focus)))
        SetFocus(control(Sources));
    dispatch_pending();
}

void CollageStudio::remove_source() {
    if (closing_ || dialog_open_ || annotator_ || viewer_.window() || applying_or_opening_editor()) return;
    const auto selected = ListView_GetNextItem(control(Sources), -1, LVNI_SELECTED);
    if (selected < 0 || selected >= static_cast<int>(prepared_.size())) return;
    stash_annotation();
    prepared_.erase(prepared_.begin() + selected);
    populate_sources(std::min(selected, static_cast<int>(prepared_.size()) - 1));
    update_plan();
    dispatch_pending();
}

bool CollageStudio::setup_strip() {
    const auto list = control(Sources);
    const auto button = [&](const wchar_t* label) {
        return CreateWindowExW(0, L"BUTTON", label, WS_CHILD | BS_PUSHBUTTON, 0, 0, 0, 0, list, nullptr,
                               GetModuleHandleW(nullptr), nullptr);
    };
    card_edit_ = button(preferences_.label(L"编辑", L"Edit"));
    card_remove_ = button(preferences_.label(L"移除", L"Remove"));
    for (auto child : {card_edit_, card_remove_}) {
        if (!child || !SetWindowSubclass(child, strip_button_dispatch, 1, 0)) return false;
    }
    return SetWindowSubclass(list, strip_dispatch, 1, reinterpret_cast<DWORD_PTR>(this)) != FALSE;
}

void CollageStudio::show_source_actions(int index) {
    if (index == card_index_) return;
    const auto list = control(Sources);
    RECT icon{};
    if (index < 0 || !IsWindowEnabled(list) || !ListView_GetItemRect(list, index, &icon, LVIR_ICON)) {
        card_index_ = -1;
        ShowWindow(card_edit_, SW_HIDE);
        ShowWindow(card_remove_, SW_HIDE);
        return;
    }
    card_index_ = index;
    const int inset = units(2), height = units(21);
    const UINT flags = SWP_NOACTIVATE | SWP_SHOWWINDOW;
    SetWindowPos(card_edit_, HWND_TOP, icon.left + inset, icon.bottom - inset - height, units(37), height, flags);
    SetWindowPos(card_remove_, HWND_TOP, icon.right - inset - units(58), icon.top + inset, units(58), height, flags);
    EnableWindow(card_edit_, !dialog_open_ && (work_ == Work::Idle || work_ == Work::Preview) && sources_.empty());
}

void CollageStudio::cancel_source_gesture() {
    if (gesture_.source < 0) return;
    const auto list = control(Sources);
    const auto old = std::exchange(gesture_, SourceGesture{});
    if (old.scroll_direction) KillTimer(list, scroll_timer);
    if (old.target >= 0) {
        LVINSERTMARK mark{sizeof(mark), 0, -1, 0};
        ListView_SetInsertMark(list, &mark);
    }
    if (GetCapture() == list) ReleaseCapture();
}

void CollageStudio::drag_source_to(POINT point) {
    const auto list = control(Sources);
    gesture_.last = point;
    if (!gesture_.dragging) {
        if (std::abs(point.x - gesture_.down.x) < std::max(1, GetSystemMetricsForDpi(SM_CXDRAG, dpi_)) &&
            std::abs(point.y - gesture_.down.y) < std::max(1, GetSystemMetricsForDpi(SM_CYDRAG, dpi_))) return;
        gesture_.dragging = true;
        show_source_actions(-1);
    }
    RECT area{};
    GetClientRect(list, &area);
    int target = -1, direction = 0;
    if (PtInRect(&area, point)) {
        long distance = std::numeric_limits<long>::max();
        for (int i = 0; i < ListView_GetItemCount(list); ++i) {
            RECT icon{};
            if (!ListView_GetItemRect(list, i, &icon, LVIR_ICON)) continue;
            const long dx = std::abs(point.x - (icon.left + icon.right) / 2);
            if (dx < distance) { distance = dx; target = i; }
        }
        SCROLLINFO info{sizeof(info), SIF_RANGE | SIF_PAGE | SIF_POS, 0, 0, 0, 0, 0};
        if (GetScrollInfo(list, SB_HORZ, &info)) {
            if (point.x < units(24) && info.nPos > info.nMin) direction = -1;
            else if (point.x >= area.right - units(24) && info.nPos < info.nMax - static_cast<int>(info.nPage) + 1) direction = 1;
        }
    }
    if (direction != gesture_.scroll_direction) {
        if (direction) SetTimer(list, scroll_timer, 55, nullptr);
        else KillTimer(list, scroll_timer);
        gesture_.scroll_direction = direction;
    }
    if (target != gesture_.target) {
        gesture_.target = target;
        LVINSERTMARK mark{sizeof(mark), target > gesture_.source ? LVIM_AFTER : 0u,
                          target == gesture_.source ? -1 : target, 0};
        ListView_SetInsertMark(list, &mark);
    }
}

LRESULT CollageStudio::strip_message(HWND list, UINT message, WPARAM wp, LPARAM lp) {
    const POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    switch (message) {
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
        const int index = source_hit(list, point);
        if (index < 0) break;
        cancel_source_gesture();
        SetFocus(list);
        ListView_SetItemState(list, index, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        SetCapture(list);
        if (GetCapture() == list) { gesture_.source = index; gesture_.down = point; }
        return 0;
    }
    case WM_MOUSEMOVE:
        if (gesture_.source >= 0) {
            if (wp & MK_LBUTTON) drag_source_to(point);
            else cancel_source_gesture();
            return 0;
        }
        track_leave(list);
        show_source_actions(source_hit(list, point));
        break;
    case WM_MOUSELEAVE: {
        POINT cursor{};
        GetCursorPos(&cursor);
        const auto under = WindowFromPoint(cursor);
        if (under != card_edit_ && under != card_remove_) show_source_actions(-1);
        break;
    }
    case WM_LBUTTONUP:
        if (gesture_.source >= 0) {
            drag_source_to(point);
            const auto finished = gesture_;
            cancel_source_gesture();
            if (finished.dragging) move_source(finished.source, finished.target);
            else if (source_hit(list, point) == finished.source) inspect(true);
            return 0;
        }
        break;
    case WM_TIMER:
        if (wp == scroll_timer) {
            if (gesture_.scroll_direction) {
                ListView_Scroll(list, gesture_.scroll_direction * units(32), 0);
                drag_source_to(gesture_.last);
            }
            return 0;
        }
        break;
    case WM_CANCELMODE: case WM_CAPTURECHANGED: case WM_KILLFOCUS: case WM_RBUTTONDOWN:
        cancel_source_gesture();
        break;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE && gesture_.source >= 0) { cancel_source_gesture(); return 0; }
        break;
    case WM_ENABLE:
        if (!wp) { cancel_source_gesture(); show_source_actions(-1); }
        break;
    case WM_SIZE: case WM_HSCROLL: case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: case LVM_SCROLL: case LVM_ENSUREVISIBLE:
        show_source_actions(-1);
        break;
    case WM_NOTIFY:
        if (lp && !theme_.contrast) {
            const auto& hdr = *reinterpret_cast<const NMHDR*>(lp);
            if (hdr.code == NM_CUSTOMDRAW && (hdr.hwndFrom == card_edit_ || hdr.hwndFrom == card_remove_)) {
                const auto& draw = *reinterpret_cast<const NMCUSTOMDRAW*>(lp);
                if (draw.dwDrawStage == CDDS_PREPAINT &&
                    draw_themed_button_cd(draw, font_, theme_, dpi_, theme_.card_bg, hdr.hwndFrom == card_edit_, false,
                                          UiGlyph::None, &ui_painter_))
                    return CDRF_SKIPDEFAULT;
            }
        }
        break;
    case WM_COMMAND:
        if (HIWORD(wp) == BN_CLICKED && lp && card_index_ >= 0) {
            const auto button = reinterpret_cast<HWND>(lp);
            if (button != card_edit_ && button != card_remove_) break;
            ListView_SetItemState(list, card_index_, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            SetFocus(list);
            if (button == card_edit_) edit_source();
            else remove_source();
            return 0;
        }
        break;
    }
    return DefSubclassProc(list, message, wp, lp);
}

LRESULT CALLBACK CollageStudio::strip_dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR custom) {
    auto& self = *reinterpret_cast<CollageStudio*>(custom);
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, strip_dispatch, id);
    try { return self.strip_message(window, message, wp, lp); }
    catch (...) {
        self.cancel_source_gesture();
        self.status(L"素材操作未完成", L"Couldn't complete the source action");
        return 0;
    }
}

LRESULT CALLBACK CollageStudio::strip_button_dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    if (message == WM_MOUSEMOVE) track_leave(window);
    if (message == WM_MOUSELEAVE) SendMessageW(GetParent(window), WM_MOUSELEAVE, 0, 0);
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, strip_button_dispatch, id);
    return DefSubclassProc(window, message, wp, lp);
}

void CollageStudio::source_menu(POINT where) {
    if (annotator_ || dialog_open_ || applying_or_opening_editor() || closing_) return;
    const auto list = control(Sources);
    if (where.x != -1 || where.y != -1) {
        LVHITTESTINFO hit{where, 0, -1, 0, 0};
        ScreenToClient(list, &hit.pt);
        const int index = ListView_HitTest(list, &hit);
        if (index < 0) return;
        ListView_SetItemState(list, index, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    } else {
        RECT anchor{};
        const int index = ListView_GetNextItem(list, -1, LVNI_SELECTED);
        if (index < 0 || !ListView_GetItemRect(list, index, &anchor, LVIR_ICON)) return;
        where = {anchor.left, anchor.bottom};
        ClientToScreen(list, &where);
    }
    const int selected = ListView_GetNextItem(list, -1, LVNI_SELECTED);
    if (selected < 0 || static_cast<size_t>(selected) >= prepared_.size()) return;
    const auto menu = CreatePopupMenu();
    if (!menu) return;
    enum Action : UINT { Edit = 1, Rotate, Flip, Restore, InspectSource, RemoveSource };
    const auto add = [&](Action id, const wchar_t* zh, const wchar_t* en, bool enabled = true) {
        AppendMenuW(menu, MF_STRING | (enabled ? 0 : MF_GRAYED), id, preferences_.label(zh, en));
    };
    const bool editable = IsWindowEnabled(control(EditSource)) != FALSE;
    add(Edit, L"编辑或裁剪素材…", L"Edit or crop source…", editable);
    add(Rotate, L"顺时针旋转 90°", L"Rotate 90° clockwise", editable);
    add(Flip, L"水平翻转", L"Flip horizontally", editable);
    add(Restore, L"还原原图", L"Restore source", static_cast<bool>(prepared_[selected]->original));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    add(InspectSource, L"全尺寸预览\t空格", L"View full size\tSpace", editable);
    add(RemoveSource, L"移除素材\tDelete", L"Remove source\tDelete");
    const auto item = prepared_[selected];
    const auto action = track_themed_popup_menu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                                where.x, where.y, window_, preferences_.appearance, preferences_.surface_style);
    DestroyMenu(menu);
    // A native popup runs its own message loop. Loading files may have changed the list or selection.
    if (closing_ || selected >= static_cast<int>(prepared_.size()) || prepared_[selected] != item ||
        ListView_GetNextItem(list, -1, LVNI_SELECTED) != selected) return;
    switch (action) {
    case Edit: edit_source(); break;
    case Rotate: edit_source(Work::RotateSource); break;
    case Flip: edit_source(Work::FlipSource); break;
    case Restore: revert_source(); break;
    case InspectSource: inspect(true); break;
    case RemoveSource: remove_source(); break;
    }
}

} // namespace wsnip::win
