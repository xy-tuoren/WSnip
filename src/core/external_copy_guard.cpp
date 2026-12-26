#include "core/external_copy_guard.hpp"

namespace wsnip {

void ExternalCopyGuard::reset() {
    selected_at_ms_ = 0;
    has_selection_ = false;
    is_selecting_ = false;
    ctrl_pressed_at_ms_ = 0;
    ctrl_down_ = false;
    hardware_ctrl_held_ = false;
}

void ExternalCopyGuard::on_mouse_down(bool multi_click, bool ctrl_down) {
    is_selecting_ = multi_click;
    if (!ctrl_down) {
        hardware_ctrl_held_ = false;
        ctrl_down_ = false;
    }
}

void ExternalCopyGuard::on_mouse_drag(uint64_t now_ms, bool ctrl_down) {
    is_selecting_ = true;
    selected_at_ms_ = now_ms;
    has_selection_ = true;
    if (!ctrl_down) {
        hardware_ctrl_held_ = false;
        ctrl_down_ = false;
    }
}

void ExternalCopyGuard::on_mouse_up(uint64_t now_ms, bool ctrl_down) {
    if (is_selecting_) {
        selected_at_ms_ = now_ms;
        has_selection_ = true;
    }
    is_selecting_ = false;
    if (!ctrl_down) {
        hardware_ctrl_held_ = false;
        ctrl_down_ = false;
    }
}

void ExternalCopyGuard::on_ctrl_change(bool ctrl_down, bool is_hardware_ctrl_key, uint64_t now_ms) {
    if (!ctrl_down) {
        ctrl_down_ = false;
        if (is_hardware_ctrl_key) hardware_ctrl_held_ = false;
        return;
    }
    if (!ctrl_down_) {
        ctrl_down_ = true;
        ctrl_pressed_at_ms_ = now_ms;
    }
    if (is_hardware_ctrl_key) {
        hardware_ctrl_held_ = true;
    }
}

void ExternalCopyGuard::on_non_ctrl_key(bool ctrl_down) {
    if (!ctrl_down) {
        hardware_ctrl_held_ = false;
        ctrl_down_ = false;
    }
}

void ExternalCopyGuard::release_hardware_ctrl() {
    hardware_ctrl_held_ = false;
}

bool ExternalCopyGuard::should_ignore_copy(uint64_t now_ms, bool injected) const {
    if (!injected || hardware_ctrl_held_ || !has_selection_) return false;
    if (now_ms < selected_at_ms_ || (now_ms - selected_at_ms_) >= watch_window_ms) return false;
    if (!ctrl_down_) return true;
    const bool pressed_before_selection = ctrl_pressed_at_ms_ < selected_at_ms_;
    const bool rapid_chord = now_ms >= ctrl_pressed_at_ms_ && (now_ms - ctrl_pressed_at_ms_) < chord_window_ms;
    return pressed_before_selection || rapid_chord;
}

} // namespace wsnip
