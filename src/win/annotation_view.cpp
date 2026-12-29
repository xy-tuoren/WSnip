#include "win/annotation_view.hpp"
#include "core/annotation_curve.hpp"
#include "core/annotation_edit.hpp"

#include <array>
#include <cmath>
#include <cstring>
#include <vector>

namespace wsnip::win {
namespace {
int mosaic_block(const Mark& mark) { return std::clamp(static_cast<int>(mark.size * 3), 5, 128); }
int blur_radius(const Mark& mark) { return std::clamp(static_cast<int>(mark.size * 1.5f), 3, 40); }

Image effect_patch(const Image& source, const Mark& mark, Rect bounds, Rect visible, std::span<const SolidMask> masks) {
    Rect sampled;
    if (mark.tool == Tool::Mosaic) {
        const int block = mosaic_block(mark);
        const auto floor = [block](int position) { return position / block * block; };
        const auto ceil = [block](int position) { return (position + block - 1) / block * block; };
        sampled = {bounds.left + floor(visible.left - bounds.left), bounds.top + floor(visible.top - bounds.top),
                   bounds.left + ceil(visible.right - bounds.left), bounds.top + ceil(visible.bottom - bounds.top)};
    } else {
        // Each of the three separable passes expands the required neighborhood by one radius.
        sampled = visible.inflated(3 * blur_radius(mark));
    }
    sampled = intersect(sampled, bounds);
    auto result = mark.tool == Tool::Mosaic ? mosaic(source, sampled, mosaic_block(mark), masks)
                                            : blur(source, sampled, blur_radius(mark), masks);
    if (sampled == visible) return result;
    return result.crop(visible.offset(-sampled.left, -sampled.top));
}

Rect preview_patch(Rect bounds, const Image& full, const Image& proxy) {
    const int left = std::min(MulDiv(bounds.left, proxy.width(), full.width()), proxy.width() - 1);
    const int top = std::min(MulDiv(bounds.top, proxy.height(), full.height()), proxy.height() - 1);
    return {left, top, std::clamp(MulDiv(bounds.right, proxy.width(), full.width()), left + 1, proxy.width()),
            std::clamp(MulDiv(bounds.bottom, proxy.height(), full.height()), top + 1, proxy.height())};
}

D2D1_POINT_2F d2d_pt(PointF p) { return D2D1::Point2F(p.x, p.y); }

PointF to_pt_f(Point p) { return {static_cast<float>(p.x), static_cast<float>(p.y)}; }

ComPtr<ID2D1StrokeStyle> make_stroke_style(ID2D1Factory& d2d, bool dashed, float line_width,
                                           D2D1_CAP_STYLE cap = D2D1_CAP_STYLE_ROUND) {
    ComPtr<ID2D1StrokeStyle> style;
    if (!dashed) {
        const auto props = D2D1::StrokeStyleProperties(cap, cap, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
        d2d.CreateStrokeStyle(&props, nullptr, 0, &style);
        return style;
    }
    const auto [dash_px, gap_px] = annotation_dash_lengths(line_width);
    const float lw = std::max(0.5f, line_width);
    const std::array<float, 2> dashes{dash_px / lw, gap_px / lw};
    const auto props = D2D1::StrokeStyleProperties(
        cap, cap, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND, 10.0f, D2D1_DASH_STYLE_CUSTOM, 0.0f);
    d2d.CreateStrokeStyle(&props, dashes.data(), static_cast<UINT32>(dashes.size()), &style);
    return style;
}

ComPtr<ID2D1PathGeometry> build_cubic_geometry(ID2D1Factory& d2d, std::span<const CubicSegment> segs) {
    if (segs.empty()) return {};
    ComPtr<ID2D1PathGeometry> geom;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(d2d.CreatePathGeometry(&geom)) || FAILED(geom->Open(&sink))) return {};
    sink->BeginFigure(d2d_pt(segs.front().p0), D2D1_FIGURE_BEGIN_HOLLOW);
    for (const auto& s : segs) {
        sink->AddBezier(D2D1::BezierSegment(d2d_pt(s.c1), d2d_pt(s.c2), d2d_pt(s.p3)));
    }
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    return SUCCEEDED(sink->Close()) ? geom : ComPtr<ID2D1PathGeometry>{};
}

template <typename DrawFn>
void draw_with_shadow(Painter& pen, D2D1_COLOR_F ink, float opacity, float ui_scale, DrawFn&& fn) {
    D2D1_MATRIX_3X2_F saved{};
    pen.target().GetTransform(&saved);
    const float dy = std::max(1.0f, 1.4f * ui_scale);
    pen.target().SetTransform(D2D1::Matrix3x2F::Translation(0.0f, dy) * saved);
    fn(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.22f * opacity));
    pen.target().SetTransform(saved);
    fn(ink);
}

void fill_arrow_head(Painter& pen, PointF tip, PointF anchor_back, float head_len, bool swallowtail, D2D1_COLOR_F ink) {
    const float dx = tip.x - anchor_back.x;
    const float dy = tip.y - anchor_back.y;
    const float d = std::hypot(dx, dy);
    if (d <= 1e-4f) return;
    const float ux = dx / d;
    const float uy = dy / d;
    const float px = -uy;
    const float py = ux;
    const float half_wing = head_len * (swallowtail ? 0.44f : 0.46f);
    const PointF base{tip.x - ux * head_len, tip.y - uy * head_len};
    ComPtr<ID2D1PathGeometry> geometry;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(pen.graphics().d2d->CreatePathGeometry(&geometry)) || FAILED(geometry->Open(&sink))) return;
    sink->BeginFigure(d2d_pt(tip), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(base.x + px * half_wing, base.y + py * half_wing));
    if (swallowtail) sink->AddLine(D2D1::Point2F(tip.x - ux * head_len * 0.72f, tip.y - uy * head_len * 0.72f));
    sink->AddLine(D2D1::Point2F(base.x - px * half_wing, base.y - py * half_wing));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (SUCCEEDED(sink->Close())) pen.target().FillGeometry(geometry.Get(), pen.brush(ink));
}

