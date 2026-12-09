#include "core/collage.hpp"

#include <cmath>

namespace wsnip {
namespace {
constexpr double reference_edge = 2400;

struct Placement {
    double x{}, y{}, width{}, height{};
    Rect crop;
};

struct Geometry {
    double width{}, height{};
    std::vector<Placement> tiles;
};

template<class F>
double median(std::span<const Point> inputs, F value) {
    std::array<double, max_collage_items> values{};
    std::transform(inputs.begin(), inputs.end(), values.begin(), value);
    const auto mid = values.begin() + inputs.size() / 2;
    std::nth_element(values.begin(), mid, values.begin() + inputs.size());
    return *mid;
}

Rect cover_crop(Point source, double ratio) {
    const auto width = std::clamp(static_cast<int>(std::lround(std::min<double>(source.x, source.y * ratio))), 1, source.x);
    const auto height = std::clamp(static_cast<int>(std::lround(std::min<double>(source.y, source.x / ratio))), 1, source.y);
    const int x = (source.x - width) / 2, y = (source.y - height) / 2;
    return {x, y, x + width, y + height};
}

Geometry strip(std::span<const Point> inputs, const CollageOptions& options, double gap, double margin) {
    const bool horizontal = options.layout == CollageLayout::Horizontal;
    const auto cross = [=](Point p) { return horizontal ? p.y : p.x; };
    const bool uniform = options.alignment == CollageAlignment::Fill;
    double long_edge = 1, cross_edge = 1;
    for (const auto p : inputs) {
        long_edge = std::max<double>(long_edge, std::max(p.x, p.y));
        cross_edge = std::max<double>(cross_edge, cross(p));
    }
    const auto shrink = std::min(1.0, reference_edge / long_edge);
    const auto span = uniform ? std::clamp(median(inputs, cross), 64.0, reference_edge) : cross_edge * shrink;
    Geometry geometry;
    double cursor = margin;
    for (const auto p : inputs) {
        const auto factor = uniform ? span / cross(p) : shrink;
        const double width = p.x * factor, height = p.y * factor;
        const double cross_size = horizontal ? height : width;
        const double offset = options.alignment == CollageAlignment::Center ? (span - cross_size) / 2 : 0;
        geometry.tiles.push_back({horizontal ? cursor : margin + offset, horizontal ? margin + offset : cursor,
                                  width, height, {0, 0, p.x, p.y}});
        cursor += (horizontal ? width : height) + gap;
    }
    const double length = cursor - gap + margin;
    const double breadth = span + 2 * margin;
    geometry.width = horizontal ? length : breadth;
    geometry.height = horizontal ? breadth : length;
    return geometry;
}

Geometry grid(std::span<const Point> inputs, const CollageOptions& options, double gap, double margin) {
    const auto columns = std::min(static_cast<int>(inputs.size()), std::clamp(options.columns, 2, 4));
    const auto rows = (static_cast<int>(inputs.size()) + columns - 1) / columns;
    const double width = std::clamp(median(inputs, [](Point p) { return p.x; }), 120.0, reference_edge / columns);
    const double ratio = std::clamp(median(inputs, [](Point p) { return static_cast<double>(p.y) / p.x; }), 0.45, 1.8);
    const double height = std::max(80.0, std::round(width * ratio));
    Geometry geometry{2 * margin + columns * width + (columns - 1) * gap,
                      2 * margin + rows * height + (rows - 1) * gap, {}};
    for (size_t i = 0; i != inputs.size(); ++i) {
        const auto p = inputs[i];
        const double x = margin + (i % columns) * (width + gap);
        const double y = margin + (i / columns) * (height + gap);
        if (options.alignment == CollageAlignment::Fill) {
            geometry.tiles.push_back({x, y, width, height, cover_crop(p, width / height)});
        } else {
            const auto scale = std::min(width / p.x, height / p.y);
            const double w = p.x * scale, h = p.y * scale;
            const double top = options.alignment == CollageAlignment::Center ? y + (height - h) / 2 : y;
            geometry.tiles.push_back({x + (width - w) / 2, top, w, h, {0, 0, p.x, p.y}});
        }
    }
    return geometry;
}

void pad_aspect(Geometry& geometry, CollageAspect aspect) {
    if (aspect == CollageAspect::Natural) return;
    double ratio = 1;
    switch (aspect) {
    case CollageAspect::Wide: ratio = 16.0 / 9; break;
    case CollageAspect::Standard: ratio = 4.0 / 3; break;
    case CollageAspect::Portrait: ratio = 9.0 / 16; break;
    default: break;
    }
    const double width = std::max(geometry.width, geometry.height * ratio);
    const double height = std::max(geometry.height, geometry.width / ratio);
    for (auto& tile : geometry.tiles) {
        tile.x += (width - geometry.width) / 2;
        tile.y += (height - geometry.height) / 2;
    }
    geometry.width = width;
    geometry.height = height;
}

Rect pixel_rect(double x, double y, double w, double h, double scale, Point output) {
    const auto pixel = [=](double value) { return static_cast<int>(std::lround(value * scale)); };
    const auto left = std::clamp(pixel(x), 0, output.x - 1);
    const auto top = std::clamp(pixel(y), 0, output.y - 1);
    return {left, top, std::clamp(pixel(x + w), left + 1, output.x), std::clamp(pixel(y + h), top + 1, output.y)};
}

uint32_t multiply_alpha(uint32_t pixel, unsigned alpha) {
    // Process RB and AG in separate 16-bit lanes.
    const auto rb = ((pixel & 0xff00ffu) * alpha + 0x800080u) >> 8;
    const auto ag = (((pixel >> 8) & 0xff00ffu) * alpha + 0x800080u) & 0xff00ff00u;
    return (rb & 0xff00ffu) | ag;
}

uint32_t over(uint32_t pixels, uint32_t background) {
    const auto alpha = pixels >> 24;
    if (!alpha) return background;
    if (alpha == 255 || !background) return pixels;
    const auto round_divide_255 = [](uint32_t lanes) {
        lanes += 0x800080u;
        return ((lanes + ((lanes >> 8) & 0xff00ffu)) >> 8) & 0xff00ffu;
    };
    const auto inverse = 255 - alpha;
    const auto rb = round_divide_255((background & 0xff00ffu) * inverse);
    const auto ag = round_divide_255(((background >> 8) & 0xff00ffu) * inverse);
    return pixels + (rb | (ag << 8));
}

float corner_distance(float x, float y, Rect box, float radius) {
    const auto dx = std::max({box.left + radius - x, x - (box.right - radius), 0.f});
    const auto dy = std::max({box.top + radius - y, y - (box.bottom - radius), 0.f});
    if (dx == 0 || dy == 0) return std::max(dx, dy) - radius;
    return std::sqrt(dx * dx + dy * dy) - radius;
}

bool draw_shadow(Image& canvas, const CollageTile& tile, const CollagePlan& plan, std::stop_token stop) {
    const auto blur = static_cast<float>(12 * plan.scale);
    if (blur < 1) return true;
    const auto shadow = tile.destination.offset(0, static_cast<int>(std::lround(4 * plan.scale)));
    const auto extent = intersect(canvas.bounds(), shadow.inflated(static_cast<int>(std::ceil(blur))));
    for (int y = extent.top; y < extent.bottom; ++y) {
        if (stop.stop_requested()) return false;
        auto* out = canvas.row(y);
        const auto horizontal_span = [&](int left, int right) {
            for (int x = left; x < right; ++x) {
                const auto distance = corner_distance(x + 0.5f, y + 0.5f, shadow, tile.radius);
                const auto strength = std::clamp(1.f - distance / blur, 0.f, 1.f);
                out[x] = over(static_cast<uint32_t>(strength * strength * 38) << 24, out[x]);
            }
        };
        const int corner = static_cast<int>(std::ceil(tile.radius)) + 1;
        const auto& face = tile.destination;
        if (y >= face.top + corner && y < face.bottom - corner && face.width() > 2 * corner) {
            horizontal_span(extent.left, face.left + corner);
            horizontal_span(face.right - corner, extent.right);
        } else {
            horizontal_span(extent.left, extent.right);
        }
    }
    return true;
}

bool draw_tile(Image& canvas, const Image& sampled, const CollageTile& tile, std::stop_token stop) {
    const auto r = tile.destination;
    for (int y = 0; y < r.height(); ++y) {
        if (stop.stop_requested()) return false;
        auto* dest = canvas.row(r.top + y) + r.left;
        const auto* src = sampled.row(y);
        const bool corner_row = y < tile.radius || y >= r.height() - tile.radius;
        for (int x = 0; x < r.width(); ++x) {
            auto pixel = src[x];
            if (corner_row && (x < tile.radius || x >= r.width() - tile.radius)) {
                const auto distance = corner_distance(r.left + x + 0.5f, r.top + y + 0.5f, r, tile.radius);
                const auto coverage = static_cast<unsigned>(std::clamp(0.5f - distance, 0.f, 1.f) * 256);
                pixel = multiply_alpha(pixel, coverage);
            }
            dest[x] = over(pixel, dest[x]);
        }
    }
    return true;
}

uint32_t mix(uint32_t a, uint32_t b, unsigned weight) {
    const auto rb = (((a & 0xff00ffu) * (256 - weight) + (b & 0xff00ffu) * weight + 0x800080u) >> 8) & 0xff00ffu;
    const auto ag = ((((a >> 8) & 0xff00ffu) * (256 - weight) + ((b >> 8) & 0xff00ffu) * weight + 0x800080u)) & 0xff00ff00u;
    return rb | ag;
}
CollagePlan capped_canvas(double width, double height, double requested_scale) {
    const auto scale = std::min({requested_scale, max_collage_edge / width, max_collage_edge / height,
                                 std::sqrt(max_collage_pixels / (width * height))});
    auto size_at_scale = [&](double s) {
        return Point{std::max(1, static_cast<int>(std::lround(width * s))),
                     std::max(1, static_cast<int>(std::lround(height * s)))};
    };
    CollagePlan result{size_at_scale(scale), {}, scale};
    if (static_cast<uint64_t>(result.size.x) * result.size.y > max_collage_pixels) {
        // Reserve half a pixel on each edge before rounding the constrained size.
        result.scale *= 1 - 0.501 / std::min(result.size.x, result.size.y);
        result.size = size_at_scale(result.scale);
    }
    return result;
}
} // namespace

CollagePlan plan_collage(std::span<const Point> inputs, const CollageOptions& options, double export_scale) {
    if (inputs.empty() || inputs.size() > max_collage_items || !std::isfinite(export_scale) ||
        std::ranges::any_of(inputs, [](Point p) { return p.x <= 0 || p.y <= 0; })) return {};
    const double gap = std::clamp(options.gap, 0, 120), margin = std::clamp(options.margin, 0, 160);
    auto geometry = options.layout == CollageLayout::Grid ? grid(inputs, options, gap, margin) : strip(inputs, options, gap, margin);
    pad_aspect(geometry, options.aspect);
    auto result = capped_canvas(geometry.width, geometry.height, std::clamp(export_scale, 0.25, 2.0));
    for (const auto& tile : geometry.tiles) {
        const auto bounds = pixel_rect(tile.x, tile.y, tile.width, tile.height, result.scale, result.size);
        const auto radius = static_cast<float>(std::min<double>(std::clamp(options.radius, 0, 64) * result.scale,
                                                               std::min(bounds.width(), bounds.height()) / 4.0));
        result.tiles.push_back({tile.crop, bounds, radius});
    }
    return result;
}

CollagePlan plan_edited_collage(Point source, double source_scale, double export_scale) {
    if (source.x <= 0 || source.y <= 0 || !std::isfinite(source_scale) || source_scale <= 0 || !std::isfinite(export_scale)) return {};
    auto result = capped_canvas(source.x, source.y, std::clamp(export_scale, 0.25, 2.0) / source_scale);
    result.scale *= source_scale;
    result.tiles.push_back({{0, 0, source.x, source.y}, {0, 0, result.size.x, result.size.y}, 0});
    return result;
}

CollagePlan fit_collage(const CollagePlan& plan, Point maximum) {
    if (plan.size.x <= 0 || plan.size.y <= 0 || maximum.x <= 0 || maximum.y <= 0) return {};
    const auto scale = std::min({1.0, static_cast<double>(maximum.x) / plan.size.x, static_cast<double>(maximum.y) / plan.size.y});
    if (scale == 1) return plan;
    CollagePlan result{{std::max(1, static_cast<int>(std::lround(plan.size.x * scale))),
                        std::max(1, static_cast<int>(std::lround(plan.size.y * scale)))}, {}, plan.scale * scale};
    for (const auto& tile : plan.tiles) {
        const auto r = tile.destination;
        result.tiles.push_back({tile.crop, pixel_rect(r.left, r.top, r.width(), r.height(), scale, result.size),
                                static_cast<float>(tile.radius * scale)});
    }
    return result;
}

Image render_collage(const CollagePlan& plan, const CollageOptions& options, const CollagePixels& pixels, std::stop_token stop) {
    if (stop.stop_requested() || plan.tiles.empty() || plan.size.x <= 0 || plan.size.y <= 0 ||
        plan.size.x > max_collage_edge || plan.size.y > max_collage_edge ||
        static_cast<uint64_t>(plan.size.x) * plan.size.y > max_collage_pixels) return {};
    const Rect canvas{0, 0, plan.size.x, plan.size.y};
    for (const auto& tile : plan.tiles) {
        if (tile.destination.empty() || intersect(tile.destination, canvas) != tile.destination) return {};
    }
    constexpr std::array backgrounds{0xfff4f6fau, 0xffffffffu, 0xff181a20u};
    constexpr std::array gradients{
        std::array{0xff5754e0u, 0xff299ef0u, 0xff9973f2u},
        std::array{0xfff25c75u, 0xfffa8a52u, 0xfff5bd57u},
        std::array{0xff0fa88fu, 0xff1aa3d6u, 0xff4775ebu},
        std::array{0xfffae0dbu, 0xffe3defau, 0xffd6edfcu},
        std::array{0xff141a26u, 0xff21304du, 0xff2e2647u},
    };
    const auto style = static_cast<size_t>(options.background);
    const bool gradient = style >= backgrounds.size() && style < backgrounds.size() + gradients.size();
    const auto background = options.background == CollageBackground::Custom ? options.custom_background | 0xff000000u :
        style < backgrounds.size() ? backgrounds[style] : gradient ? gradients[style - backgrounds.size()][0] : 0;
    Image result(plan.size.x, plan.size.y, background);
    if (gradient) {
        const auto& colors = gradients[style - backgrounds.size()];
        const int64_t width = result.width() - 1, height = result.height() - 1;
        const auto denominator = std::max(int64_t{1}, width * width + height * height);
        for (int y = 0; y < result.height(); ++y) {
            if (stop.stop_requested()) return {};
            auto* row = result.row(y);
            for (int x = 0; x < result.width(); ++x) {
                const auto weight = static_cast<unsigned>((x * width + y * height) * 512 / denominator);
                row[x] = weight <= 256 ? mix(colors[0], colors[1], weight) : mix(colors[1], colors[2], weight - 256);
            }
        }
    }
    if (options.shadow && background) {
        for (const auto& tile : plan.tiles) if (!draw_shadow(result, tile, plan, stop)) return {};
    }
    for (size_t i = 0; i < plan.tiles.size(); ++i) {
        const auto& tile = plan.tiles[i];
        const auto bounds = tile.destination;
        if (stop.stop_requested()) return {};
        const auto sampled = pixels(i, tile.crop, {bounds.width(), bounds.height()});
        if (sampled.empty() || sampled.width() != bounds.width() || sampled.height() != bounds.height() ||
            !draw_tile(result, sampled, tile, stop)) return {};
    }
    return result;
}

void blend_collage_layer(Image& canvas, const Image& layer, Point origin, std::stop_token stop) {
    if (canvas.empty() || layer.empty()) return;
    const auto extent = intersect(canvas.bounds(), layer.bounds().offset(origin.x, origin.y));
    for (int y = extent.top; y < extent.bottom; ++y) {
        if (stop.stop_requested()) return;
        const auto* src = layer.row(y - origin.y);
        auto* dest = canvas.row(y);
        for (int x = extent.left; x < extent.right; ++x) dest[x] = over(src[x - origin.x], dest[x]);
    }
}

Image sample_collage_image(const Image& image, Rect crop, Point size, std::stop_token stop) {
    if (stop.stop_requested() || crop.empty() || intersect(crop, image.bounds()) != crop ||
        size.x <= 0 || size.y <= 0 || static_cast<uint64_t>(size.x) * size.y > max_collage_pixels) return {};
    if (size == Point{crop.width(), crop.height()}) return image.crop(crop);
    Image sampled(size.x, size.y);
    struct Tap { int a, b; unsigned mix; };
    const auto taps = [](int position, int length, int target) {
        // Align pixel centers and clamp the two taps at the cropped edge.
        const auto offset = std::clamp((2ll * position + 1) * length * 128 / target - 128, 0ll, (length - 1ll) * 256);
        const auto first = static_cast<int>(offset / 256);
        return Tap{first, std::min(first + 1, length - 1), static_cast<unsigned>(offset % 256)};
    };
    std::vector<Tap> columns;
    columns.reserve(size.x);
    for (int x = 0; x < size.x; ++x) columns.push_back(taps(x, crop.width(), size.x));
    for (int y = 0; y < size.y; ++y) {
        if (stop.stop_requested()) return {};
        const auto ty = taps(y, crop.height(), size.y);
        const auto* top = image.row(crop.top + ty.a) + crop.left;
        const auto* bottom = image.row(crop.top + ty.b) + crop.left;
        auto* dest = sampled.row(y);
        for (int x = 0; x < size.x; ++x) {
            const auto tx = columns[x];
            dest[x] = mix(mix(top[tx.a], top[tx.b], tx.mix), mix(bottom[tx.a], bottom[tx.b], tx.mix), ty.mix);
        }
    }
    return sampled;
}

} // namespace wsnip
