#include "win/recording_session.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"

#include <windowsx.h>

namespace wsnip::win {
namespace {
constexpr auto adjust_class = L"WSnip.RecordingArea";
constexpr UINT position_only = SWP_NOZORDER | SWP_NOACTIVATE;

Rect grip_box(Rect capture, Handle grip, int radius) {
    const auto p = handle_point(capture, grip);
    return {p.x - radius, p.y - radius, p.x + radius + 1, p.y + radius + 1};
}

bool set_frame_shape(HWND frame, Rect capture, int rim, int grip_radius) {
    const auto outline = capture.inflated(rim);
    const auto shape = CreateRectRgn(outline.left, outline.top, outline.right, outline.bottom);
    const auto piece = CreateRectRgn(capture.left, capture.top, capture.right, capture.bottom);
    bool ready = shape && piece && CombineRgn(shape, shape, piece, RGN_DIFF) != ERROR;
    if (grip_radius && ready) {
        for (const auto grip : handles) {
            const auto box = grip_box(capture, grip, grip_radius);
            if (!SetRectRgn(piece, box.left, box.top, box.right, box.bottom) || CombineRgn(shape, shape, piece, RGN_OR) == ERROR) {
                ready = false;
                break;
            }
        }
    }
    if (piece) DeleteObject(piece);
    if (ready && SetWindowRgn(frame, shape, TRUE)) return true; // Windows owns the region on success.
    if (shape) DeleteObject(shape);
    return false;
}

LPCWSTR grip_cursor(Handle grip) {
    switch (grip) {
    case Handle::NW: case Handle::SE: return IDC_SIZENWSE;
    case Handle::NE: case Handle::SW: return IDC_SIZENESW;
    case Handle::W: case Handle::E: return IDC_SIZEWE;
    case Handle::N: case Handle::S: return IDC_SIZENS;
    default: return IDC_SIZEALL;
    }
}
} // namespace

bool RecordingSession::protect_controls() {
    if (qa_capture_allowed()) return true;
    bool excluded = SetWindowDisplayAffinity(panel_, WDA_EXCLUDEFROMCAPTURE) != FALSE;
    for (const auto combo : {styles_[0], styles_[1]}) {
        // Each list in the live drawing toolbar is a separate top-level window.
        COMBOBOXINFO info{};
        info.cbSize = sizeof(info);
        if (!GetComboBoxInfo(combo, &info) || !SetWindowDisplayAffinity(info.hwndList, WDA_EXCLUDEFROMCAPTURE)) excluded = false;
    }
    return excluded;
}

void RecordingSession::paint_frame(HDC dc, const RECT& dirty) const {
    FillRect(dc, &dirty, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    if (!adjust_window_) return;
    const int pad = dip(7, dpi_);
    const auto capture = region_.offset(pad - region_.left, pad - region_.top);
    for (const auto grip : handles) {
        const auto box = native(grip_box(capture, grip, dip(4, dpi_)).inflated(-std::max(1, dip(1, dpi_))));
        FillRect(dc, &box, GetSysColorBrush(COLOR_HIGHLIGHTTEXT));
    }
}

bool RecordingSession::layout_region(Rect next, bool reshape) {
    const int rim = std::max(1, dip(2, dpi_));
    const int pad = adjust_window_ ? dip(7, dpi_) : rim;
    const auto outer = next.inflated(pad);
    auto bounds = recording_controls_bounds(next, source_work_, dpi_);
    if (bounds.empty()) return false;
    if (adjust_window_ && source_work_.height() >= dip(120, dpi_))
        bounds = recording_panel_bounds(next, source_work_, {bounds.width(), dip(120, dpi_)}, dip(9, dpi_));

    const bool resized = next.width() != region_.width() || next.height() != region_.height();
    if (resized || reshape) {
        const auto local = next.offset(-outer.left, -outer.top);
        if (!set_frame_shape(frame_, local, rim, adjust_window_ ? dip(4, dpi_) : 0)) return false;
    }
    if (!SetWindowPos(frame_, nullptr, outer.left, outer.top, outer.width(), outer.height(), position_only)) return false;
    if (adjust_window_ && !SetWindowPos(adjust_window_, nullptr, outer.left, outer.top, outer.width(), outer.height(), position_only)) return false;
    if (!position_panel(bounds)) return false;
    region_ = next;
    if (resized || reshape) InvalidateRect(frame_, nullptr, FALSE);
    if (stage_ == Stage::Adjust) tick();
    return true;
}

bool RecordingSession::position_panel(Rect bounds) {
    RECT current{};
    if (!GetWindowRect(panel_, &current)) return false;
    const auto previous = rect(current);
    if (bounds != previous) {
        if (!SetWindowPos(panel_, nullptr, bounds.left, bounds.top, bounds.width(), bounds.height(), position_only)) return false;
        if (bounds.height() != previous.height() || bounds.width() != previous.width()) {
            const auto corners = CreateRoundRectRgn(0, 0, bounds.width() + 1, bounds.height() + 1, dip(15, dpi_), dip(15, dpi_));
            if (!corners || !SetWindowRgn(panel_, corners, TRUE)) {
                if (corners) DeleteObject(corners);
                return false;
            }
        }
    }
    return true;
}

void RecordingSession::remove_adjust_window() {
    if (!adjust_window_) return;
    if (GetCapture() == adjust_window_) ReleaseCapture();
    drag_region_ = {};
    DestroyWindow(adjust_window_);
    adjust_window_ = nullptr;
}

void RecordingSession::toggle_adjustment() {
    if (!configuring() && stage_ != Stage::Countdown) return;
    KillTimer(panel_, update_timer);
    if (adjust_window_) {
        stage_ = Stage::Configure;
        remove_adjust_window();
        if (!layout_region(region_, true)) { close(E_FAIL); return; }
        refresh();
        focus_controls();
        return;
    }
    // Only the temporary tinted window receives input. The visible frame remains click-through.
    WNDCLASSW cls{};
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = adjust_class;
    cls.lpfnWndProc = dispatch;
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) { close(E_FAIL); return; }
    adjust_window_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, adjust_class,
        prefs_.label(L"录屏范围", L"Recording area"), WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, cls.hInstance, this);
    if (!adjust_window_ || !SetLayeredWindowAttributes(adjust_window_, 0, 26, LWA_ALPHA)) { close(E_FAIL); return; }
    stage_ = Stage::Adjust;
    controls_need_space_ = false;
    if (!layout_region(region_, true)) { close(E_FAIL); return; }
    for (const auto window : {adjust_window_, frame_, panel_}) {
        if (!SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW)) {
            close(E_FAIL);
            return;
        }
    }
    refresh();
    focus_controls();
}