void stroke_open_v_head(Painter& pen, PointF tip, PointF anchor_back, float head_len, float width, D2D1_COLOR_F ink) {
    const float dx = tip.x - anchor_back.x;
    const float dy = tip.y - anchor_back.y;
    const float d = std::hypot(dx, dy);
    if (d <= 1e-4f) return;
    const float ux = dx / d;
    const float uy = dy / d;
    const float px = -uy;
    const float py = ux;
    const float half_wing = head_len * 0.56f;
    const PointF base{tip.x - ux * head_len, tip.y - uy * head_len};
    ComPtr<ID2D1PathGeometry> geometry;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(pen.graphics().d2d->CreatePathGeometry(&geometry)) || FAILED(geometry->Open(&sink))) return;
    sink->BeginFigure(D2D1::Point2F(base.x + px * half_wing, base.y + py * half_wing), D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddLine(d2d_pt(tip));
    sink->AddLine(D2D1::Point2F(base.x - px * half_wing, base.y - py * half_wing));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    if (SUCCEEDED(sink->Close())) {
        const auto style = make_stroke_style(*pen.graphics().d2d.Get(), false, width, D2D1_CAP_STYLE_ROUND);
        pen.target().DrawGeometry(geometry.Get(), pen.brush(ink), width, style.Get());
    }
}

void draw_curved_line(Painter& pen, const Mark& mark, D2D1_COLOR_F ink, float opacity, float ui_scale) {
    const auto segs = curve_segments(mark);
    const auto geom = build_cubic_geometry(*pen.graphics().d2d.Get(), segs);
    if (!geom) return;
    const auto style = make_stroke_style(*pen.graphics().d2d.Get(), mark.dashed, mark.size, D2D1_CAP_STYLE_ROUND);
    draw_with_shadow(pen, ink, opacity, ui_scale, [&](D2D1_COLOR_F col) {
        pen.target().DrawGeometry(geom.Get(), pen.brush(col), mark.size, style.Get());
    });
}

