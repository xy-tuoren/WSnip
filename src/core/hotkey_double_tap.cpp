#include "core/hotkey_double_tap.hpp"

namespace wsnip {

void HotKeyDoubleTapDetector::cancel_pending() {
    pressed_modifier_.reset();
    first_modifier_tap_.reset();
    pending_chord_.reset();
}

void HotKeyDoubleTapDetector::cancel_modifier_only() {
    pressed_modifier_.reset();
    first_modifier_tap_.reset();
}

DoubleTapModifierResult HotKeyDoubleTapDetector::feed_modifier_event(
    uint32_t physical_vk, bool key_down, uint32_t active_modifiers, uint64_t now_ms) {
    const uint32_t mod = DoubleTapCombo::single_modifier_mask_for_vk(physical_vk);
    if (mod == 0u) {
        cancel_modifier_only();
        return {};
    }

    if (key_down) {
        if (active_modifiers == mod) {
            // OS auto-repeat while holding the same physical modifier key: keep original down_ms.
            if (pressed_modifier_ && pressed_modifier_->physical_vk == physical_vk && pressed_modifier_->mod == mod) {
                return {};
            }
            if (pressed_modifier_) {
                cancel_modifier_only();
                return {};
            }
            pressed_modifier_ = PressedModifier{physical_vk, mod, now_ms};
            return {};
        }
        // Multiple modifiers held simultaneously invalidates clean single-modifier tap.
        cancel_modifier_only();
        return {};
    }

    // Key up: must return to clean zero-modifier state matching the pressed key.
    if (active_modifiers == 0u) {
        if (!pressed_modifier_ || pressed_modifier_->physical_vk != physical_vk || pressed_modifier_->mod != mod) {
            cancel_modifier_only();
            return {};
        }
        const auto down = *pressed_modifier_;
        pressed_modifier_.reset();
        if (now_ms < down.down_ms || (now_ms - down.down_ms) > max_modifier_hold_ms) {
            first_modifier_tap_.reset();
            return {};
        }
        if (first_modifier_tap_ &&
            first_modifier_tap_->physical_vk == physical_vk &&
            first_modifier_tap_->mod == mod &&
            now_ms >= first_modifier_tap_->up_ms &&
            (now_ms - first_modifier_tap_->up_ms) <= max_tap_interval_ms) {
            first_modifier_tap_.reset();
            const auto combo = DoubleTapCombo::modifier_double_tap(mod);
            if (combo) {
                return {DoubleTapModifierResult::Kind::DoubleTapped, mod, *combo};
            }
            return {};
        }
        first_modifier_tap_ = CompletedModifierTap{physical_vk, mod, now_ms};
        return {DoubleTapModifierResult::Kind::FirstTapCompleted, mod, {}};
    }

    cancel_modifier_only();
    return {};
}

DoubleTapChordResult HotKeyDoubleTapDetector::feed_chord_key_down(
    uint32_t vk, uint32_t active_modifiers, bool is_repeat, uint64_t now_ms, uint32_t clipboard_seq) {
    cancel_modifier_only();
    if (is_repeat) return {};
    if (vk == 0u || vk == DoubleTapCombo::modifier_only_vk ||
        DoubleTapCombo::single_modifier_mask_for_vk(vk) != 0u) {
        pending_chord_.reset();
        return {};
    }
    const bool has_primary_mod = (active_modifiers & (DoubleTapCombo::mod_control | DoubleTapCombo::mod_alt | DoubleTapCombo::mod_win)) != 0u;
    const bool is_function_key = vk >= 0x70u && vk <= 0x87u; // VK_F1..VK_F24
    if (!has_primary_mod && !is_function_key) {
        pending_chord_.reset();
        return {};
    }

    if (pending_chord_ &&
        pending_chord_->modifiers == active_modifiers &&
        pending_chord_->vk == vk &&
        now_ms >= pending_chord_->at_ms &&
        (now_ms - pending_chord_->at_ms) <= max_tap_interval_ms) {
        const uint32_t first_seq = pending_chord_->clipboard_seq;
        pending_chord_.reset();
        return {DoubleTapCombo{active_modifiers, vk, true}, first_seq};
    }

    pending_chord_ = PendingChordTap{active_modifiers, vk, now_ms, clipboard_seq};
    return {};
}

} // namespace wsnip
