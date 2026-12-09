#pragma once

#include "core/image.hpp"

#include <functional>
#include <stop_token>

namespace wsnip {

enum class CollageLayout { Horizontal, Vertical, Grid };
enum class CollageAlignment { Fill, Center, Start };
enum class CollageAspect { Natural, Wide, Standard, Square, Portrait };
enum class CollageBackground { Gray, White, Dark, Gradient, Sunset, Mint, Dawn, Obsidian, Transparent, Custom };

struct CollageOptions {
    CollageLayout layout{CollageLayout::Horizontal};
    CollageAlignment alignment{CollageAlignment::Fill};
    CollageAspect aspect{CollageAspect::Natural};
    CollageBackground background{CollageBackground::Gray};
    uint32_t custom_background{0xfff4f6fau};
    int columns{2};
    int gap{24};
    int margin{32};
    int radius{14};
    bool shadow{true};
    bool operator==(const CollageOptions&) const = default;
};

inline constexpr size_t max_collage_items = 24;
inline constexpr int max_collage_edge = 16384;
inline constexpr uint64_t max_collage_pixels = 32ull * 1024 * 1024;

struct CollageTile {
    Rect crop;
    Rect destination;
    float radius{};
};

struct CollagePlan {
    Point size;
    std::vector<CollageTile> tiles;
    double scale{};
};

CollagePlan plan_collage(std::span<const Point> inputs, const CollageOptions& options, double export_scale);
CollagePlan plan_edited_collage(Point source, double source_scale, double export_scale);
CollagePlan fit_collage(const CollagePlan& plan, Point maximum);
using CollagePixels = std::function<Image(size_t index, Rect crop, Point size)>;
Image render_collage(const CollagePlan& plan, const CollageOptions& options, const CollagePixels& pixels,
                     std::stop_token stop = {});
// Samples a cropped rectangle without copying the original or a full-size crop.
void blend_collage_layer(Image& canvas, const Image& layer, Point origin, std::stop_token stop = {});
Image sample_collage_image(const Image& image, Rect crop, Point size, std::stop_token stop = {});

} // namespace wsnip