void draw_arrow(Painter& pen, const Mark& mark, D2D1_COLOR_F ink, float opacity, float ui_scale) {
    const PointF from_f = to_pt_f(mark.from);
    const PointF to_f = to_pt_f(mark.to);
    const auto segs = curve_segments(mark);
    const auto poly = mark.anchors.empty() || mark.polyline
        ? mark_curve_polyline(mark) : sample_curve_segments(segs);
    const float start_limit = mark.polyline ? endpoint_segment_length(poly, true) : std::numeric_limits<float>::infinity();
    const float end_limit = mark.polyline ? endpoint_segment_length(poly, false) : std::numeric_limits<float>::infinity();
    const float total_len = polyline_arc_length(poly);
    if (total_len < 1.5f) return;

    const float lw = mark.size;
    auto& d2d = *pen.graphics().d2d.Get();
    const auto draw_all = [&](D2D1_COLOR_F col) {
        switch (mark.arrow_style) {
        case ArrowStyle::Tapered:
            if (!mark.dashed) {
                if (const auto tapered = build_tapered_arrow(poly, lw, end_limit)) {
                    ComPtr<ID2D1PathGeometry> geom;
                    ComPtr<ID2D1GeometrySink> sink;
                    if (SUCCEEDED(d2d.CreatePathGeometry(&geom)) && SUCCEEDED(geom->Open(&sink))) {
                        if (tapered->simple_head) {
                            sink->BeginFigure(d2d_pt(tapered->tip), D2D1_FIGURE_BEGIN_FILLED);
                            sink->AddLine(d2d_pt(tapered->left_wing));
                            sink->AddLine(d2d_pt(tapered->notch));
                            sink->AddLine(d2d_pt(tapered->right_wing));
                            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                        } else {
                            sink->BeginFigure(d2d_pt(tapered->left_rail.front()), D2D1_FIGURE_BEGIN_FILLED);
                            for (size_t i = 1; i < tapered->left_rail.size(); ++i) sink->AddLine(d2d_pt(tapered->left_rail[i]));
                            sink->AddLine(d2d_pt(tapered->left_wing));
                            sink->AddLine(d2d_pt(tapered->tip));
                            sink->AddLine(d2d_pt(tapered->right_wing));
                            for (const auto& pt : tapered->right_rail_reversed) sink->AddLine(d2d_pt(pt));
                            sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(d2d_pt(tapered->tail_cap_ctrl), d2d_pt(tapered->left_rail.front())));
                            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                        }
                        if (SUCCEEDED(sink->Close())) pen.target().FillGeometry(geom.Get(), pen.brush(col));
                    }
                    break;
                }
            }
            {
                const float head_len = std::min({end_limit, total_len * 0.88f, std::max(13.0f, lw * 4.4f)});
                const auto trimmed = trim_cubic_segments(segs, 0.0f, head_len * 0.65f);
                if (const auto shaft = build_cubic_geometry(d2d, trimmed)) {
                    const auto style = make_stroke_style(d2d, mark.dashed, lw, D2D1_CAP_STYLE_ROUND);
                    pen.target().DrawGeometry(shaft.Get(), pen.brush(col), lw, style.Get());
                }
                fill_arrow_head(pen, to_f, point_from_end(head_len, poly), head_len, true, col);
            }
            break;
        case ArrowStyle::OpenV: {
            const float head_len = std::min({end_limit, total_len * 0.85f, std::max(11.0f, lw * 3.8f)});
            const auto trimmed = trim_cubic_segments(segs, 0.0f, std::min({end_limit * 0.25f, total_len * 0.25f, lw * 0.35f}));
            if (const auto shaft = build_cubic_geometry(d2d, trimmed)) {
                const auto style = make_stroke_style(d2d, mark.dashed, lw, D2D1_CAP_STYLE_ROUND);
                pen.target().DrawGeometry(shaft.Get(), pen.brush(col), lw, style.Get());
            }
            stroke_open_v_head(pen, to_f, point_from_end(head_len, poly), head_len, lw, col);
            break;
        }
        case ArrowStyle::Double: {
            const float head_len = std::min({start_limit, end_limit, total_len * 0.44f, std::max(12.0f, lw * 4.0f)});
            const float depth = std::min(head_len * 0.5f, std::max(1.0f, lw * 0.4f));
            const float trim = std::max(0.0f, head_len - depth);
            const auto trimmed = trim_cubic_segments(segs, trim, trim);
            if (const auto shaft = build_cubic_geometry(d2d, trimmed)) {
                const auto style = make_stroke_style(d2d, mark.dashed, lw, D2D1_CAP_STYLE_FLAT);
                pen.target().DrawGeometry(shaft.Get(), pen.brush(col), lw, style.Get());
            }
            fill_arrow_head(pen, to_f, point_from_end(head_len, poly), head_len, false, col);
            fill_arrow_head(pen, from_f, point_from_start(head_len, poly), head_len, false, col);
            break;
        }
        case ArrowStyle::Classic:
        default: {
            const float head_len = std::min({end_limit, total_len, std::max(12.0f, lw * 4.2f)});
            const float depth = std::min(head_len * 0.5f, std::max(1.0f, lw * 0.4f));
            const auto trimmed = trim_cubic_segments(segs, 0.0f, std::max(0.0f, head_len - depth));
            if (const auto shaft = build_cubic_geometry(d2d, trimmed)) {
                const auto style = make_stroke_style(d2d, mark.dashed, lw, D2D1_CAP_STYLE_FLAT);
                pen.target().DrawGeometry(shaft.Get(), pen.brush(col), lw, style.Get());
            }
            fill_arrow_head(pen, to_f, point_from_end(head_len, poly), head_len, false, col);
            break;
        }
        }
    };
    draw_with_shadow(pen, ink, opacity, ui_scale, draw_all);
}

