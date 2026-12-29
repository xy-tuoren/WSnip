#include "win/settings.hpp"
#include "win/screen.hpp"
#include "win/settings_control_ids.hpp"

namespace wsnip::win {
namespace {
constexpr auto help_class = L"WSnip.SelectionHelp";
constexpr UINT help_format = DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL;
}

bool Settings::hide_selection_help() {
    if (!header_.help_window) return false;
    DestroyWindow(header_.help_window);
    return true;
}

void Settings::show_selection_help(bool clicked) {
    const auto button = GetDlgItem(hwnd_, SelectionHelpId);
    if (!button || !prefs_.selection_bubble || !(GetWindowLongPtrW(button, GWL_STYLE) & WS_VISIBLE)) return;
    if (clicked && header_.help_tracking) {
        TRACKMOUSEEVENT stop{sizeof(stop), TME_CANCEL | TME_HOVER, button, 0};
        TrackMouseEvent(&stop);
    }
    if (header_.help_window) {
        if (clicked && header_.help_pinned) hide_selection_help();
        else if (clicked) header_.help_pinned = true;
        return;
    }
    RECT anchor{};
    if (!GetWindowRect(button, &anchor)) return;
    const Point center{(anchor.left + anchor.right) / 2, (anchor.top + anchor.bottom) / 2};
    const auto work = work_area(center);
    const int pad = units(12), gap = units(6);
    const int width = std::min(units(324), work.width() - gap * 2);
    if (width <= pad * 2) return;
    RECT box{0, 0, width - pad * 2, 0};
    const auto dc = GetDC(button);
    if (!dc) return;
    const auto saved = SelectObject(dc, font_);
    const int text_height = DrawTextW(dc, header_.selection_help.c_str(), -1, &box, help_format | DT_CALCRECT);
    SelectObject(dc, saved);
    ReleaseDC(button, dc);
    const int height = text_height + pad * 2;
    if (!text_height || height > work.height()) return;
    const int left = std::clamp(center.x - width / 2, work.left + gap, work.right - gap - width);
    const int below = anchor.bottom + gap;
    const int top = std::clamp(below + height <= work.bottom ? below : int(anchor.top) - height - gap,
                               work.top, work.bottom - height);

    WNDCLASSW type{};
    type.hInstance = GetModuleHandleW(nullptr);
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.lpfnWndProc = selection_help_message;
    type.lpszClassName = help_class;
    if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
    header_.help_window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, help_class,
        header_.selection_help.c_str(), WS_POPUP, left, top, width, height, hwnd_, nullptr, type.hInstance, this);
    if (!header_.help_window) return;
    header_.help_pinned = clicked;
    apply_window_chrome(header_.help_window, prefs_.appearance, prefs_.surface_style, SurfaceRole::FloatingPanel, true);
    ShowWindow(header_.help_window, SW_SHOWNOACTIVATE);
}

LRESULT CALLBACK Settings::selection_help_message(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE)
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    auto* owner = reinterpret_cast<Settings*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!owner) return DefWindowProcW(window, msg, wp, lp);
    switch (msg) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
        owner->hide_selection_help();
        return 0;
    case WM_NCDESTROY:
        owner->header_.help_window = nullptr;
        owner->header_.help_pinned = false;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        break;
    case WM_ERASEBKGND: return 1;
    case WM_PRINTCLIENT: case WM_PAINT: {
        PAINTSTRUCT state{};
        const auto dc = msg == WM_PAINT ? BeginPaint(window, &state) : reinterpret_cast<HDC>(wp);
        const auto& theme = owner->colors_;
        RECT area{};
        GetClientRect(window, &area);
        const auto saved = SaveDC(dc);
        auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
        SetDCBrushColor(dc, theme.contrast ? GetSysColor(COLOR_WINDOW) : to_colorref(theme.card_bg));
        FillRect(dc, &area, brush);
        SetDCBrushColor(dc, theme.contrast ? GetSysColor(COLOR_WINDOWTEXT) : to_colorref(theme.border_strong));
        FrameRect(dc, &area, brush);
        SelectObject(dc, owner->font_);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, theme.contrast ? GetSysColor(COLOR_WINDOWTEXT) : to_colorref(theme.ink_primary));
        InflateRect(&area, -owner->units(12), -owner->units(12));
        DrawTextW(dc, owner->header_.selection_help.c_str(), -1, &area, help_format);
        RestoreDC(dc, saved);
        if (msg == WM_PAINT) EndPaint(window, &state);
        return 0;
    }
    }
    return DefWindowProcW(window, msg, wp, lp);
}

} // namespace wsnip::win
