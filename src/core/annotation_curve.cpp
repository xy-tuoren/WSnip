#include "core/annotation_curve.hpp"
#include "core/document.hpp"

#include <algorithm>
#include <cmath>

namespace wsnip {
namespace {

PointF as_float(Point p) { return {static_cast<float>(p.x), static_cast<float>(p.y)}; }

PointF lerp(PointF a, PointF b, float t) {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
}

float dist(PointF a, PointF b) {
    return std::hypot(b.x - a.x, b.y - a.y);
}

std::pair<CubicSegment, CubicSegment> split_cubic(const CubicSegment& seg, float t) {
    const PointF p01 = lerp(seg.p0, seg.c1, t);
    const PointF p12 = lerp(seg.c1, seg.c2, t);
    const PointF p23 = lerp(seg.c2, seg.p3, t);
    const PointF p012 = lerp(p01, p12, t);
    const PointF p123 = lerp(p12, p23, t);
    const PointF mid = lerp(p012, p123, t);
    return {
        CubicSegment{seg.p0, p01, p012, mid},
        CubicSegment{mid, p123, p23, seg.p3},
    };
}

float segment_length(const CubicSegment& seg, int steps = 16) {
    PointF prev = seg.p0;
    float total = 0.0f;
    for (int s = 1; s <= steps; ++s) {
        const PointF cur = evaluate_cubic(seg, static_cast<float>(s) / static_cast<float>(steps));
        total += dist(prev, cur);
        prev = cur;
    }
    return total;
}

float param_at_arc_length(float target, const CubicSegment& seg, int steps = 16) {
    if (target <= 0.0f) return 0.0f;
    PointF prev = seg.p0;
    float acc = 0.0f;
    for (int s = 1; s <= steps; ++s) {
        const float t1 = static_cast<float>(s) / static_cast<float>(steps);
        const PointF cur = evaluate_cubic(seg, t1);
        const float d = dist(prev, cur);
        if (acc + d >= target && d > 1e-5f) {
            const float t0 = static_cast<float>(s - 1) / static_cast<float>(steps);
            return t0 + (t1 - t0) * ((target - acc) / d);
        }
        acc += d;
        prev = cur;
    }
    return 1.0f;
}

float segment_dist_sq(PointF p, PointF a, PointF b) {
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const float len_sq = dx * dx + dy * dy;
    const float px = p.x - a.x;
    const float py = p.y - a.y;
    const float frac = len_sq > 1e-6f ? std::clamp((px * dx + py * dy) / len_sq, 0.0f, 1.0f) : 0.0f;
    const float rx = px - frac * dx;
    const float ry = py - frac * dy;
    return rx * rx + ry * ry;
}

} // namespace

std::vector<CubicSegment> curve_segments(const Mark& mark) {
    std::vector<PointF> anchors;
    anchors.reserve(mark.anchors.size());
    for (auto point : mark.anchors) anchors.push_back(as_float(point));
    return curve_segments(as_float(mark.from), as_float(mark.to), anchors, mark.polyline);
}

std::vector<PointF> mark_curve_polyline(const Mark& mark, int steps_per_segment) {
    if (!mark.anchors.empty() && !mark.polyline) return sample_curve_segments(curve_segments(mark), steps_per_segment);
    std::vector<PointF> points;
    points.reserve(mark.anchors.size() + 2);
    points.push_back(as_float(mark.from));
    for (auto point : mark.anchors) points.push_back(as_float(point));
    points.push_back(as_float(mark.to));
    return points;
}

std::vector<CubicSegment> curve_segments(PointF from, PointF to, std::span<const PointF> anchors, bool angular) {
    const auto straight = [](PointF a, PointF b) {
        return CubicSegment{a, lerp(a, b, 1.0f / 3), lerp(a, b, 2.0f / 3), b};
    };
    if (anchors.empty()) return {straight(from, to)};
    std::vector<PointF> pts;
    pts.reserve(anchors.size() + 2);
    pts.push_back(from);
    pts.insert(pts.end(), anchors.begin(), anchors.end());
    pts.push_back(to);

    const size_t n = pts.size();
    std::vector<CubicSegment> out;
    out.reserve(n - 1);
    for (size_t i = 0; i + 1 < n; ++i) {
        const PointF q1 = pts[i];
        const PointF q2 = pts[i + 1];
        if (angular) {
            out.push_back(straight(q1, q2));
            continue;
        }
        const PointF q0 = i > 0 ? pts[i - 1] : PointF{2.0f * q1.x - q2.x, 2.0f * q1.y - q2.y};
        const PointF q3 = (i + 2 < n) ? pts[i + 2] : PointF{2.0f * q2.x - q1.x, 2.0f * q2.y - q1.y};

        const float dt0 = std::max(1e-3f, std::sqrt(dist(q0, q1)));
        const float dt1 = std::max(1e-3f, std::sqrt(dist(q1, q2)));
        const float dt2 = std::max(1e-3f, std::sqrt(dist(q2, q3)));

        const float m1x = dt1 * ((q1.x - q0.x) / dt0 - (q2.x - q0.x) / (dt0 + dt1) + (q2.x - q1.x) / dt1);
        const float m1y = dt1 * ((q1.y - q0.y) / dt0 - (q2.y - q0.y) / (dt0 + dt1) + (q2.y - q1.y) / dt1);
        const float m2x = dt1 * ((q2.x - q1.x) / dt1 - (q3.x - q1.x) / (dt1 + dt2) + (q3.x - q2.x) / dt2);
        const float m2y = dt1 * ((q2.y - q1.y) / dt1 - (q3.y - q1.y) / (dt1 + dt2) + (q3.y - q2.y) / dt2);

        out.push_back(CubicSegment{
            q1,
            {q1.x + m1x / 3.0f, q1.y + m1y / 3.0f},
            {q2.x - m2x / 3.0f, q2.y - m2y / 3.0f},
            q2,
        });
    }
    return out;
}

PointF evaluate_cubic(const CubicSegment& seg, float t) {
    const float u = 1.0f - t;
    const float uu = u * u;
    const float tt = t * t;
    return {
        uu * u * seg.p0.x + 3.0f * uu * t * seg.c1.x + 3.0f * u * tt * seg.c2.x + tt * t * seg.p3.x,
        uu * u * seg.p0.y + 3.0f * uu * t * seg.c1.y + 3.0f * u * tt * seg.c2.y + tt * t * seg.p3.y,
    };
}

PointF cubic_midpoint(const CubicSegment& seg) {
    return evaluate_cubic(seg, 0.5f);
}

std::vector<PointF> sample_curve_segments(std::span<const CubicSegment> segments, int steps_per_segment) {
    if (segments.empty()) return {};
    const int steps = std::max(2, steps_per_segment);
    std::vector<PointF> out;
    out.reserve(segments.size() * static_cast<size_t>(steps) + 1);
    out.push_back(segments.front().p0);
    for (const auto& seg : segments) {
        for (int s = 1; s <= steps; ++s) {
            out.push_back(evaluate_cubic(seg, static_cast<float>(s) / static_cast<float>(steps)));
        }
    }
    return out;
}

std::vector<PointF> sample_curve_polyline(PointF from, PointF to, std::span<const PointF> anchors,
                                          int steps_per_segment, bool angular) {
    if (anchors.empty()) return {from, to};
    if (angular) {
        std::vector<PointF> points;
        points.reserve(anchors.size() + 2);
        points.push_back(from);
        points.insert(points.end(), anchors.begin(), anchors.end());
        points.push_back(to);
        return points;
    }
    const auto segs = curve_segments(from, to, anchors);
    return sample_curve_segments(segs, steps_per_segment);
}

float polyline_arc_length(std::span<const PointF> polyline) {
    if (polyline.size() < 2) return 0.0f;
    float total = 0.0f;
    for (size_t i = 0; i + 1 < polyline.size(); ++i) {
        total += dist(polyline[i], polyline[i + 1]);
    }
    return total;
}

PointF point_from_end(float distance, std::span<const PointF> polyline) {
    if (polyline.empty()) return {};
    if (polyline.size() < 2 || distance <= 0.0f) return polyline.back();
    float rem = distance;
    for (size_t i = polyline.size() - 1; i >= 1; --i) {
        const PointF b = polyline[i];
        const PointF a = polyline[i - 1];
        const float d = dist(a, b);
        if (d >= rem && d > 1e-5f) {
            const float ratio = rem / d;
            return {b.x + (a.x - b.x) * ratio, b.y + (a.y - b.y) * ratio};
        }
        rem -= d;
    }
    return polyline.front();
}

PointF point_from_start(float distance, std::span<const PointF> polyline) {
    if (polyline.empty()) return {};
    if (polyline.size() < 2 || distance <= 0.0f) return polyline.front();
    float rem = distance;
    for (size_t i = 0; i + 1 < polyline.size(); ++i) {
        const PointF a = polyline[i];
        const PointF b = polyline[i + 1];
        const float d = dist(a, b);
        if (d >= rem && d > 1e-5f) {
            const float ratio = rem / d;
            return {a.x + (b.x - a.x) * ratio, a.y + (b.y - a.y) * ratio};
        }
        rem -= d;
    }
    return polyline.back();
}

std::vector<CubicSegment> trim_cubic_segments(std::span<const CubicSegment> segments,
                                              float trim_start, float trim_end) {
    if (segments.empty()) return {};
    std::vector<float> lengths;
    lengths.reserve(segments.size());
    float total = 0.0f;
    for (const auto& seg : segments) {
        const float len = segment_length(seg);
        lengths.push_back(len);
        total += len;
    }
    const float start_dist = std::max(0.0f, trim_start);
    const float end_dist = total - std::max(0.0f, trim_end);
    if (end_dist <= start_dist + 0.5f) return {};

    std::vector<CubicSegment> out;
    out.reserve(segments.size());
    float acc = 0.0f;
    for (size_t i = 0; i < segments.size(); ++i) {
        const float len = lengths[i];
        const float seg_start = acc;
        const float seg_end = acc + len;
        acc = seg_end;
        if (seg_end <= start_dist || seg_start >= end_dist || len <= 1e-4f) continue;

        const float local_start = std::max(0.0f, start_dist - seg_start);
        const float local_end = std::min(len, end_dist - seg_start);
        CubicSegment active = segments[i];
        if (local_start > 0.01f) {
            const float t_start = param_at_arc_length(local_start, active);
            active = split_cubic(active, t_start).second;
        }
        if (local_end < len - 0.01f) {
            const float rem_len = std::max(0.01f, local_end - local_start);
            const float t_end = param_at_arc_length(rem_len, active);
            active = split_cubic(active, t_end).first;
        }
        out.push_back(active);
    }
    return out;
}

float point_to_polyline_distance_sq(PointF p, std::span<const PointF> polyline) {
    if (polyline.empty()) return 1e30f;
    if (polyline.size() == 1) {
        const float dx = p.x - polyline[0].x;
        const float dy = p.y - polyline[0].y;
        return dx * dx + dy * dy;
    }
    float best = 1e30f;
    for (size_t i = 0; i + 1 < polyline.size(); ++i) {
        best = std::min(best, segment_dist_sq(p, polyline[i], polyline[i + 1]));
    }
    return best;
}

// An edited vertex may coincide with the tip. Skip duplicates, but never look past a real corner.
float endpoint_segment_length(std::span<const PointF> points, bool start) {
    for (size_t i = 1; i < points.size(); ++i) {
        const float length = start ? dist(points.front(), points[i])
                                   : dist(points.back(), points[points.size() - 1 - i]);
        if (length > 1e-4f) return length;
    }
    return 0;
}

std::optional<TaperedArrowPolygon> build_tapered_arrow(std::span<const PointF> polyline, float line_width,
                                                       float head_limit) {
    if (polyline.size() < 2) return std::nullopt;
    const float total_len = polyline_arc_length(polyline);
    if (total_len < 2.0f) return std::nullopt;
    const PointF tip = polyline.back();

    const float head_len = std::min({head_limit, total_len * 0.88f, std::max(13.0f, line_width * 4.4f)});
    const float half_wing = head_len * 0.44f;
    const float notch_back = head_len * 0.72f;
    const float tail_half_w = std::max(0.85f, line_width * 0.24f);
    const float neck_half_w = std::min(half_wing * 0.58f, std::max(1.9f, line_width * 0.62f));

    const PointF axis_anchor = point_from_end(head_len, polyline);
    const float dx = tip.x - axis_anchor.x;
    const float dy = tip.y - axis_anchor.y;
    const float axis_len = std::hypot(dx, dy);
    if (axis_len <= 1e-4f) return std::nullopt;
    const float ux = dx / axis_len;
    const float uy = dy / axis_len;
    const float px = -uy;
    const float py = ux;

    const PointF wing_base{tip.x - ux * head_len, tip.y - uy * head_len};
    const PointF left_wing{wing_base.x + px * half_wing, wing_base.y + py * half_wing};
    const PointF right_wing{wing_base.x - px * half_wing, wing_base.y - py * half_wing};

    const float shaft_len = std::max(0.0f, total_len - notch_back);
    if (shaft_len < 1.5f) {
        TaperedArrowPolygon poly{};
        poly.simple_head = true;
        poly.tip = tip;
        poly.left_wing = left_wing;
        poly.right_wing = right_wing;
        poly.notch = {tip.x - ux * notch_back, tip.y - uy * notch_back};
        return poly;
    }

    std::vector<PointF> shaft;
    shaft.reserve(polyline.size());
    shaft.push_back(polyline.front());
    float acc = 0.0f;
    for (size_t i = 0; i + 1 < polyline.size(); ++i) {
        const PointF a = polyline[i];
        const PointF b = polyline[i + 1];
        const float d = dist(a, b);
        if (d <= 1e-5f) continue;
        if (acc + d >= shaft_len) {
            const float ratio = (shaft_len - acc) / d;
            shaft.push_back({a.x + (b.x - a.x) * ratio, a.y + (b.y - a.y) * ratio});
            break;
        }
        shaft.push_back(b);
        acc += d;
    }
    if (shaft.size() < 2) return std::nullopt;

    TaperedArrowPolygon poly{};
    poly.tip = tip;
    poly.left_wing = left_wing;
    poly.right_wing = right_wing;
    poly.left_rail.reserve(shaft.size());
    std::vector<PointF> right_rail;
    right_rail.reserve(shaft.size());

    float dist_acc = 0.0f;
    for (size_t i = 0; i < shaft.size(); ++i) {
        if (i > 0) dist_acc += dist(shaft[i - 1], shaft[i]);
        const float t = std::clamp(dist_acc / std::max(1.0f, shaft_len), 0.0f, 1.0f);
        const float hw = tail_half_w + (neck_half_w - tail_half_w) * std::pow(t, 0.85f);
        const PointF prev = shaft[i > 0 ? i - 1 : 0];
        const PointF next = shaft[i + 1 < shaft.size() ? i + 1 : shaft.size() - 1];
        const float tx = next.x - prev.x;
        const float ty = next.y - prev.y;
        const float tl = std::hypot(tx, ty);
        const float nx = tl > 1e-5f ? -ty / tl : px;
        const float ny = tl > 1e-5f ? tx / tl : py;
        poly.left_rail.push_back({shaft[i].x + nx * hw, shaft[i].y + ny * hw});
        right_rail.push_back({shaft[i].x - nx * hw, shaft[i].y - ny * hw});
    }
    poly.right_rail_reversed.assign(right_rail.rbegin(), right_rail.rend());

    const float tail_dx = shaft[0].x - shaft[1].x;
    const float tail_dy = shaft[0].y - shaft[1].y;
    const float tail_len = std::max(1e-4f, std::hypot(tail_dx, tail_dy));
    poly.tail_cap_ctrl = {
        shaft[0].x + (tail_dx / tail_len) * tail_half_w * 1.15f,
        shaft[0].y + (tail_dy / tail_len) * tail_half_w * 1.15f,
    };
    return poly;
}

Point callout_box_origin(Point target, Point drag_end, Point box_size, Rect limit) {
    const int dx = drag_end.x - target.x;
    const int dy = drag_end.y - target.y;
    int ox = 0;
    int oy = 0;
    if (dx >= 8) {
        ox = drag_end.x;
        oy = drag_end.y - box_size.y / 2;
    } else if (dx <= -8) {
        ox = drag_end.x - box_size.x;
        oy = drag_end.y - box_size.y / 2;
    } else {
        ox = drag_end.x - box_size.x / 2;
        oy = dy < 0 ? (drag_end.y - box_size.y) : drag_end.y;
    }
    if (!limit.empty() && limit.width() >= 20 && limit.height() >= 20) {
        const int max_x = std::max(limit.left, limit.right - std::min(box_size.x, limit.width()));
        const int max_y = std::max(limit.top, limit.bottom - std::min(box_size.y, limit.height()));
        ox = std::clamp(ox, limit.left, max_x);
        oy = std::clamp(oy, limit.top, max_y);
    }
    return {ox, oy};
}

std::vector<PointF> callout_leader_points(Rect box, Point tail) {
    if (box.empty() || box.inflated(4).contains(tail)) return {};
    const float mid_y = (box.top + box.bottom) * 0.5f;
    const PointF tf{static_cast<float>(tail.x), static_cast<float>(tail.y)};
    const bool side_y_band = tail.y >= box.top - 4 && tail.y <= box.bottom + 4;
    if (tail.x < box.left - 12) {
        const PointF anchor{static_cast<float>(box.left), mid_y};
        if (std::abs(tf.y - mid_y) > 6.0f && (box.left - tail.x) > 18) {
            return {anchor, {std::max(tf.x + 6.0f, static_cast<float>(box.left - 10)), mid_y}, tf};
        }
        return {anchor, tf};
    }
    if (tail.x > box.right + 12) {
        const PointF anchor{static_cast<float>(box.right), mid_y};
        if (std::abs(tf.y - mid_y) > 6.0f && (tail.x - box.right) > 18) {
            return {anchor, {std::min(tf.x - 6.0f, static_cast<float>(box.right + 10)), mid_y}, tf};
        }
        return {anchor, tf};
    }
    if (side_y_band && (tail.x < box.left - 4 || tail.x > box.right + 4)) {
        const float ax = static_cast<float>(tail.x < box.left ? box.left : box.right);
        const float pad_y = std::min(4.0f, box.height() * 0.25f);
        const float ay = std::clamp(tf.y, box.top + pad_y, box.bottom - pad_y);
        return {{ax, ay}, tf};
    }
    const float pad_x = std::min(10.0f, box.width() * 0.3f);
    const float ax = std::clamp(tf.x, box.left + pad_x, box.right - pad_x);
    const float ay = static_cast<float>(tf.y < mid_y ? box.top : box.bottom);
    return {{ax, ay}, tf};
}

bool hit_callout_leader(Point p, Rect box, Point tail, float tolerance) {
    const float tail_tol = std::max(8.0f, tolerance + 3.0f);
    if (std::hypot(static_cast<float>(p.x - tail.x), static_cast<float>(p.y - tail.y)) <= tail_tol) {
        return true;
    }
    const auto pts = callout_leader_points(box, tail);
    if (pts.size() < 2) return false;
    return point_to_polyline_distance_sq({static_cast<float>(p.x), static_cast<float>(p.y)}, pts) <=
           tolerance * tolerance;
}

std::pair<float, float> annotation_dash_lengths(float line_width) {
    return {std::max(5.5f, line_width * 2.1f), std::max(7.5f, line_width * 2.6f)};
}

Point constrain_shift_move(Point delta, bool shift) {
    if (!shift) return delta;
    if (std::abs(delta.y) > std::abs(delta.x)) return {0, delta.y};
    return {delta.x, 0};
}

Point clamp_annotation_translation(Rect bounds, Point delta, Rect limit, bool strict_spotlight) {
    if (bounds.empty() || limit.width() < 8 || limit.height() < 8) return delta;
    if (strict_spotlight) {
        const int keep_x = std::min(24, std::max(1, bounds.width() / 2));
        const int keep_y = std::min(24, std::max(1, bounds.height() / 2));
        const int min_dx = bounds.width() <= limit.width() ? (limit.left - bounds.left) : (limit.left + keep_x - bounds.right);
        const int max_dx = bounds.width() <= limit.width() ? (limit.right - bounds.right) : (limit.right - keep_x - bounds.left);
        const int min_dy = bounds.height() <= limit.height() ? (limit.top - bounds.top) : (limit.top + keep_y - bounds.bottom);
        const int max_dy = bounds.height() <= limit.height() ? (limit.bottom - bounds.bottom) : (limit.bottom - keep_y - bounds.top);
        return {
            min_dx <= max_dx ? std::clamp(delta.x, min_dx, max_dx) : delta.x,
            min_dy <= max_dy ? std::clamp(delta.y, min_dy, max_dy) : delta.y,
        };
    }
    const int keep_x = std::min(24, std::max(8, bounds.width() / 2));
    const int keep_y = std::min(24, std::max(8, bounds.height() / 2));
    const int min_dx = (limit.left + keep_x) - bounds.right;
    const int max_dx = (limit.right - keep_x) - bounds.left;
    const int min_dy = (limit.top + keep_y) - bounds.bottom;
    const int max_dy = (limit.bottom - keep_y) - bounds.top;
    return {
        min_dx <= max_dx ? std::clamp(delta.x, min_dx, max_dx) : delta.x,
        min_dy <= max_dy ? std::clamp(delta.y, min_dy, max_dy) : delta.y,
    };
}

} // namespace wsnip