void draw_text_callout_leader(Painter& pen, Rect text_box, Point tail, float font_size, D2D1_COLOR_F ink,
                              float opacity, float ui_scale) {
    const float lw = std::clamp(font_size * 0.12f, 1.8f * ui_scale, 3.2f * ui_scale);
    const float dot_r = std::max(3.6f * ui_scale, lw * 1.45f);
    const auto pts = callout_leader_points(text_box, tail);
    auto& d2d = *pen.graphics().d2d.Get();
    ComPtr<ID2D1PathGeometry> line_geom;
    if (pts.size() >= 2) {
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(d2d.CreatePathGeometry(&line_geom)) && SUCCEEDED(line_geom->Open(&sink))) {
            sink->BeginFigure(d2d_pt(pts.front()), D2D1_FIGURE_BEGIN_HOLLOW);
            for (size_t i = 1; i < pts.size(); ++i) sink->AddLine(d2d_pt(pts[i]));
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
            if (FAILED(sink->Close())) line_geom.Reset();
        }
    }
    const auto style = make_stroke_style(d2d, false, lw, D2D1_CAP_STYLE_ROUND);
    draw_with_shadow(pen, ink, opacity, ui_scale, [&](D2D1_COLOR_F col) {
        if (line_geom) pen.target().DrawGeometry(line_geom.Get(), pen.brush(col), lw, style.Get());
        pen.circle(tail, dot_r, col);
    });
    const float luma = 0.2126f * ink.r + 0.7152f * ink.g + 0.0722f * ink.b;
    D2D1_COLOR_F rim = luma > 0.78f ? D2D1::ColorF(0.12f, 0.14f, 0.18f, 0.45f * opacity)
                                    : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.94f * opacity);
    pen.ring(tail, dot_r - 0.25f * ui_scale, rim, 1.5f * ui_scale);
}

void draw_stroke(Painter& pen, const Mark& mark, D2D1_COLOR_F ink, float width) {
    if (mark.path.empty()) return;
    if (mark.path.size() == 1) {
        pen.circle(mark.path.front(), width / 2, ink);
        return;
    }
    ComPtr<ID2D1PathGeometry> geometry;
    ComPtr<ID2D1GeometrySink> sink;
    ComPtr<ID2D1StrokeStyle> style;
    const auto props = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                   D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
    if (FAILED(pen.graphics().d2d->CreatePathGeometry(&geometry)) || FAILED(geometry->Open(&sink))) return;
    sink->BeginFigure(vector(mark.path.front()), D2D1_FIGURE_BEGIN_HOLLOW);
    if (mark.path.size() == 2) {
        sink->AddLine(vector(mark.path[1]));
    } else {
        // Quadratic Bezier midpoint smoothing (matching MSnip's smooth stroke rendering).
        for (size_t i = 1; i + 1 < mark.path.size(); ++i) {
            const auto p1 = vector(mark.path[i]);
            const auto p2 = vector(mark.path[i + 1]);
            const auto mid = D2D1::Point2F((p1.x + p2.x) * 0.5f, (p1.y + p2.y) * 0.5f);
            sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(p1, mid));
        }
        sink->AddLine(vector(mark.path.back()));
    }
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    if (FAILED(sink->Close())) return;
    pen.graphics().d2d->CreateStrokeStyle(props, nullptr, 0, &style);
    pen.target().DrawGeometry(geometry.Get(), pen.brush(ink), width, style.Get());
}

void draw_spotlights(Painter& pen, Rect selection, std::span<const Rect> cutouts, float opacity = 1.0f) {
    if (selection.empty()) return;
    auto shade = color(0x7a000000);
    shade.a *= opacity;
    if (cutouts.empty()) {
        pen.fill(selection, shade);
        return;
    }
    auto& d2d = *pen.graphics().d2d.Get();
    ComPtr<ID2D1RectangleGeometry> outer;
    if (FAILED(d2d.CreateRectangleGeometry(box(selection), &outer))) {
        pen.fill(selection, shade);
        return;
    }
    ComPtr<ID2D1Geometry> mask = outer;
    std::vector<Rect> valid_cutouts;
    valid_cutouts.reserve(cutouts.size());
    for (const auto& raw : cutouts) {
        const auto gap = intersect(selection, raw);
        if (gap.empty()) continue;
        valid_cutouts.push_back(gap);
        const float r = std::min({6.0f, gap.width() * 0.25f, gap.height() * 0.25f});
        ComPtr<ID2D1RoundedRectangleGeometry> hole;
        if (FAILED(d2d.CreateRoundedRectangleGeometry(D2D1::RoundedRect(box(gap), r, r), &hole))) continue;
        // Iteratively exclude each cutout from the mask so overlapping spotlights
        // stay brightly illuminated without even-odd dark inversion.
        ComPtr<ID2D1PathGeometry> combined;
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(d2d.CreatePathGeometry(&combined)) && SUCCEEDED(combined->Open(&sink))) {
            if (SUCCEEDED(mask->CombineWithGeometry(hole.Get(), D2D1_COMBINE_MODE_EXCLUDE, nullptr, sink.Get())) &&
                SUCCEEDED(sink->Close())) {
                mask = combined;
            }
        }
    }
    pen.target().FillGeometry(mask.Get(), pen.brush(shade));
    auto rim = color(0x99ffffff);
    rim.a *= opacity;
    for (const auto& gap : valid_cutouts) {
        const float r = std::min({6.0f, gap.width() * 0.25f, gap.height() * 0.25f});
        pen.round_border(gap, r, rim, 1.5f);
    }
}

