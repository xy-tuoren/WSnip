#include "win/pin.hpp"
#include "win/pin_layout.hpp"
#include "win/selection_view.hpp"

#include <utility>

namespace wsnip::win {
namespace {
constexpr auto class_name = L"WSnip.Pin";

Rect size_from_anchor(Rect original, int w, int h, Point anchor, Handle grip) {
    int left = anchor.x - w / 2;
    int top = anchor.y - h / 2;
    if (grip == Handle::NW || grip == Handle::W || grip == Handle::SW) left = original.right - w;
    else if (grip == Handle::NE || grip == Handle::E || grip == Handle::SE) left = original.left;
    if (grip == Handle::NW || grip == Handle::N || grip == Handle::NE) top = original.bottom - h;
    else if (grip == Handle::SW || grip == Handle::S || grip == Handle::SE) top = original.top;
    return {left, top, left + w, top + h};
}

struct Snap {
    HWND active;
    Rect proposal;
    int threshold;
    Point offset{};

    void against(Rect other, bool inside) {
        const auto consider = [&](int delta, int& best) {
            if (std::abs(delta) <= threshold && std::abs(delta) < std::abs(best)) best = delta;
        };
        const bool overlaps_y = proposal.top < other.bottom && proposal.bottom > other.top;
        const bool overlaps_x = proposal.left < other.right && proposal.right > other.left;
        if (overlaps_y || inside) {
            consider(other.left - proposal.left, offset.x);
            consider(other.right - proposal.right, offset.x);
            if (!inside) {
                consider(other.right - proposal.left, offset.x);
                consider(other.left - proposal.right, offset.x);
            }
        }
        if (overlaps_x || inside) {
            consider(other.top - proposal.top, offset.y);
            consider(other.bottom - proposal.bottom, offset.y);
            if (!inside) {
                consider(other.bottom - proposal.top, offset.y);
                consider(other.top - proposal.bottom, offset.y);
            }
        }
    }
};

BOOL CALLBACK snap_pins(HWND hwnd, LPARAM value) {
    auto& snap = *reinterpret_cast<Snap*>(value);
    if (snap.active == hwnd || !IsWindowVisible(hwnd)) return TRUE;
    wchar_t name[32]{};
    if (!GetClassNameW(hwnd, name, static_cast<int>(std::size(name))) || wcscmp(name, class_name)) return TRUE;
    DWORD pid{};
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId()) return TRUE;
    RECT frame{};
    if (GetWindowRect(hwnd, &frame)) snap.against(rect(frame), false);
    return TRUE;
}
} // namespace

Point Pin::view_size_at_dpi(int dpi) const {
    const auto size = pin_original_size(view_reference_size_, source_dpi_ > 0 ? view_reference_dpi_ : 0, dpi);
    if (static_cast<uint64_t>(size.x) * size.y > Image::max_pixels) return view_reference_size_;
    return size;
}

void Pin::remember_view_size(bool explicit_size) {
    const auto frame = capture_bounds();
    if (frame.empty()) return;
    const Point size{frame.width(), frame.height()};
    // Keep the exact last user-chosen size. Repeated moves must not compound rounding.
    if (!explicit_size && size == view_size_at_dpi(display_dpi_)) return;
    view_reference_size_ = size;
    view_reference_dpi_ = display_dpi_;
}

bool Pin::set_view_frame(Rect frame) {
    if (frame.empty() || static_cast<uint64_t>(frame.width()) * frame.height() > Image::max_pixels) return false;
    const bool previous = std::exchange(setting_view_frame_, true);
    const bool applied = SetWindowPos(hwnd_, nullptr, frame.left, frame.top, frame.width(), frame.height(),
                                     SWP_NOZORDER | SWP_NOACTIVATE) != FALSE;
    setting_view_frame_ = previous;
    if (applied) remember_view_size(true);
    return applied;
}

void Pin::change_display_dpi(int dpi, Rect suggested) {
    if (dpi < 1 || dpi == display_dpi_) return;
    display_dpi_ = dpi;
    if (setting_view_frame_) return; // The pending SetWindowPos also lays out the chrome.
    const auto size = view_size_at_dpi(dpi);
    if (size.x > 0 && size.y > 0 && !suggested.empty()) {
        Rect frame{suggested.left, suggested.top, suggested.left + size.x, suggested.top + size.y};
        const bool moving = dragging_from_tools_ || (drag_ == Drag::Move && grip_ == Handle::None);
        // A DPI change can be sent synchronously by drag_to. Keep the same
        // physical point for both halves of that move.
        const auto cursor = drag_point_;
        bool reset_anchor = false;
        if (moving) {
            const auto anchored = move_pin_at(start_, anchor_, cursor, size);
            const auto preferred = native(anchored), target = native(suggested);
            // At a display seam the pointer-anchored rectangle can return to the old
            // monitor. Use the system's placement in that case to finish the DPI change.
            if (!anchored.empty() && MonitorFromRect(&preferred, MONITOR_DEFAULTTONEAREST) ==
                                     MonitorFromRect(&target, MONITOR_DEFAULTTONEAREST)) frame = anchored;
            else reset_anchor = true;
        }
        if (frame != capture_bounds()) {
            SetWindowPos(hwnd_, nullptr, frame.left, frame.top, frame.width(), frame.height(), SWP_NOZORDER | SWP_NOACTIVATE);
        }
        if (reset_anchor) {
            start_ = capture_bounds();
            anchor_ = cursor;
        }
    }
    if (toolbar_) place_tools();
    update_glow();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void Pin::size_view(bool fit) {
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &monitor)) return;
    const int dpi = display_dpi_;
    const auto original = pin_original_size({image_->width(), image_->height()}, source_dpi_, dpi);
    const auto frame = fit ? fitted_pin_frame(original, rect(monitor.rcWork), dpi) :
                            resize_pin_at(capture_bounds(), original, screen_cursor());
    if (frame.empty()) return;
    if (!set_view_frame(frame)) {
        notify_failure(L"无法显示此大小的贴图。", L"Couldn't display the pin at this size.");
        return;
    }
    if (!fit) set_opacity(255);
}

