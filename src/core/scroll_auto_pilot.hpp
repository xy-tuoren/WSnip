#pragma once

#include <cstdint>

namespace wsnip {

enum class AutoScrollEnd { None, Bottom, NoMovement, Lost, InputUnavailable };

// Positions and the viewport are physical pixels. Time is milliseconds spent over the active target.
// Positive wheel deltas advance the capture. One Windows wheel detent is 120 units.
class ScrollAutoPilot {
public:
    ScrollAutoPilot(int viewport, int dpi, int position);
    void observe(uint64_t now, int position, bool lost);
    int next(uint64_t now);
    bool finding_overlap() const { return lost_; }
    AutoScrollEnd end() const { return end_; }

private:
    enum class Phase { Forward, Settle, Back, Await };
    int units(double fraction) const;
    int chunk() const;
    void begin_forward(int quota);
    void settle(uint64_t now);

    int viewport_;
    double pixels_per_unit_;
    Phase phase_{Phase::Forward};
    AutoScrollEnd end_{AutoScrollEnd::None};
    int position_, step_start_, remaining_{}, sent_{}, back_budget_{}, attempts_{}, idle_steps_{};
    uint64_t since_{}, last_motion_{};
    bool moved_{}, ever_moved_{}, lost_{}, whole_detents_{};
};

} // namespace wsnip
