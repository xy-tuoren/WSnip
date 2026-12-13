#pragma once

#include "core/scroll_types.hpp"

#include <cstdint>
#include <optional>

namespace wsnip {

enum class AutoScrollEnd { None, Edge, NoMovement, Lost, InputUnavailable };

// During handoff the source may still paint earlier automatic inputs.
// Wheel units here follow the same down/right-positive convention as next().
class ScrollDirection {
public:
    ScrollEdge edge() const { return edge_; }
    void stopped(uint64_t now, bool reversed);
    void wheel(uint64_t now, int units);
    void moved(uint64_t now, int64_t delta);
    void reached(uint64_t now, ScrollEdge edge);

private:
    bool settling(uint64_t now) const;
    ScrollEdge edge_{ScrollEdge::End};
    std::optional<uint64_t> stopped_at_;
    std::optional<int64_t> net_;
    bool reversed_{};
};

// Positions and the viewport are physical pixels. Time is milliseconds spent over the active target.
// A positive output is a standard down/right wheel input. One detent is 120 units.
class ScrollAutoPilot {
public:
    ScrollAutoPilot(int viewport, int dpi, int position, bool reversed = false, int probe_count = 1,
                    ScrollEdge target = ScrollEdge::End);
    void observe(uint64_t now, int position, bool lost, std::optional<ScrollEdge> growth = {});
    void set_viewport(int length) { if (length > 0) viewport_ = length; }
    bool reversed() const { return reversed_; }
    bool direction_confirmed() const { return direction_confirmed_; }
    int probe_index() const { return probe_index_; }
    // Only a frame sampled after the latest wheel can close a step.
    // A checked, stationary frame counts even when it needs no new preview.
    int next(uint64_t now, bool sampled = true);
    // Bracket a tagged injection. Windows can deliver its hook inside
    // SendInput, later, or omit it when two wheel commands coalesce.
    void expect_wheel(int units) { pending_wheel_ = units; }
    void observed_wheel(int units) { if (units == pending_wheel_) pending_wheel_ = 0; }
    // Signed travel of a sustained manual reversal, or zero while Auto
    // can still account for the movement itself.
    int64_t yield_movement() const;
    bool finding_overlap() const { return lost_; }
    AutoScrollEnd end() const { return end_; }
    std::optional<ScrollEdge> forward_edge() const { return forward_edge_; }

private:
    enum class Phase { Forward, Settle, Back, Await };
    int units(double fraction) const;
    int chunk() const;
    void begin_forward(int quota);
    void settle(uint64_t now);

    int forward(int units) const { return (target_ == ScrollEdge::Start) != reversed_ ? -units : units; }

    ScrollEdge target_;
    int viewport_;
    int probe_count_, probe_index_{};
    double pixels_per_unit_;
    Phase phase_{Phase::Forward};
    AutoScrollEnd end_{AutoScrollEnd::None};
    int position_, step_start_, remaining_{}, sent_{}, back_remaining_{}, recoveries_{}, idle_steps_{};
    uint64_t since_{}, last_motion_{};
    std::optional<ScrollEdge> forward_edge_;
    std::optional<int64_t> reverse_;
    int pending_wheel_{};
    bool unobserved_reverse_{}, delayed_fraction_{};
    bool reversed_{}, direction_confirmed_{};
    bool moved_{}, ever_moved_{}, lost_{}, whole_detents_{}, quiet_observed_{};
};

} // namespace wsnip
