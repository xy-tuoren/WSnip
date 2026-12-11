#include "core/collage.hpp"
#include "core/inspection_viewport.hpp"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>

using namespace wsnip;

namespace {
void check(bool condition, const char* message) {
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(EXIT_FAILURE);
}

CollageOptions plain() {
    CollageOptions options;
    options.alignment = CollageAlignment::Start;
    options.background = CollageBackground::Transparent;
    options.margin = 3;
    options.gap = 2;
    options.radius = 0;
    return options;
}

void geometry() {
    auto options = plain();
    constexpr std::array inputs{Point{64, 32}, Point{32, 64}, Point{16, 16}};
    const auto horizontal = plan_collage(inputs, options, 1);
    check(horizontal.size == Point{122, 70}, "Horizontal layout accounts for just the interior gaps");
    check(horizontal.tiles[0].destination == Rect{3, 3, 67, 35} &&
          horizontal.tiles[1].destination == Rect{69, 3, 101, 67} &&
          horizontal.tiles[2].destination == Rect{103, 3, 119, 19}, "Horizontal layout preserves the given order");
    options.layout = CollageLayout::Vertical;
    options.alignment = CollageAlignment::Center;
    const auto vertical = plan_collage(inputs, options, 2);
    check(vertical.size == Point{140, 244}, "Vertical export scales both edges by the same factor");
    check(vertical.tiles[1].destination == Rect{38, 74, 102, 202}, "Center alignment is perpendicular to the strip");
    options.layout = CollageLayout::Grid;
    options.alignment = CollageAlignment::Fill;
    options.aspect = CollageAspect::Wide;
    const auto grid = plan_collage(inputs, options, 1);
    check(std::abs(static_cast<double>(grid.size.x) / grid.size.y - 16.0 / 9) < 0.003, "Aspect setting pads the whole grid");
    check(grid.tiles[0].crop == Rect{16, 0, 48, 32} && grid.tiles[1].crop == Rect{0, 16, 32, 48},
          "Grid fill uses an undistorted center crop");
    check(grid.tiles[2].destination.left == grid.tiles[0].destination.left &&
          grid.tiles[2].destination.top > grid.tiles[1].destination.bottom, "Grid repeats the visual order on each new row");
    const auto preview = fit_collage(grid, {grid.size.x / 2, grid.size.y / 2});
    check(preview.size.x <= grid.size.x / 2 && preview.size.y <= grid.size.y / 2 &&
          preview.tiles[0].crop == grid.tiles[0].crop && preview.tiles[2].destination.width() == 60,
          "Preview scales the export canvas and keeps its crops");
    options.alignment = CollageAlignment::Start;
    const auto grid_fit = plan_collage(inputs, options, 1);
    check(grid_fit.tiles[0].crop == Rect{0, 0, 64, 32} && grid_fit.tiles[0].destination.height() == 60 &&
          grid_fit.tiles[0].destination.top == grid_fit.tiles[1].destination.top,
          "Grid start alignment keeps the whole image, aligned to the top");

    std::array<Point, max_collage_items> many;
    many.fill({3840, 2160});
    options.aspect = CollageAspect::Square;
    const auto square = plan_collage(many, options, 2);
    check(square.tiles.size() == many.size() && square.size.x == square.size.y &&
          static_cast<uint64_t>(square.size.x) * square.size.y <= max_collage_pixels && square.scale < 2,
          "Large square exports obey the pixel budget");
    options.layout = CollageLayout::Horizontal;
    options.aspect = CollageAspect::Natural;
    options.alignment = CollageAlignment::Fill;
    many.fill({std::numeric_limits<int>::max(), 1});
    const auto panorama = plan_collage(many, options, 2);
    check(panorama.size == Point{max_collage_edge, 1}, "Pathological aspect ratios obey the side limit without overflow");
    check(plan_collage(std::array{Point{}}, options, 1).tiles.empty(), "Empty sources are not renderable");
}

void full_size_viewport() {
    InspectionViewport view;
    view.resize({10, 10, 810, 610});
    view.load({2400, 1200});
    check(view.frame() == Rect{10, 110, 810, 510} && view.visible_source() == Rect{0, 0, 2400, 1200},
          "Fit shows every edge of the original");
    view.zoom(1, {210, 310});
    check(view.frame() == Rect{-390, -290, 2010, 910} && view.visible_source() == Rect{400, 300, 1200, 900} &&
          view.screen_rect(view.visible_source()) == view.stage(), "Actual size preserves the clicked pixel and half-open viewport");
    view.pan({9000, -9000});
    check(view.visible_source() == Rect{0, 600, 800, 1200}, "Panning reaches the first and last physical pixels");
    view.pan({-1, 1});
    check(view.visible_source() == Rect{1, 599, 801, 1199}, "Reversing a drag at a clamped edge moves immediately");
    view.resize({0, 0, 1200, 900});
    check(view.scale() == 1 && view.screen_rect(view.visible_source()) == view.stage(), "Resizing at 1:1 keeps physical pixels");
    view.load({27, 40000});
    view.zoom(1, view.center());
    check(view.visible_source().width() == 27 && view.visible_source().height() == 900, "Tall captures only need a visible slice");
    view.fit();
    check(view.visible_source() == Rect{0, 0, 27, 40000}, "Fit includes both ends beyond a GPU texture edge");
    view.load({4, 4});
    check(view.frame() == Rect{598, 448, 602, 452} && view.scale() == 1, "Small sources open without artificial enlargement");
}

void edited_output_geometry() {
    const auto rotated = plan_edited_collage({240, 540}, 0.5, 1);
    check(rotated.size == Point{480, 1080} && rotated.scale == 1 &&
          rotated.tiles.front().crop == Rect{0, 0, 240, 540}, "Edited export scales both axes from the saved crop or rotation");
    const auto reduced = plan_edited_collage({640, 480}, 2, 0.25);
    check(reduced.size == Point{80, 60}, "Edited collages can use the entire export scale range");
    const auto capped = plan_edited_collage({6000, 3000}, 0.5, 2);
    check(static_cast<uint64_t>(capped.size.x) * capped.size.y <= max_collage_pixels &&
          std::abs(capped.size.x / static_cast<double>(capped.size.y) - 2.0) < 0.001,
          "Pixel budgets scale the cropped result uniformly");
}

void pixels() {
    auto options = plain();
    options.gap = 1;
    options.margin = 1;
    constexpr std::array inputs{Point{4, 4}, Point{2, 4}};
    const auto plan = plan_collage(inputs, options, 1);
    const CollagePixels provider = [](size_t index, Rect crop, Point size) {
        check(crop.width() == size.x && crop.height() == size.y, "Native-sized tiles preserve the original pixel grid");
        return Image(size.x, size.y, index == 0 ? 0x80800000u : 0xff00ff00u);
    };
    const auto transparent = render_collage(plan, options, provider);
    check(transparent.row(0)[0] == 0 && transparent.row(1)[1] == 0x80800000u &&
          transparent.row(1)[5] == 0 && transparent.row(1)[6] == 0xff00ff00u, "Transparent export preserves order, gaps, and premultiplication");
    options.background = CollageBackground::White;
    options.shadow = false;
    const auto white = render_collage(plan, options, provider);
    check(white.row(1)[1] == 0xffff7f7fu, "Half-alpha pixels composite onto white with opaque alpha and unwrapped channels");
    options.background = CollageBackground::Transparent;
    options.radius = 30;
    const auto rounded = render_collage(plan_collage(std::array{Point{64, 64}}, options, 1), options,
        [](size_t, Rect, Point size) { return Image(size.x, size.y, 0xffffffffu); });
    check(rounded.row(1)[1] == 0 && rounded.row(32)[32] == 0xffffffffu, "Corner clipping preserves transparent corners");
    auto colors = options;
    colors.background = CollageBackground::Dawn;
    const auto dawn = render_collage(plan, colors, provider);
    check(dawn.row(0)[0] == 0xfffae0dbu && dawn.row(dawn.height() - 1)[dawn.width() - 1] == 0xffd6edfcu,
          "Gradient runs diagonally across the exported canvas");
    colors.background = CollageBackground::Custom;
    colors.custom_background = 0x0012a8ffu;
    auto custom = render_collage(plan, colors, provider);
    check(custom.row(0)[0] == 0xff12a8ffu, "Custom background keeps the selected color opaque");
    blend_collage_layer(custom, Image(2, 2, 0xffff0000u), {-1, -1});
    check(custom.row(0)[0] == 0xffff0000u && custom.row(0)[1] == 0xff12a8ffu,
          "An overlay stamp clips cleanly at the canvas boundary");
    std::stop_source stopped;
    stopped.request_stop();
    check(render_collage(plan, options, provider, stopped.get_token()).empty(), "Cancellation skips composition");
    Image sample(4, 4, 0xff123456u);
    sample.row(1)[1] = 0u;
    sample.row(1)[2] = 0x80800000u;
    const auto interpolated = sample_collage_image(sample, {1, 1, 3, 2}, {1, 1});
    check(interpolated.row(0)[0] == 0x40400000u, "Resampling honors crop offsets and interpolates premultiplied pixels");
}
} // namespace

int main() {
    geometry();
    edited_output_geometry();
    full_size_viewport();
    pixels();
}
