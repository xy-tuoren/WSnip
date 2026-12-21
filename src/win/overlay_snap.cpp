#include "win/overlay.hpp"

#include <cmath>

namespace wsnip::win {

const WindowCandidate* Overlay::candidate_at(Point point) const {
    for (const auto& candidate : windows_) {
        if (candidate.bounds.contains(point)) return &candidate;
    }
    return nullptr;
}

Rect Overlay::window_at(Point point) const {
    if (const auto* candidate = candidate_at(point)) return candidate->bounds;
    return intersect(frozen_->bounds(), local(monitor_bounds(global(point))));
}

Rect Overlay::snap_at(Point point, bool verify) {
    if (!frozen_->bounds().contains(point)) return {};
    if (snap_mode_ == AutoSnapMode::WindowsOnly && snap_layer_ == SnapLayer::Window) {
        if (const auto* candidate = candidate_at(point)) return candidate->bounds;
        return {};
    }
    if (snap_layer_ == SnapLayer::Desktop) return frozen_->bounds();
    if (snap_layer_ == SnapLayer::Display) return intersect(frozen_->bounds(), local(monitor_bounds(global(point))));
    if (snap_layer_ == SnapLayer::Window) return window_at(point);

    for (const auto& window : windows_) {
        const auto scope = snap_native_control(window, point);
        if (scope.empty()) continue;
        if (verify && (!snap_probe_ || snap_probe_->point != point)) {
            stop_snap_timer();
            const auto match = visual_snap_rect(*frozen_, scope, point, monitor_dpi(global(point)));
            snap_probe_ = SnapProbeResult{point, match};
        } else if (!verify && !snap_timer_pending_ && (!snap_probe_ || snap_probe_->point != point)) {
            // Coalesce pointer messages into one probe at the current position.
            snap_timer_pending_ = SetTimer(hwnd_, visual_snap_timer, 32, nullptr) != 0;
        }
        const auto match = snap_probe_ && snap_probe_->point == point ? snap_probe_->match : Rect{};
        auto result = snap_trail_.resolve(scope, point, match);
        const auto screen_point = global(point);
        const auto screen_scope = scope.offset(screen_.left, screen_.top);
        const ControlProbeRequest request{window.window, screen_scope, screen_point};
        if (control_reply_ && control_reply_->request.source == request.source &&
            control_reply_->request.scope == request.scope && control_reply_->bounds.contains(screen_point)) {
            result = snap_trail_.resolve(scope, point, local(control_reply_->bounds));
        } else if (!verify && selection_.empty()) {
            schedule_control_dwell(request);
        }
        return result;
    }
    reset_snap();
    return window_at(point);
}

void Overlay::stop_snap_timer() {
    if (!snap_timer_pending_) return;
    if (hwnd_) KillTimer(hwnd_, visual_snap_timer);
    snap_timer_pending_ = false;
}

void Overlay::stop_snap_glide() {
    if (snap_glide_active_ && hwnd_) KillTimer(hwnd_, snap_glide_timer);
    snap_glide_active_ = false;
    snap_glide_last_qpc_ = 0;
}

bool Overlay::reduce_motion_enabled() const {
    if (palette_.contrast) return true;
    BOOL animations = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0)) {
        return animations == FALSE;
    }
    return false;
}

Rect Overlay::snap_display_rect() const {
    if (snap_glide_active_ && !snap_spring_.rect.empty()) return snap_spring_.rect.to_rect();
    return tentative_;
}

void Overlay::advance_snap_glide() {
    if (!snap_glide_active_ || ended_ || !selection_.empty() || tentative_.empty()) {
        stop_snap_glide();
        return;
    }
    LARGE_INTEGER now_qpc{};
    QueryPerformanceCounter(&now_qpc);
    if (snap_qpc_inv_freq_ <= 0.0) {
        LARGE_INTEGER freq{};
        if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) snap_qpc_inv_freq_ = 1.0 / static_cast<double>(freq.QuadPart);
    }
    const double dt = (snap_glide_last_qpc_ && now_qpc.QuadPart > snap_glide_last_qpc_ && snap_qpc_inv_freq_ > 0.0)
        ? static_cast<double>(now_qpc.QuadPart - snap_glide_last_qpc_) * snap_qpc_inv_freq_
        : (1.0 / 120.0);
    snap_glide_last_qpc_ = now_qpc.QuadPart;

    const Rect before_rect = snap_spring_.rect.to_rect();
    const Rect before = unite(before_rect, selection_label_bounds(before_rect, available_, dpi(), true));
    const bool still_gliding = snap_spring_.step(tentative_, dt, snap_glide_omega_);
    const Rect after_rect = still_gliding ? snap_spring_.rect.to_rect() : tentative_;
    const Rect after = unite(after_rect, selection_label_bounds(after_rect, available_, dpi(), true));
    if (!still_gliding) stop_snap_glide();
    invalidate(unite(before, after));
}

void Overlay::reset_snap() {
    stop_snap_timer();
    stop_snap_glide();
    stop_control_dwell();
    control_probe_.cancel();
    control_reply_.reset();
    snap_probe_.reset();
    snap_trail_.reset();
    snap_spring_.reset(Rect{});
}

