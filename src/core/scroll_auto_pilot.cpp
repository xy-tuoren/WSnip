#include "core/scroll_auto_pilot.hpp"

#include <algorithm>
#include <cmath>

namespace wsnip {
namespace {
constexpr int detent = 120, max_fraction = detent / 4;
constexpr uint64_t handoff_ms = 16, late_wheel_ms = 3 * 32;
constexpr uint64_t settle_ms = 250, quiet_ms = 180, max_settle_ms = 1200;
constexpr uint64_t loss_settle_ms = 800, recovery_ms = 1500, idle_ms = 1500;
}

bool ScrollDirection::settling(uint64_t now) const {
    return stopped_at_ && now - *stopped_at_ < settle_ms;
}

void ScrollDirection::stopped(uint64_t now, bool reversed) {
    stopped_at_ = now;
    reversed_ = reversed;
    net_ = 0;
}

void ScrollDirection::wheel(uint64_t now, int units) {
    if (!units || !settling(now)) return;
    edge_ = (units > 0) != reversed_ ? ScrollEdge::End : ScrollEdge::Start;
    net_.reset();
}

void ScrollDirection::moved(uint64_t now, int64_t delta) {
    if (!delta) return;
    if (settling(now)) {
        if (!net_) return;
        *net_ += delta;
        delta = *net_;
    }
    if (delta) edge_ = delta > 0 ? ScrollEdge::End : ScrollEdge::Start;
}

void ScrollDirection::reached(uint64_t now, ScrollEdge edge) {
    if (!settling(now) || net_ == 0) edge_ = edge;
}

ScrollAutoPilot::ScrollAutoPilot(int viewport, int dpi, int position, bool reversed, int probe_count, ScrollEdge target)
    : target_(target), viewport_(std::max(1, viewport)), probe_count_(std::max(1, probe_count)),
      pixels_per_unit_(0.4 * std::max(96, dpi) / 96.0),
      position_(position), step_start_(position), reversed_(reversed) {
    begin_forward(units(0.25));
}

int ScrollAutoPilot::units(double fraction) const {
    const double budget = std::clamp(viewport_ * fraction / pixels_per_unit_, 1.0, 8.0 * detent);
    if (whole_detents_) return std::max(1, static_cast<int>(std::lround(budget / detent))) * detent;
    return static_cast<int>(std::lround(budget));
}

int ScrollAutoPilot::chunk() const { return whole_detents_ ? detent : std::min(max_fraction, units(0.05)); }

void ScrollAutoPilot::begin_forward(int quota) {
    phase_ = Phase::Forward;
    delayed_fraction_ = false;
    step_start_ = position_;
    remaining_ = quota;
    sent_ = 0;
    moved_ = false;
}

void ScrollAutoPilot::settle(uint64_t now) {
    phase_ = Phase::Settle;
    quiet_observed_ = false;
    since_ = now;
}

void ScrollAutoPilot::observe(uint64_t now, int position, bool lost, std::optional<ScrollEdge> growth) {
    if (end_ != AutoScrollEnd::None) return;
    if (lost) {
        reverse_.reset();
        pending_wheel_ = 0;
        unobserved_reverse_ = false;
        if (!lost_) { lost_ = true; settle(now); }
        return;
    }
    if (growth == target_) recoveries_ = 0;
    if (position != position_) {
        if (sent_ && !lost_ && (phase_ == Phase::Forward || phase_ == Phase::Settle)) {
            forward_edge_ = position > position_ ? ScrollEdge::End : ScrollEdge::Start;
            // Arm only on a proven step in the requested direction. The
            // initial inverted probe and deliberate recovery are exempt.
            if (*forward_edge_ == target_) {
                reverse_ = 0;
                unobserved_reverse_ = false;
            } else if (reverse_) {
                *reverse_ += static_cast<int64_t>(position) - position_;
                // A missing hook can mean an external back wheel was
                // combined with our forward command. The confirmed
                // reversal then takes precedence over rebound tolerance.
                unobserved_reverse_ |= pending_wheel_ != 0;
            }
            // Continuing through captured pixels may not extend the image for several steps.
            if (!direction_confirmed_) {
                direction_confirmed_ = true;
                if (*forward_edge_ != target_) {
                    reversed_ = !reversed_;
                    settle(now);
                }
            }
        }
        pending_wheel_ = 0;
        position_ = position;
        last_motion_ = now;
        moved_ = ever_moved_ = true;
    }
    if (!lost_) return;
    lost_ = false;
    idle_steps_ = 0;
    // After catching up, start with half the budget that actually lost overlap.
    // The next successful step measures actual travel again, including travel inside the existing image.
    if (phase_ == Phase::Back || phase_ == Phase::Await) {
        const auto shorter = whole_detents_ ? detent : std::max(1, sent_ / 2);
        begin_forward(shorter);
    } else {
        settle(now);
    }
}

int64_t ScrollAutoPilot::yield_movement() const {
    return reverse_ && (unobserved_reverse_ || std::abs(*reverse_) > viewport_ / 3) ? *reverse_ : 0;
}

int ScrollAutoPilot::next(uint64_t now, bool sampled) {
    if (end_ != AutoScrollEnd::None || yield_movement()) return 0;
    // The preview may be delayed by capture or rendering. Elapsed time alone
    // must not turn a fractional probe into a whole detent or mark an edge.
    // Let a calibrated forward burst keep its normal wheel cadence.
    if (!sampled && (lost_ || pending_wheel_ || phase_ != Phase::Forward)) return 0;
    switch (phase_) {
    case Phase::Settle: {
        const auto elapsed = now - since_;
        if (lost_) {
            if (elapsed < loss_settle_ms) return 0; // A lazy-loaded page may align once its animation settles.
            // Only new content in the intended direction earns another pair of attempts.
            if (!sent_ || recoveries_ >= 2) { end_ = AutoScrollEnd::Lost; return 0; }
            // A late overlay can obscure a fully measured step. If all
            // the input is accounted for, try a short forward step. Start
            // its own budget so recovery can only undo that probe. Keep
            // lost_ set until a real view confirms the position.
            if (moved_ && !remaining_ && direction_confirmed_) {
                const auto distance = (static_cast<double>(position_) - step_start_) *
                                      (target_ == ScrollEdge::Start ? -1 : 1);
                const double expected = sent_ * pixels_per_unit_;
                const int probe = units(0.125);
                if (probe < sent_ && distance >= viewport_ * 0.2 && distance <= viewport_ * 0.5 &&
                    std::abs(distance - expected) <= expected * 0.02) {
                    begin_forward(probe);
                    return 0;
                }
            }
            ++recoveries_;
            const int unit = whole_detents_ ? detent : 1;
            const int count = sent_ / unit;
            remaining_ = std::max(1, (count * 7 + 5) / 10) * unit;
            back_remaining_ = sent_ - remaining_;
            phase_ = Phase::Back;
            return 0;
        }
        if (elapsed < settle_ms || (now - last_motion_ < quiet_ms && elapsed < max_settle_ms)) return 0;
        // Keep the last input until we actually send the next one. A delayed
        // frame between ticks can still confirm a fractional trial or require
        // backing out the previous step, including a single indivisible detent.
        if (!quiet_observed_) { quiet_observed_ = true; return 0; }
        if (moved_) {
            idle_steps_ = 0;
            const int distance = std::abs(position_ - step_start_);
            if (distance && sent_) {
                const double measured = static_cast<double>(distance) / sent_;
                pixels_per_unit_ = std::clamp((pixels_per_unit_ + measured) / 2.0, 0.05, 64.0);
            }
            begin_forward(units(0.40));
        } else {
            ++idle_steps_;
            if (!ever_moved_ && whole_detents_ && probe_index_ + 1 < probe_count_) {
                // Give each pane a fractional trial and a whole detent before leaving it.
                // Once the document has moved, a stationary viewport can be its real end.
                ++probe_index_;
                whole_detents_ = false;
                idle_steps_ = 0;
                begin_forward(units(0.25));
                return 0; // Move the pointer to the next pane before sending input.
            } else if (idle_steps_ >= 2 && now - last_motion_ >= idle_ms) {
                end_ = ever_moved_ ? AutoScrollEnd::Edge : AutoScrollEnd::NoMovement;
                return 0;
            } else if (!ever_moved_) {
                // Some Win32 controls discard each fractional WM_MOUSEWHEEL independently.
                whole_detents_ = true;
                begin_forward(detent);
            } else {
                begin_forward(units(0.25));
            }
        }
        [[fallthrough]];
    }
    case Phase::Forward: {
        // A timer can already be due when a new viewport arrives.
        // Sending a wheel in that same input cycle can swallow a
        // user's reversal even though both hooks were delivered.
        if (direction_confirmed_ && now - last_motion_ <= handoff_ms) {
            delayed_fraction_ = !whole_detents_;
            return 0;
        }
        // A busy UI can miss several wheel ticks. Only catch up after a
        // fresh sample within the same calibrated burst. Carry at most one
        // fraction, never a backlog or extra travel past the step budget.
        const bool late = sampled && sent_ && direction_confirmed_ && !whole_detents_ && now - since_ >= late_wheel_ms;
        const int amount = delayed_fraction_ || late ? std::min(max_fraction, 2 * chunk()) : chunk();
        delayed_fraction_ = false;
        since_ = now; // Last dispatch during Forward, phase start during Settle and Await.
        const int delta = std::min(remaining_, amount);
        remaining_ -= delta;
        sent_ += delta;
        // Wait for a captured strip after a single probe. Several wheel messages
        // can move an inverted control farther back than the sampler has seen.
        if (!remaining_ || !direction_confirmed_) settle(now);
        return forward(delta);
    }
    case Phase::Back: {
        const int delta = std::min(remaining_, chunk());
        remaining_ -= delta;
        if (!remaining_) { phase_ = Phase::Await; since_ = now; }
        return -forward(delta);
    }
    case Phase::Await:
        if (now - since_ >= recovery_ms) {
            if (!back_remaining_) end_ = AutoScrollEnd::Lost;
            else {
                phase_ = Phase::Back;
                remaining_ = back_remaining_;
                back_remaining_ = 0;
            }
        }
        return 0;
    }
    return 0;
}
} // namespace wsnip
