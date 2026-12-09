#include "core/window_shadow.hpp"

namespace wsnip {
namespace {

constexpr int sample_step = 4;

unsigned sample_alpha(const Image& mask, int x, int y) {
    const int sx = std::max(0, x - sample_step / 2);
    const int sy = std::max(0, y - sample_step / 2);
    const auto row = mask.row(sy / sample_step) + sx / sample_step;
    const auto next = row + mask.width();
    const unsigned u = sx % sample_step;
    const unsigned v = sy % sample_step;
    const auto lerp = [u](const uint32_t* pixels) { return (sample_step - u) * (pixels[0] >> 24) + u * (pixels[1] >> 24); };
    return ((sample_step - v) * lerp(row) + v * lerp(next)) / (sample_step * sample_step);
}

} // namespace

WindowShadow add_window_shadow(const Image& source, int dpi, std::stop_token stop) {
    if (source.empty() || stop.stop_requested()) return {};
    const int scale = std::clamp(dpi, 96, 480);
    const int radius = std::max(1, (2 * scale + 48) / 96);
    const int drop = radius * sample_step;
    const int pad = (3 * radius + 2) * sample_step;
    const int width = source.width() + 2 * pad;
    const int height = source.height() + 2 * pad + drop;
    if (static_cast<uint64_t>(width) * height > Image::max_pixels) return {};

    // The soft shadow needs only a quarter resolution alpha mask. Leave an
    // extra sample at the far edges so bilinear interpolation stays in bounds.
    Image mask((width + sample_step - 1) / sample_step + 1, (height + sample_step - 1) / sample_step + 1, 0);
    for (int y = 0; y < source.height(); y += sample_step) {
        if (stop.stop_requested()) return {};
        auto* out = mask.row((pad + drop + y) / sample_step) + pad / sample_step;
        const int bottom = std::min(y + sample_step, source.height());
        for (int x = 0; x < source.width(); x += sample_step) {
            const int right = std::min(x + sample_step, source.width());
            unsigned alpha = 0;
            for (int row = y; row < bottom; ++row)
                for (int column = x; column < right; ++column) alpha += source.row(row)[column] >> 24;
            *out++ = (alpha / (sample_step * sample_step)) << 24;
        }
    }
    auto softened = blur(mask, mask.bounds(), radius);
    mask = {};
    if (stop.stop_requested()) return {};

    Image image(width, height, 0);
    for (int y = 0; y < height; ++y) {
        if (stop.stop_requested()) return {};
        const auto* in = y >= pad && y < pad + source.height() ? source.row(y - pad) : nullptr;
        auto* out = image.row(y);
        for (int x = 0; x < width; ++x) {
            const auto pixel = in && x >= pad && x < pad + source.width() ? in[x - pad] : 0u;
            const auto alpha = pixel >> 24;
            if (alpha == 255) { out[x] = pixel; continue; }
            const auto shadow = (sample_alpha(softened, x, y) * 118u + 127u) / 255u;
            const auto blended_alpha = alpha + ((255u - alpha) * shadow + 127u) / 255u;
            // Compositing over premultiplied black changes only alpha.
            out[x] = (alpha ? pixel & 0xffffffu : 0u) | (blended_alpha << 24);
        }
    }
    return {std::move(image), {pad, pad}};
}

} // namespace wsnip