void Overlay::stop_control_dwell() {
    if (control_dwell_ && hwnd_) KillTimer(hwnd_, control_dwell_timer);
    control_dwell_.reset();
    control_due_ = 0;
}

void Overlay::schedule_control_dwell(const ControlProbeRequest& request) {
    constexpr UINT dwell_ms = 135;
    if (control_probe_.busy() || control_dwell_ == request) return;
    if (control_reply_ && control_reply_->request == request) {
        stop_control_dwell();
        return;
    }
    if (SetTimer(hwnd_, control_dwell_timer, dwell_ms, nullptr)) {
        control_dwell_ = request;
        control_due_ = GetTickCount64() + dwell_ms;
    }
}

void Overlay::start_control_probe() {
    if (!control_dwell_ || GetTickCount64() < control_due_) return;
    const auto request = *control_dwell_;
    stop_control_dwell();
    if (ended_ || snap_mode_ != AutoSnapMode::WindowsAndControls || snap_layer_ != SnapLayer::Control || drag_ != Drag::None ||
        !selection_.empty() || request.point != global(cursor_)) return;

    DWORD process{};
    GetWindowThreadProcessId(request.source, &process);
    if (!process || process == GetCurrentProcessId()) return;
    control_probe_.start(request, hwnd_, control_probe_done);
}

void Overlay::complete_control_probe(WPARAM serial) {
    auto reply = control_probe_.take(serial);
    if (!reply || ended_ || snap_mode_ != AutoSnapMode::WindowsAndControls || snap_layer_ != SnapLayer::Control ||
        !selection_.empty() || drag_ != Drag::None) return;
    control_reply_ = std::move(reply);
    update_snap(cursor_);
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
    int next = (static_cast<int>(snap_layer_) + (previous ? count - 1 : 1)) % count;
    if (snap_mode_ == AutoSnapMode::WindowsOnly && static_cast<SnapLayer>(next) == SnapLayer::Control) {
        next = (next + (previous ? count - 1 : 1)) % count;
    }
    snap_layer_ = static_cast<SnapLayer>(next);
    const Rect prev_visual = snap_display_rect();
    reset_snap();
    if (!prev_visual.empty()) snap_spring_.reset(prev_visual);
    cursor_ = point;
    update_snap(point, false, true);
    // The badge and top hint can change even when the geometry stays the same.
    InvalidateRect(hwnd_, nullptr, FALSE);
    announce_description();
}

void Overlay::update_snap(Point point, bool verify, bool tier_change) {
    LARGE_INTEGER now_qpc{};
    QueryPerformanceCounter(&now_qpc);
    if (snap_qpc_inv_freq_ <= 0.0) {
        LARGE_INTEGER freq{};
        if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) snap_qpc_inv_freq_ = 1.0 / static_cast<double>(freq.QuadPart);
    }
    const double inv_scale = 96.0 / static_cast<double>(std::max(96, dpi()));
    double pointer_speed_dip = 0.0;
    if (snap_last_move_qpc_ && now_qpc.QuadPart > snap_last_move_qpc_ && snap_qpc_inv_freq_ > 0.0) {
        const double dx = static_cast<double>(point.x - snap_last_cursor_.x) * inv_scale;
        const double dy = static_cast<double>(point.y - snap_last_cursor_.y) * inv_scale;
        const double dt = static_cast<double>(now_qpc.QuadPart - snap_last_move_qpc_) * snap_qpc_inv_freq_;
        if (dt > 0.001) pointer_speed_dip = std::hypot(dx, dy) / dt;
    }
    snap_last_cursor_ = point;
    snap_last_move_qpc_ = now_qpc.QuadPart;

    const bool snapping = auto_snap_active() && selection_.empty() && drag_ == Drag::None;
    const auto next = snapping ? snap_at(point, verify) : Rect{};
    if (next == tentative_) return;
    const Rect from_rect = snap_display_rect();
    const auto before = unite(from_rect, selection_label_bounds(from_rect, available_, dpi(), true));
    tentative_ = next;
    refresh_layout();
    if (relative_position_) refresh_inspection(true);

    const auto to_dip = [inv_scale](Rect r) -> RectF {
        return RectF{r.left * inv_scale, r.top * inv_scale, r.right * inv_scale, r.bottom * inv_scale};
    };
    const auto kind = tier_change ? SnapGlideKind::TierChange : SnapGlideKind::Hover;
    const auto glide = snap_glide_duration(to_dip(from_rect), to_dip(next),
                                           kind, reduce_motion_enabled(), pointer_speed_dip);
    if (glide.has_value() && hwnd_) {
        if (snap_spring_.rect.empty()) snap_spring_.reset(from_rect);
        snap_glide_omega_ = tier_change ? 40.0 : 52.0;
        snap_glide_last_qpc_ = now_qpc.QuadPart;
        if (!snap_glide_active_) {
            snap_glide_active_ = SetTimer(hwnd_, snap_glide_timer, 8, nullptr) != 0;
        }
        if (!snap_glide_active_) snap_spring_.reset(next);
    } else {
        stop_snap_glide();
        snap_spring_.reset(next);
    }

    const Rect current_rect = snap_display_rect();
    invalidate(unite(before, unite(current_rect, selection_label_bounds(current_rect, available_, dpi(), true))));
}

} // namespace wsnip::win