bool RecordingSession::adjust_keys(MSG& msg) {
    if (msg.message != WM_KEYDOWN || GetKeyState(VK_CONTROL) < 0 || GetKeyState(VK_MENU) < 0) return false;
    if (msg.hwnd == buttons_[AdjustArea] && msg.wParam == VK_RETURN) {
        if (!(msg.lParam & (1L << 30))) toggle_adjustment();
        return true;
    }
    if (msg.hwnd != buttons_[StartPause]) return false;
    if (msg.wParam == VK_RETURN && (configuring() || stage_ == Stage::Countdown)) {
        if (!(msg.lParam & (1L << 30))) primary_action();
        return true;
    }
    if (stage_ != Stage::Adjust) return false;
    Point delta{};
    switch (msg.wParam) {
    case VK_LEFT: delta.x = -1; break;
    case VK_RIGHT: delta.x = 1; break;
    case VK_UP: delta.y = -1; break;
    case VK_DOWN: delta.y = 1; break;
    default: return false;
    }
    const auto grip = GetKeyState(VK_SHIFT) < 0 ? Handle::SE : Handle::None;
    const auto next = adjust_recording_region(region_, grip, delta, source_monitor_, dip(48, dpi_));
    if (next != region_ && !layout_region(next, false)) close(E_FAIL);
    return true;
}

LRESULT RecordingSession::adjust_message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_NCHITTEST: {
        const Point p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        return region_.contains(p) || hit_handle(region_, p, dip(7, dpi_)) != Handle::None ? HTCLIENT : HTTRANSPARENT;
    }
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, grip_cursor(drag_region_.empty() ? hit_handle(region_, screen_cursor(), dip(7, dpi_)) : drag_grip_)));
        return TRUE;
    case WM_LBUTTONDOWN:
        if (stage_ == Stage::Adjust) {
            focus_controls();
            drag_origin_ = screen_cursor();
            drag_grip_ = hit_handle(region_, drag_origin_, dip(7, dpi_));
            drag_region_ = region_;
            SetCapture(hwnd);
        }
        return 0;
    case WM_MOUSEMOVE: case WM_LBUTTONUP:
        if (!drag_region_.empty() && GetCapture() == hwnd) {
            const auto p = screen_cursor();
            const auto next = adjust_recording_region(drag_region_, drag_grip_, {p.x - drag_origin_.x, p.y - drag_origin_.y},
                                                      source_monitor_, dip(48, dpi_));
            if (msg == WM_LBUTTONUP) ReleaseCapture();
            if (next != region_ && !layout_region(next, false)) close(E_FAIL);
        }
        return 0;
    case WM_CANCELMODE: if (GetCapture() == hwnd) ReleaseCapture(); return 0;
    case WM_CAPTURECHANGED: drag_region_ = {}; return 0;
    case WM_ERASEBKGND: return TRUE;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(hwnd, &paint);
        FillRect(dc, &paint.rcPaint, GetSysColorBrush(COLOR_HIGHLIGHT));
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_CLOSE: case WM_DISPLAYCHANGE: cancel(); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace wsnip::win
