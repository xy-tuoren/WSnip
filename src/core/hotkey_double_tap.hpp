#pragma once

#include <cstdint>
#include <optional>

namespace wsnip {

// Portable double-tap hotkey representation and deterministic state machine
// matching MSnip's HotKeyDoubleTapDetector.
// `modifiers` uses Win32 MOD_* bitmask (MOD_ALT=1, MOD_CONTROL=2, MOD_SHIFT=4, MOD_WIN=8).
struct DoubleTapCombo {
    static constexpr uint32_t modifier_only_vk = 0xFFFFu;

    uint32_t modifiers{};
    uint32_t vk{};
    bool double_tap{};

    constexpr bool is_modifier_only() const { return vk == modifier_only_vk; }
    constexpr bool empty() const { return modifiers == 0 && vk == 0; }
    constexpr bool operator==(const DoubleTapCombo&) const = default;

    static constexpr uint32_t mod_alt = 0x0001u;
    static constexpr uint32_t mod_control = 0x0002u;
    static constexpr uint32_t mod_shift = 0x0004u;
    static constexpr uint32_t mod_win = 0x0008u;

    // Map Windows physical VK codes (VK_LCONTROL/VK_RCONTROL/VK_LMENU/VK_RMENU/
    // VK_LSHIFT/VK_RSHIFT/VK_LWIN/VK_RWIN plus generic VK_CONTROL/VK_MENU/VK_SHIFT)
    // to a single MOD_* mask, or 0 for non-modifiers.
    static constexpr uint32_t single_modifier_mask_for_vk(uint32_t vk_code) {
        switch (vk_code) {
        case 0x10u: case 0xA0u: case 0xA1u: return mod_shift;   // VK_SHIFT / LSHIFT / RSHIFT
        case 0x11u: case 0xA2u: case 0xA3u: return mod_control; // VK_CONTROL / LCONTROL / RCONTROL
        case 0x12u: case 0xA4u: case 0xA5u: return mod_alt;     // VK_MENU / LMENU / RMENU
        case 0x5Bu: case 0x5Cu:             return mod_win;     // VK_LWIN / RWIN
        default:                            return 0u;
        }
    }

    // WH_KEYBOARD_LL runs before the asynchronous state for the current
    // key changes. Only use the snapshot for keys other than this one.
    static constexpr uint32_t modifiers_after_hook(uint32_t vk, bool down, auto held) {
        const auto pressed = [&](uint32_t key) { return key == vk ? down : held(key); };
        const auto paired = [&](uint32_t generic, uint32_t left, uint32_t right) {
            if (vk == generic) return down;
            if (vk == left || vk == right) return pressed(left) || pressed(right);
            return held(generic);
        };
        uint32_t mask{};
        if (paired(0x10, 0xA0, 0xA1)) mask |= mod_shift;
        if (paired(0x11, 0xA2, 0xA3)) mask |= mod_control;
        if (paired(0x12, 0xA4, 0xA5)) mask |= mod_alt;
        if (pressed(0x5B) || pressed(0x5C)) mask |= mod_win;
        return mask;
    }

    static constexpr std::optional<DoubleTapCombo> modifier_double_tap(uint32_t single_mod) {
        if (single_mod != mod_alt && single_mod != mod_control &&
            single_mod != mod_shift && single_mod != mod_win) {
            return std::nullopt;
        }
        return DoubleTapCombo{single_mod, modifier_only_vk, true};
    }
};

struct DoubleTapModifierResult {
    enum class Kind { None, FirstTapCompleted, DoubleTapped };
    Kind kind{Kind::None};
    uint32_t modifier{};
    DoubleTapCombo combo{};

    constexpr bool operator==(const DoubleTapModifierResult&) const = default;
};

struct DoubleTapChordResult {
    std::optional<DoubleTapCombo> combo;
    std::optional<uint32_t> first_tap_clipboard_seq;
};

class HotKeyDoubleTapDetector {
public:
    uint64_t max_modifier_hold_ms{300};
    uint64_t max_tap_interval_ms{380};

    HotKeyDoubleTapDetector() = default;
    HotKeyDoubleTapDetector(uint64_t hold_ms, uint64_t interval_ms)
        : max_modifier_hold_ms(hold_ms), max_tap_interval_ms(interval_ms) {}

    void cancel_pending();
    bool has_pending_chord() const { return pending_chord_.has_value(); }

    // Feed a modifier key-down or key-up event from WH_KEYBOARD_LL (or test harness).
    // `active_modifiers` is the complete bitmask of currently depressed modifiers AFTER this event.
    DoubleTapModifierResult feed_modifier_event(uint32_t physical_vk, bool key_down,
                                                uint32_t active_modifiers, uint64_t now_ms);

    // Feed a non-modifier key-down event. `is_repeat` suppresses OS key auto-repeat.
    DoubleTapChordResult feed_chord_key_down(uint32_t vk, uint32_t active_modifiers,
                                             bool is_repeat, uint64_t now_ms,
                                             uint32_t clipboard_seq = 0);

private:
    struct PressedModifier {
        uint32_t physical_vk{};
        uint32_t mod{};
        uint64_t down_ms{};
    };
    struct CompletedModifierTap {
        uint32_t physical_vk{};
        uint32_t mod{};
        uint64_t up_ms{};
    };
    struct PendingChordTap {
        uint32_t modifiers{};
        uint32_t vk{};
        uint64_t at_ms{};
        uint32_t clipboard_seq{};
    };

    void cancel_modifier_only();

    std::optional<PressedModifier> pressed_modifier_;
    std::optional<CompletedModifierTap> first_modifier_tap_;
    std::optional<PendingChordTap> pending_chord_;
};

} // namespace wsnip