void Pin::zoom(int delta, Point location) {
    if (!delta) return;
    if (GetKeyState(VK_CONTROL) & 0x8000) {
        set_opacity(std::clamp(opacity_ + (delta > 0 ? 18 : -18), 32, 255));
        return;
    }
    if (GetKeyState(VK_MENU) & 0x8000) {
        const int step = std::max(1, MulDiv(std::abs(delta), 8, WHEEL_DELTA));
        set_glow_percent(glow_percent_ + (delta > 0 ? step : -step));
        return;
    }
    const auto frame = capture_bounds();
    const double old_width = frame.width();
    const double old_height = frame.height();
    if (old_width <= 0 || old_height <= 0) return;
    const auto factor = std::pow(1.15, delta / static_cast<double>(WHEEL_DELTA));
    const auto limit = desktop_bounds();
    const auto width = std::clamp(old_width * factor, 18.0,
                                  static_cast<double>(std::max(18, limit.width() * 2)));
    const auto height = std::clamp(width * image_->height() / image_->width(), 1.0,
                                  static_cast<double>(std::max(1, limit.height() * 2)));
    const int h = static_cast<int>(std::lround(height));
    const int w = static_cast<int>(std::lround(height * image_->width() / image_->height()));
    const int x = location.x - MulDiv(location.x - frame.left, w, frame.width());
    const int y = location.y - MulDiv(location.y - frame.top, h, frame.height());
    set_view_frame({x, y, x + w, y + h});
}

void Pin::begin_move_or_resize() {
    drag_point_ = anchor_;
    clear_text_selection();
    drag_ = Drag::Move;
    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SetCapture(hwnd_);
    if (GetCapture() != hwnd_) drag_ = Drag::None;
}

void Pin::drag_to(Point cursor) {
    drag_point_ = cursor;
    if (grip_ == Handle::None) {
        const auto view = capture_bounds();
        auto frame = move_pin_at(start_, anchor_, cursor, {view.width(), view.height()});
        if (frame.empty()) return;
        if (!(GetKeyState(VK_MENU) & 0x8000)) {
            const int threshold = dip(8, monitor_dpi(cursor));
            Snap snap{hwnd_, frame, threshold, {threshold + 1, threshold + 1}};
            snap.against(work_area(cursor), true);
            EnumWindows(snap_pins, reinterpret_cast<LPARAM>(&snap));
            frame = frame.offset(std::abs(snap.offset.x) <= threshold ? snap.offset.x : 0,
                                 std::abs(snap.offset.y) <= threshold ? snap.offset.y : 0);
        }
        SetWindowPos(hwnd_, nullptr, frame.left, frame.top, 0, 0, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOSIZE);
        return;
    }
    const Point delta{cursor.x - anchor_.x, cursor.y - anchor_.y};
    const auto edge = handle_point(start_, grip_);
    const auto end = resize(start_, grip_, {edge.x + delta.x, edge.y + delta.y}, desktop_bounds().inflated(2048));
    const auto width_scale = static_cast<double>(std::max(1, end.width())) /
                             std::max(1, start_.width());
    const auto height_scale = static_cast<double>(std::max(1, end.height())) /
                              std::max(1, start_.height());
    const auto factor = grip_ == Handle::N || grip_ == Handle::S ? height_scale :
        grip_ == Handle::E || grip_ == Handle::W ? width_scale :
        std::abs(width_scale - 1) > std::abs(height_scale - 1) ? width_scale : height_scale;
    const auto scale = std::max(18.0 / image_->width(), factor * (start_.width()) / image_->width());
    const int w = std::max(1, static_cast<int>(std::lround(image_->width() * scale)));
    const int h = std::max(1, static_cast<int>(std::lround(image_->height() * scale)));
    set_view_frame(size_from_anchor(start_, w, h, handle_point(start_, Handle::None), grip_));
}

bool Pin::nudge(Point delta) {
    if (closed_ || passthrough_ || drag_ != Drag::None || (!delta.x && !delta.y)) return false;
    const auto current = capture_bounds();
    if (current.empty()) return false;
    const auto next = nudged_pin_frame(current, delta, desktop_work_area(), dip(48, display_dpi_));
    if (next.empty() || (next.left == current.left && next.top == current.top)) return false;
    return SetWindowPos(hwnd_, nullptr, next.left, next.top, 0, 0,
                        SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOSIZE) != FALSE;
}

} // namespace wsnip::win
