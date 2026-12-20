#include "core/snap_glide.hpp"

#include <algorithm>
#include <cmath>

namespace wsnip {

void SnapSpring::reset(RectF target) {
    rect = target;
    v_left = 0.0;
    v_top = 0.0;
    v_right = 0.0;
    v_bottom = 0.0;
}

bool SnapSpring::step(RectF target, double raw_dt_seconds, double omega) {
    if (target.empty()) {
        reset(target);
        return false;
    }
    if (rect.empty()) {
        reset(target);
        return false;
    }
    const double dt = std::clamp(raw_dt_seconds, 0.001, 0.033);
    const double exp_term = std::exp(-omega * dt);
    const auto advance = [omega, dt, exp_term](double x, double& v, double goal) {
        const double d = x - goal;
        const double a = v + omega * d;
        const double next_x = goal + (d + a * dt) * exp_term;
        v = (v - a * omega * dt) * exp_term;
        return next_x;
    };

    const double n_left = advance(rect.left, v_left, target.left);
    const double n_top = advance(rect.top, v_top, target.top);
    const double n_right = advance(rect.right, v_right, target.right);
    const double n_bottom = advance(rect.bottom, v_bottom, target.bottom);

    const double max_pos_err = std::max({
        std::abs(n_left - target.left),
        std::abs(n_top - target.top),
        std::abs(n_right - target.right),
        std::abs(n_bottom - target.bottom),
    });
    const double max_vel = std::max({
        std::abs(v_left),
        std::abs(v_top),
        std::abs(v_right),
        std::abs(v_bottom),
    });

    if (max_pos_err < 0.45 && max_vel < 10.0) {
        reset(target);
        return false;
    }

    rect = {
        std::min(n_left, n_right),
        std::min(n_top, n_bottom),
        std::max(n_left, n_right),
        std::max(n_top, n_bottom),
    };
    return true;
}

std::optional<double> snap_glide_duration(RectF from, RectF to, SnapGlideKind kind,
                                          bool reduce_motion, double pointer_speed_px_per_sec) {
    if (reduce_motion || from.empty() || to.empty()) return std::nullopt;
    const double travel = std::max({
        std::abs(to.left - from.left),
        std::abs(to.top - from.top),
        std::abs(to.right - from.right),
        std::abs(to.bottom - from.bottom),
    });
    if (travel < 1.5) return std::nullopt;

    if (kind == SnapGlideKind::Hover) {
        if (pointer_speed_px_per_sec > 480.0) return std::nullopt;
        const double from_area = std::max(1.0, from.width() * from.height());
        const double to_area = to.width() * to.height();
        const double ratio = to_area / from_area;
        if (travel > 720.0 || ratio > 64.0 || ratio < (1.0 / 64.0)) return std::nullopt;
        return std::min(0.068, 0.042 + travel * 0.00006);
    }
    return std::min(0.11, 0.07 + travel * 0.00009);
}

RectF snap_glide_frame(RectF from, RectF to, double progress) {
    if (progress >= 1.0) return to;
    const double p = std::max(0.0, progress);
    const double inv = 1.0 - p;
    const double e = 1.0 - inv * inv * inv * inv;
    const auto lerp = [e](double a, double b) { return a + (b - a) * e; };
    return {
        lerp(from.left, to.left),
        lerp(from.top, to.top),
        lerp(from.right, to.right),
        lerp(from.bottom, to.bottom),
    };
}

} // namespace wsnip
