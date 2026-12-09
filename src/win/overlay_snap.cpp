#include "win/overlay.hpp"

namespace wsnip::win {

Rect Overlay::window_at(Point point) const {
    for (const auto& candidate : windows_) {
        if (candidate.bounds.contains(point)) return candidate.bounds;
    }
    return intersect(frozen_->bounds(), local(monitor_bounds(global(point))));
}

Rect Overlay::snap_at(Point point, bool verify) {
    if (!frozen_->bounds().contains(point)) return {};
    if (snap_layer_ == SnapLayer::Desktop) return frozen_->bounds();
    if (snap_layer_ == SnapLayer::Display) return intersect(frozen_->bounds(), local(monitor_bounds(global(point))));
    if (snap_layer_ == SnapLayer::Window) return window_at(point);

    for (const auto& window : windows_) {
        const auto scope = snap_native_control(window, point);
        if (scope.empty()) continue;
        if (snap_probe_ && snap_probe_->point == point)
            return snap_trail_.resolve(scope, point, snap_probe_->match);
        if (verify) {
            stop_snap_timer();
            const auto match = visual_snap_rect(*frozen_, scope, point, monitor_dpi(global(point)));
            snap_probe_ = SnapProbeResult{point, match};
            return snap_trail_.resolve(scope, point, match);
        }
        if (!snap_timer_pending_) {
            // Coalesce pointer messages into one probe at the current position.
            snap_timer_pending_ = SetTimer(hwnd_, visual_snap_timer, 32, nullptr) != 0;
        }
        return snap_trail_.resolve(scope, point);
    }
    reset_snap();
    return window_at(point);
}

void Overlay::stop_snap_timer() {
    if (!snap_timer_pending_) return;
    if (hwnd_) KillTimer(hwnd_, visual_snap_timer);
    snap_timer_pending_ = false;
}

void Overlay::reset_snap() {
    stop_snap_timer();
    snap_probe_.reset();
    snap_trail_.reset();
}

const wchar_t* Overlay::snap_layer_label() const {
    switch (snap_layer_) {
    case SnapLayer::Control: return prefs_.label(L"区域", L"Region");
    case SnapLayer::Window: return prefs_.label(L"窗口", L"Window");
    case SnapLayer::Display: return prefs_.label(L"屏幕", L"Display");
    case SnapLayer::Desktop: return prefs_.label(L"桌面", L"Desktop");
    case SnapLayer::Count: break;
    }
    return L"";
}

void Overlay::cycle_snap_layer(bool previous, Point point) {
    if (drag_ != Drag::None) return;
    constexpr int count = static_cast<int>(SnapLayer::Count);
    const int next = (static_cast<int>(snap_layer_) + (previous ? count - 1 : 1)) % count;
    snap_layer_ = static_cast<SnapLayer>(next);
    reset_snap();
    cursor_ = point;
    update_snap(point);
    // The geometry can be identical for two layers, but the badge still changes.
    invalidate(selection_label_bounds(tentative_, available_, dpi(), true));
    announce_description();
}

void Overlay::update_snap(Point point, bool verify) {
    const bool snapping = auto_snap_ && selection_.empty() && drag_ == Drag::None;
    const auto next = snapping ? snap_at(point, verify) : Rect{};
    if (next == tentative_) return;
    const auto before = unite(tentative_, selection_label_bounds(tentative_, available_, dpi(), true));
    tentative_ = next;
    refresh_layout();
    invalidate(unite(before, unite(next, selection_label_bounds(next, available_, dpi(), true))));
}

} // namespace wsnip::win
