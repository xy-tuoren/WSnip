#pragma once

#include <cstdint>

namespace wsnip {

// Third-party selection tools (e.g. Doubao, PopClip-like utilities) often synthesize
// Ctrl+C shortly after a drag or double-click release. Image-only capture windows have
// no selectable text, so executing that synthetic Ctrl+C would unexpectedly end the
// capture or overwrite the user's clipboard.
//
// Policy mirrors MSnip's AutomaticCopyPolicy (#64, #95):
// - Real physical keyboard events (injected == false) always pass.
// - Remapped Ctrl+C while a physical Ctrl key is held always passes.
// - Synthetic Ctrl+C within 1000 ms of a drag or multi-click release is ignored if
//   Ctrl was not newly pressed for at least 40 ms after the drag/multi-click ended.
class ExternalCopyGuard {
public:
    static constexpr uint64_t watch_window_ms = 1000;
    static constexpr uint64_t chord_window_ms = 40;

    void reset();
    void on_mouse_down(bool multi_click, bool ctrl_down);
    void on_mouse_drag(uint64_t now_ms, bool ctrl_down);
    void on_mouse_up(uint64_t now_ms, bool ctrl_down);
    void on_ctrl_change(bool ctrl_down, bool is_hardware_ctrl_key, uint64_t now_ms);
    void on_non_ctrl_key(bool ctrl_down);
    void release_hardware_ctrl();

    bool should_ignore_copy(uint64_t now_ms, bool injected) const;

private:
    uint64_t selected_at_ms_{};
    bool has_selection_{};
    bool is_selecting_{};
    uint64_t ctrl_pressed_at_ms_{};
    bool ctrl_down_{};
    bool hardware_ctrl_held_{};
};

} // namespace wsnip
