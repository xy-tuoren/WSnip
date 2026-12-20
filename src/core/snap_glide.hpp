#pragma once

#include "core/geometry.hpp"

#include <cmath>
#include <optional>

namespace wsnip {

struct RectF {
    double left{};
    double top{};
    double right{};
    double bottom{};

    constexpr double width() const { return right - left; }
    constexpr double height() const { return bottom - top; }
    constexpr bool empty() const { return right <= left || bottom <= top; }
    constexpr bool operator==(const RectF&) const = default;

    static constexpr RectF from_rect(Rect r) {
        return {static_cast<double>(r.left), static_cast<double>(r.top),
                static_cast<double>(r.right), static_cast<double>(r.bottom)};
    }

    Rect to_rect() const {
        return {
            static_cast<int>(std::lround(left)),
            static_cast<int>(std::lround(top)),
            static_cast<int>(std::lround(right)),
            static_cast<int>(std::lround(bottom)),
        };
    }
};

// Second-order critically damped spring (zero overshoot, C1 continuous velocity,
// refresh-rate independent) matching MSnip's SnapSpring for smooth snap framing.
struct SnapSpring {
    RectF rect{};
    double v_left{};
    double v_top{};
    double v_right{};
    double v_bottom{};

    void reset(RectF target);
    void reset(Rect target) { reset(RectF::from_rect(target)); }

    // Advance one physics step `dt_seconds`. Returns true while still gliding,
    // false once settled precisely on `target`.
    bool step(RectF target, double dt_seconds, double omega = 52.0);
    bool step(Rect target, double dt_seconds, double omega = 52.0) {
        return step(RectF::from_rect(target), dt_seconds, omega);
    }
};

enum class SnapGlideKind {
    Hover,
    TierChange,
};

// Pure duration heuristic for snap highlight transitions; returns std::nullopt
// when the frame should snap immediately without gliding.
std::optional<double> snap_glide_duration(RectF from, RectF to, SnapGlideKind kind,
                                          bool reduce_motion, double pointer_speed_px_per_sec = 0.0);

// Quartic ease-out interpolation between `from` and `to` at progress in [0, 1].
RectF snap_glide_frame(RectF from, RectF to, double progress);

} // namespace wsnip