void apply_rounding(Image& output, int radius) {
    radius = std::min({radius, output.width() / 2, output.height() / 2});
    if (radius < 1) return;
    for (int y = 0; y < radius; ++y) {
        for (int x = 0; x < radius; ++x) {
            const float dx = radius - x - 0.5f;
            const float dy = radius - y - 0.5f;
            const float edge = radius + 0.5f - std::sqrt(dx * dx + dy * dy);
            if (edge >= 1) break;
            const auto coverage = static_cast<uint32_t>(std::clamp(edge, 0.0f, 1.0f) * 255 + 0.5f);
            const auto apply = [&](int px, int py) {
                auto& pixel = output.row(py)[px];
                uint32_t result = 0;
                for (int shift = 0; shift < 32; shift += 8)
                    result |= ((((pixel >> shift) & 255u) * coverage + 127u) / 255u) << shift;
                pixel = result;
            };
            apply(x, y);
            apply(output.width() - 1 - x, y);
            apply(x, output.height() - 1 - y);
            apply(output.width() - 1 - x, output.height() - 1 - y);
        }
    }
}
} // namespace

void EffectBitmaps::set_masks(std::vector<SolidMask> masks) {
    if (masks_ == masks) return;
    // A cached blur or mosaic may overlap the previous mask location.
    clear();
    masks_ = std::move(masks);
}

ID2D1Bitmap* EffectBitmaps::get(Painter& pen, const std::shared_ptr<const Mark>& mark,
                                const Image& source, Rect placement, float image_scale) {
    if (placement.empty()) return nullptr;
    const auto found = cache_.find(mark.get());
    if (found != cache_.end()) {
        if (!found->second.key.expired()) return found->second.bitmap.Get();
        bytes_ -= found->second.bytes;
        cache_.erase(found);
    }
    const auto bytes = static_cast<size_t>(placement.width()) * placement.height() * sizeof(uint32_t);
    if (static_cast<UINT32>(std::max(placement.width(), placement.height())) > pen.target().GetMaximumBitmapSize()) return nullptr;
    if (bytes_ + bytes > 48ull * 1024 * 1024 || cache_.size() >= 64) {
        cache_.clear();
        bytes_ = 0;
    }
    const auto patch = mark->tool == Tool::Mosaic
        ? mosaic(source, placement, std::max(2, static_cast<int>(std::round(mosaic_block(*mark) * image_scale))), masks_)
        : blur(source, placement, std::max(1, static_cast<int>(std::round(blur_radius(*mark) * image_scale))), masks_);
    auto bitmap = make_bitmap(pen.target(), patch);
    if (!bitmap) return nullptr;
    const auto result = bitmap.Get();
    cache_.emplace(mark.get(), Entry{mark, std::move(bitmap), bytes});
    bytes_ += bytes;
    return result;
}

