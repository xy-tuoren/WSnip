#include "core/hdr_tone_map.hpp"

#include <array>
#include <cmath>
#include <cstring>
#include <vector>

namespace wsnip {
namespace {

constexpr uint16_t half_infinity = 0x7c00;
constexpr float highlight_threshold = 1.03f;
constexpr float shoulder_start = 0.78f;
constexpr size_t srgb_steps = 16384;

struct HalfPixel {
    uint16_t red, green, blue, alpha;
};
static_assert(sizeof(HalfPixel) == 8);

HalfPixel read_pixel(const std::byte* source, size_t index) {
    HalfPixel pixel;
    std::memcpy(&pixel, source + index * sizeof(pixel), sizeof(pixel));
    // Negative channels are outside the output gamut. Non-finite samples have no display value.
    if (pixel.red >= half_infinity) pixel.red = 0;
    if (pixel.green >= half_infinity) pixel.green = 0;
    if (pixel.blue >= half_infinity) pixel.blue = 0;
    return pixel;
}

float positive_half(uint16_t sample) {
    const int exponent = sample >> 10;
    const int fraction = sample & 0x3ff;
    if (!exponent) return static_cast<float>(fraction) * 0x1p-24f;
    return std::ldexp(static_cast<float>(1024 + fraction), exponent - 25);
}

uint8_t srgb(float linear) {
    linear = std::min(linear, 1.0f);
    const auto encoded = linear <= 0.0031308f ? 12.92f * linear : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
    return static_cast<uint8_t>(encoded * 255.0f + 0.5f);
}

struct ToneTable {
    float linear;
    uint8_t encoded;
};

bool has_highlights(std::span<const std::byte> source, size_t pitch, Rect area, uint16_t threshold) {
    for (int y = 0; y < area.height(); ++y) {
        const auto* row = source.data() + static_cast<size_t>(y) * pitch;
        for (int x = 0; x < area.width(); ++x) {
            const auto pixel = read_pixel(row, static_cast<size_t>(x));
            if (std::max({pixel.red, pixel.green, pixel.blue}) >= threshold) return true;
        }
    }
    return false;
}

uint32_t rgb(uint8_t red, uint8_t green, uint8_t blue) {
    return 0xff000000u | (static_cast<uint32_t>(red) << 16) | (static_cast<uint32_t>(green) << 8) | blue;
}

} // namespace

bool tone_map_scrgb(std::span<const std::byte> source, size_t pitch, float sdr_white, Image& image, Rect area) {
    if (area.empty() || intersect(area, image.bounds()) != area || !std::isfinite(sdr_white) ||
        sdr_white < 0.01f || sdr_white > 125.0f) return false;
    const auto row_bytes = static_cast<size_t>(area.width()) * sizeof(HalfPixel);
    if (pitch < row_bytes || source.size() < row_bytes ||
        (source.size() - row_bytes) / pitch < static_cast<size_t>(area.height() - 1)) return false;

    std::vector<ToneTable> table(half_infinity);
    uint16_t threshold = half_infinity;
    const auto relative = 1.0f / sdr_white;
    for (uint16_t code = 0; code < half_infinity; ++code) {
        const auto linear = positive_half(code) * relative;
        table[code] = {linear, srgb(linear)};
        if (threshold == half_infinity && linear > highlight_threshold) threshold = code;
    }
    // Desktop apps made of SDR pixels retain their full tonal range. Reserve
    // room near white only when the captured crop actually contains highlights.
    const bool compress = has_highlights(source, pitch, area, threshold);
    std::array<uint8_t, srgb_steps + 1> compressed{};
    if (compress) {
        for (size_t i = 0; i <= srgb_steps; ++i) compressed[i] = srgb(static_cast<float>(i) / srgb_steps);
    }
    const auto quantize = [&compressed](float linear) {
        return compressed[static_cast<size_t>(std::min(linear, 1.0f) * srgb_steps + 0.5f)];
    };

    for (int y = 0; y < area.height(); ++y) {
        const auto* row = source.data() + static_cast<size_t>(y) * pitch;
        auto* output = image.row(area.top + y) + area.left;
        for (int x = 0; x < area.width(); ++x) {
            const auto pixel = read_pixel(row, static_cast<size_t>(x));
            const auto& red = table[pixel.red];
            const auto& green = table[pixel.green];
            const auto& blue = table[pixel.blue];
            const auto peak = std::max({red.linear, green.linear, blue.linear});
            if (!compress || peak <= shoulder_start) {
                output[x] = rgb(red.encoded, green.encoded, blue.encoded);
                continue;
            }
            constexpr float headroom = 1.0f - shoulder_start;
            const auto excess = peak - shoulder_start;
            const auto mapped = shoulder_start + headroom * excess / (headroom + excess);
            const auto scale = mapped / peak;
            output[x] = rgb(quantize(red.linear * scale), quantize(green.linear * scale), quantize(blue.linear * scale));
        }
    }
    return true;
}

} // namespace wsnip
