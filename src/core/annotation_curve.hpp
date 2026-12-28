#pragma once

#include "core/geometry.hpp"

#include <cstddef>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace wsnip {

struct Mark;

struct PointF {
    float x{};
    float y{};
    bool operator==(const PointF&) const = default;
};

struct CubicSegment {
    PointF p0;
    PointF c1;
    PointF c2;
    PointF p3;
    bool operator==(const CubicSegment&) const = default;
};

inline constexpr size_t max_curve_anchors = 8;
inline constexpr float min_curve_insert_length = 24.0f;

// Centripetal Catmull-Rom (alpha = 0.5) to exact cubic Bezier segments through [from] + anchors + [to].
std::vector<CubicSegment> curve_segments(PointF from, PointF to, std::span<const PointF> anchors, bool angular = false);
std::vector<CubicSegment> curve_segments(const Mark& mark);
std::vector<PointF> mark_curve_polyline(const Mark& mark, int steps_per_segment = 16);
PointF evaluate_cubic(const CubicSegment& seg, float t);
PointF cubic_midpoint(const CubicSegment& seg);
std::vector<PointF> sample_curve_segments(std::span<const CubicSegment> segments, int steps_per_segment = 16);
std::vector<PointF> sample_curve_polyline(PointF from, PointF to, std::span<const PointF> anchors,
                                          int steps_per_segment = 16, bool angular = false);
float polyline_arc_length(std::span<const PointF> polyline);
PointF point_from_end(float dist, std::span<const PointF> polyline);
PointF point_from_start(float dist, std::span<const PointF> polyline);
std::vector<CubicSegment> trim_cubic_segments(std::span<const CubicSegment> segments,
                                              float trim_start, float trim_end);
float point_to_polyline_distance_sq(PointF p, std::span<const PointF> polyline);

// Tapered swallowtail solid arrow polygon (shared by straight & curved arrows).
struct TaperedArrowPolygon {
    bool simple_head{};
    PointF tip;
    PointF left_wing;
    PointF right_wing;
    PointF notch;
    std::vector<PointF> left_rail;
    std::vector<PointF> right_rail_reversed;
    PointF tail_cap_ctrl;
};

float endpoint_segment_length(std::span<const PointF> points, bool start);
std::optional<TaperedArrowPolygon> build_tapered_arrow(std::span<const PointF> polyline, float line_width,
                                                       float head_limit = std::numeric_limits<float>::infinity());

// Callout text leader line geometry (1Capture / MSnip style).
Point callout_box_origin(Point target, Point drag_end, Point box_size, Rect limit = {});
std::vector<PointF> callout_leader_points(Rect box, Point tail);
bool hit_callout_leader(Point p, Rect box, Point tail, float tolerance);

// Shared annotation dash lengths, Shift-locked move and selection edge clamping.
std::pair<float, float> annotation_dash_lengths(float line_width);
Point constrain_shift_move(Point delta, bool shift);
Point clamp_annotation_translation(Rect bounds, Point delta, Rect limit, bool strict_spotlight);

} // namespace wsnip