void draw_mark(Painter& pen, const Mark& mark, Rect selection, float opacity, float ui_scale) {
    if (!mark.has_shape()) return;
    const auto b = mark.bounds();
    auto ink = color(mark.color);
    ink.a *= opacity;
    switch (mark.tool) {
    case Tool::Rectangle: {
        const float r = std::min({3.0f * ui_scale, b.width() * 0.25f, b.height() * 0.25f});
        if (mark.shape_style == ShapeStyle::Filled) {
            D2D1_COLOR_F fill = ink;
            fill.a *= 0.24f;
            pen.round(b, r, fill);
        }
        const auto style = make_stroke_style(*pen.graphics().d2d.Get(), mark.shape_style == ShapeStyle::Dashed, mark.size);
        draw_with_shadow(pen, ink, opacity, ui_scale, [&](D2D1_COLOR_F col) {
            pen.target().DrawRoundedRectangle(D2D1::RoundedRect(box(b), r, r), pen.brush(col), mark.size, style.Get());
        });
        break;
    }
    case Tool::Ellipse: {
        const float rx = b.width() / 2.0f, ry = b.height() / 2.0f;
        const auto ellipse = D2D1::Ellipse(D2D1::Point2F(b.left + rx, b.top + ry), rx, ry);
        if (mark.shape_style == ShapeStyle::Filled) {
            D2D1_COLOR_F fill = ink;
            fill.a *= 0.24f;
            pen.target().FillEllipse(ellipse, pen.brush(fill));
        }
        const auto style = make_stroke_style(*pen.graphics().d2d.Get(), mark.shape_style == ShapeStyle::Dashed, mark.size);
        draw_with_shadow(pen, ink, opacity, ui_scale, [&](D2D1_COLOR_F col) {
            pen.target().DrawEllipse(ellipse, pen.brush(col), mark.size, style.Get());
        });
        break;
    }
    case Tool::Line:
        draw_curved_line(pen, mark, ink, opacity, ui_scale);
        break;
    case Tool::Arrow:
        draw_arrow(pen, mark, ink, opacity, ui_scale);
        break;
    case Tool::Pen:
    case Tool::Highlight:
        if (mark.tool == Tool::Highlight) ink.a *= 0.36f;
        draw_stroke(pen, mark, ink, mark.size);
        break;
    case Tool::Text: {
        Point origin = mark.from;
        const int px = std::max(1, static_cast<int>(8 * ui_scale + 0.5f));
        const int py = std::max(1, static_cast<int>(4 * ui_scale + 0.5f));
        Rect text_box{};
        if (mark.text.empty()) {
            text_box = mark.text_box();
        } else {
            const auto measured = pen.measure(mark.text, mark.size, true);
            text_box = mark.capsule
                ? Rect{origin.x, origin.y, origin.x + measured.x + 2 * px, origin.y + measured.y + 2 * py}
                : Rect{origin.x, origin.y, origin.x + std::max(16, measured.x + 4), origin.y + std::max(16, measured.y + 4)};
        }
        if (mark.callout_tail) {
            const int pad_x = std::max(3, static_cast<int>(4.0f * ui_scale + 0.5f));
            const int pad_y = std::max(1, static_cast<int>(2.0f * ui_scale + 0.5f));
            const Rect leader_box = mark.capsule
                ? text_box
                : Rect{text_box.left - pad_x, text_box.top - pad_y, text_box.right + pad_x, text_box.bottom + pad_y};
            draw_text_callout_leader(pen, leader_box, *mark.callout_tail, mark.size, ink, opacity, ui_scale);
        }
        if (mark.text.empty()) {
            if (mark.callout_tail) {
                D2D1_COLOR_F draft_fill = ink;
                draft_fill.a *= mark.capsule ? 0.24f : 0.10f;
                pen.round(text_box, 6.0f * ui_scale, draft_fill);
                const auto style = make_stroke_style(*pen.graphics().d2d.Get(), true, 1.25f * ui_scale);
                pen.target().DrawRoundedRectangle(D2D1::RoundedRect(box(text_box), 6.0f * ui_scale, 6.0f * ui_scale),
                                                  pen.brush(ink), 1.25f * ui_scale, style.Get());
            }
            break;
        }
        if (mark.capsule) {
            draw_with_shadow(pen, ink, opacity, ui_scale, [&](D2D1_COLOR_F col) {
                pen.round(text_box, 6.0f * ui_scale, col);
            });
            const auto brightness = 0.2126f * ink.r + 0.7152f * ink.g + 0.0722f * ink.b;
            ink = color(brightness > 0.68f ? 0xff111721 : 0xffffffff);
            ink.a *= opacity;
            origin = {origin.x + px, origin.y + py};
        }
        const auto layout = pen.graphics().layout(mark.text, mark.size, true);
        if (!layout) break;
        const auto draw = [&](float x, float y, D2D1_COLOR_F tint) {
            pen.target().DrawTextLayout(D2D1::Point2F(origin.x + x, origin.y + y), layout.Get(),
                                        pen.brush(tint), D2D1_DRAW_TEXT_OPTIONS_NO_SNAP);
        };
        if (!mark.capsule) {
            // Offset the complete layout and fill last, so overlapping strokes and fallback glyphs
            // have no internal outline seams. Reuse one layout for the shadow, rim and final fill.
            const float luma = 0.299f * ink.r + 0.587f * ink.g + 0.114f * ink.b;
            const float edge = std::max(0.75f * ui_scale, mark.size * 0.015f);
            const auto rim = luma < 72.0f / 255.0f ? D2D1::ColorF(1, 1, 1, 0.58f * opacity)
                                                    : D2D1::ColorF(0, 0, 0, 0.36f * opacity);
            draw(0, 1.6f * edge, D2D1::ColorF(0, 0, 0, 0.28f * opacity));
            draw(-edge, 0, rim); draw(edge, 0, rim);
            draw(0, -edge, rim); draw(0, edge, rim);
        }
        draw(0, 0, ink);
        break;
    }
    case Tool::Number: {
        const auto radius = std::max(10, static_cast<int>(mark.size));
        const float r = static_cast<float>(radius);
        const auto text = std::to_wstring(mark.number);
        const float dx = static_cast<float>(mark.to.x - mark.from.x);
        const float dy = static_cast<float>(mark.to.y - mark.from.y);
        const float dist = std::hypot(dx, dy);
        auto rim = color(0xd8ffffff);
        rim.a *= opacity;
        auto shadow = color(0x38000000);
        shadow.a *= opacity;
        if (dist > r * 1.15f) {
            const float ux = dx / dist, uy = dy / dist;
            const float px = -uy, py = ux;
            const float half_base = r * 0.50f;
            const float cx = static_cast<float>(mark.from.x);
            const float cy = static_cast<float>(mark.from.y);
            ComPtr<ID2D1PathGeometry> tail;
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(pen.graphics().d2d->CreatePathGeometry(&tail)) && SUCCEEDED(tail->Open(&sink))) {
                sink->BeginFigure(D2D1::Point2F(cx + px * half_base, cy + py * half_base), D2D1_FIGURE_BEGIN_FILLED);
                sink->AddLine(vector(mark.to));
                sink->AddLine(D2D1::Point2F(cx - px * half_base, cy - py * half_base));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                if (SUCCEEDED(sink->Close())) {
                    pen.target().FillGeometry(tail.Get(), pen.brush(ink));
                    pen.target().DrawGeometry(tail.Get(), pen.brush(rim), 1.2f * ui_scale);
                }
            }
        }
        pen.circle({mark.from.x, mark.from.y + std::max(1, static_cast<int>(1.5f * ui_scale))}, r, shadow);
        pen.circle(mark.from, r, ink);
        pen.ring(mark.from, r, rim, 1.5f * ui_scale);
        const auto brightness = 0.2126f * ink.r + 0.7152f * ink.g + 0.0722f * ink.b;
        auto text_ink = color(brightness > 0.68f ? 0xff111721 : 0xffffffff);
        text_ink.a *= opacity;
        const Rect badge_box{mark.from.x - radius, mark.from.y - radius, mark.from.x + radius + 1, mark.from.y + radius + 1};
        pen.centered(badge_box, text, radius * (text.size() > 2 ? 0.9f : 1.05f), text_ink, true);
        break;
    }
    case Tool::Spotlight: {
        const std::array<Rect, 1> single{b};
        draw_spotlights(pen, selection, single, opacity);
        break;
    }
    case Tool::SolidRedaction:
        pen.fill(b, color(mark.color | 0xff000000u));
        break;
    case Tool::Mosaic:
    case Tool::Blur:
        pen.fill(b, color(0x552765dd));
        pen.border(b, color(0xff66b0ff));
        break;
    default:
        break;
    }
}

void draw_marks(Painter& pen, const Document& document, const Image& source, Rect selection,
                EffectBitmaps& effects, const Mark* pending, std::optional<size_t> skip,
                const Image* source_preview, Rect visible_source) {
    const auto& raster = source_preview ? *source_preview : source;
    const float scale = static_cast<float>(std::max(raster.width(), raster.height())) / std::max(source.width(), source.height());
    pen.target().PushAxisAlignedClip(box(selection), D2D1_ANTIALIAS_MODE_ALIASED);
    // Combine all Spotlight annotations into a single even-odd union cutout so 2+ spotlights
    // illuminate together instead of darkening each other (matching MSnip).
    std::vector<Rect> spotlights;
    std::vector<SolidMask> masks;
    const auto collect = [&](const Mark& mark) {
        if (mark.tool == Tool::Spotlight) spotlights.push_back(mark.bounds());
        if (mark.tool != Tool::SolidRedaction || !mark.has_shape()) return;
        const auto area = intersect(mark.bounds(), source.bounds());
        if (!area.empty()) masks.push_back({source_preview ? preview_patch(area, source, raster) : area, mark.color});
    };
    for (size_t i = 0; i < document.marks().size(); ++i) {
        if (skip == i) continue;
        collect(*document.marks()[i]);
    }
    if (pending) collect(*pending);
    effects.set_masks(std::move(masks));
    if (!spotlights.empty()) draw_spotlights(pen, selection, spotlights);

    for (size_t i = 0; i < document.marks().size(); ++i) {
        if (skip == i) continue;
        const auto& item = document.marks()[i];
        if (item->tool == Tool::Spotlight || item->tool == Tool::SolidRedaction) continue;
        if (!pixel_mask_tool(item->tool)) draw_mark(pen, *item, selection);
        else {
            const auto patch = intersect(item->bounds(), source.bounds());
            const auto visible = visible_source.empty() ? patch : intersect(patch, visible_source);
            if (visible.empty()) continue;
            const auto pixels = source_preview ? preview_patch(patch, source, raster) : patch;
            if (auto bitmap = effects.get(pen, item, raster, pixels, scale)) {
                const auto dest = box(patch);
                pen.target().DrawBitmap(bitmap, &dest, 1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
            } else draw_mark(pen, *item, selection);
        }
    }
    if (pending && pending->tool != Tool::Spotlight && pending->tool != Tool::SolidRedaction)
        draw_mark(pen, *pending, selection);
    // Draw solid masks last, even when a later effect samples the same area.
    for (size_t i = 0; i < document.marks().size(); ++i) {
        if (skip != i && document.marks()[i]->tool == Tool::SolidRedaction)
            draw_mark(pen, *document.marks()[i], selection);
    }
    if (pending && pending->tool == Tool::SolidRedaction) draw_mark(pen, *pending, selection);
    pen.target().PopAxisAlignedClip();
}

namespace {
bool render_tile(const Graphics& graphics, IWICImagingFactory& wic, const Image& source, Rect selection,
                 Rect tile, const Document& document, std::span<const SolidMask> masks,
                 const WatermarkLayout& watermark, Image& output, std::stop_token stop) {
    ComPtr<IWICBitmap> canvas;
    ComPtr<ID2D1RenderTarget> target;
    if (FAILED(wic.CreateBitmap(static_cast<UINT>(tile.width()), static_cast<UINT>(tile.height()),
                                GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &canvas))) return false;
    const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    if (FAILED(graphics.d2d->CreateWicBitmapRenderTarget(canvas.Get(), properties, &target))) return false;
    ComPtr<ID2D1Bitmap> bitmap;
    if (FAILED(target->CreateBitmap(D2D1::SizeU(tile.width(), tile.height()), source.row(tile.top) + tile.left,
        static_cast<UINT>(source.width() * sizeof(uint32_t)), D2D1::BitmapProperties(properties.pixelFormat, 96, 96), &bitmap))) return false;
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    Painter pen(*target.Get(), graphics);
    target->BeginDraw();
    target->Clear(color(0x00000000));
    target->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(-tile.left), static_cast<float>(-tile.top)));
    const auto destination = box(tile);
    target->DrawBitmap(bitmap.Get(), &destination, 1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    bool rendered = true;
    std::vector<Rect> spotlights;
    for (const auto& mark : document.marks()) {
        if (mark->tool == Tool::Spotlight) spotlights.push_back(mark->bounds());
    }
    if (!spotlights.empty()) draw_spotlights(pen, selection, spotlights);
    for (const auto& mark : document.marks()) {
        if (stop.stop_requested()) { rendered = false; break; }
        if (mark->tool == Tool::Spotlight || mark->tool == Tool::SolidRedaction) continue;
        if (!pixel_mask_tool(mark->tool)) {
            draw_mark(pen, *mark, selection);
            continue;
        }
        const auto bounds = intersect(mark->bounds(), source.bounds());
        const auto visible = intersect(bounds, tile);
        if (visible.empty()) continue;
        auto effect = make_bitmap(*target.Get(), effect_patch(source, *mark, bounds, visible, masks));
        // A missing pixel effect must fail export, especially when the mark hides sensitive text.
        if (!effect) { rendered = false; break; }
        target->DrawBitmap(effect.Get(), box(visible), 1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    }
    if (rendered) draw_watermark(pen, watermark, tile);
    if (FAILED(target->EndDraw()) || !rendered) return false;
    ComPtr<IWICBitmapLock> lock;
    UINT bytes{}, stride{};
    BYTE* data{};
    const WICRect area{0, 0, tile.width(), tile.height()};
    if (FAILED(canvas->Lock(&area, WICBitmapLockRead, &lock)) || FAILED(lock->GetStride(&stride)) ||
        FAILED(lock->GetDataPointer(&bytes, &data))) return false;
    for (int y = 0; y < tile.height(); ++y)
        std::memcpy(output.row(tile.top - selection.top + y) + tile.left - selection.left,
                    data + static_cast<size_t>(y) * stride, static_cast<size_t>(tile.width()) * sizeof(uint32_t));
    return true;
}
} // namespace

Image render_export(const Graphics& graphics, const Image& frozen, Rect selection, const Document& document,
                    const FinishStyle& style, std::stop_token stop) {
    selection = intersect(frozen.bounds(), selection);
    if (selection.empty() || stop.stop_requested()) return {};
    if (document.marks().empty() && style.watermark.empty()) {
        auto output = frozen.crop(selection);
        apply_rounding(output, style.radius);
        return output;
    }
    const auto wic = imaging_factory();
    if (!wic) return {};
    const auto watermark = layout_watermark(graphics, frozen, selection, style.watermark, style.radius);
    if (!style.watermark.empty() && !watermark.text) return {};
    Image result(selection.width(), selection.height());
    std::vector<SolidMask> masks;
    for (const auto& mark : document.marks())
        if (mark->tool == Tool::SolidRedaction) masks.push_back({mark->bounds(), mark->color});
    // Keep each WIC target within the Direct2D bitmap limit, including extra-wide collages.
    constexpr int tile_edge = 4096;
    for (int y = selection.top; y < selection.bottom; y += tile_edge) {
        for (int x = selection.left; x < selection.right; x += tile_edge) {
            const auto tile = intersect(selection, {x, y, x + tile_edge, y + tile_edge});
            if (stop.stop_requested() || !render_tile(graphics, *wic.Get(), frozen, selection, tile, document, masks, watermark, result, stop))
                return {};
        }
    }
    // Write whole physical pixels over all tiles without anti-aliased edges.
    apply_solid_masks(result, {selection.left, selection.top}, masks);
    apply_rounding(result, style.radius);
    return result;
}

} // namespace wsnip::win
