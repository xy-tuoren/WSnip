#include "core/hdr_tone_map.hpp"

#include <array>
#include <cmath>
#include <cstring>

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

float opacity(uint16_t sample) {
    if (sample >= half_infinity) return 0.0f;
    if (sample >= 0x3c00) return 1.0f;
    return positive_half(sample);
}

float highlight_factor(float peak) {
    if (peak <= shoulder_start) return 1.0f;
    constexpr float headroom = 1.0f - shoulder_start;
    const auto excess = peak - shoulder_start;
    const auto mapped = shoulder_start + headroom * excess / (headroom + excess);
    return mapped / peak;
}

uint8_t srgb(float linear) {
    linear = std::min(linear, 1.0f);
    const auto encoded = linear <= 0.0031308f ? 12.92f * linear : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
    return static_cast<uint8_t>(encoded * 255.0f + 0.5f);
}

bool has_highlights(std::span<const std::byte> source, size_t pitch, Point size, uint16_t threshold,
                    std::span<const float> table, bool preserve_alpha) {
    for (int y = 0; y < size.y; ++y) {
        const auto* row = source.data() + static_cast<size_t>(y) * pitch;
        if (!preserve_alpha) {
            // Reduce one row at a time so the compiler can vectorize the opaque monitor scan.
            uint16_t row_peak = 0;
            for (int x = 0; x < size.x; ++x) {
                const auto pixel = read_pixel(row, static_cast<size_t>(x));
                row_peak = std::max({row_peak, pixel.red, pixel.green, pixel.blue});
            }
            if (row_peak >= threshold) return true;
            continue;
        }
        for (int x = 0; x < size.x; ++x) {
            const auto pixel = read_pixel(row, static_cast<size_t>(x));
            const auto peak = std::max({pixel.red, pixel.green, pixel.blue});
            if (pixel.alpha == 0x3c00) {
                if (peak >= threshold) return true;
            } else {
                const auto alpha = opacity(pixel.alpha);
                if (alpha > 0.0f && table[peak] > highlight_threshold * alpha) return true;
            }
        }
    }
    return false;
}

const auto& srgb_lookup() {
    static const auto lookup = [] {
        std::array<uint8_t, srgb_steps + 1> values{};
        for (size_t i = 0; i < values.size(); ++i) values[i] = srgb(static_cast<float>(i) / srgb_steps);
        return values;
    }();
    return lookup;
}

uint32_t bgra(uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha = 255) {
    return (static_cast<uint32_t>(alpha) << 24) | (static_cast<uint32_t>(red) << 16) |
           (static_cast<uint32_t>(green) << 8) | blue;
}

} // namespace

struct ScrgbToneMapper::Tables {
    std::array<float, half_infinity> linear{};
    std::array<float, half_infinity> factors{};
    // The other half-float bit patterns (negative, infinite or NaN) all encode to black.
    std::array<uint8_t, 1u << 16> encoded{};
    uint16_t threshold = half_infinity;
};

ScrgbToneMapper::ScrgbToneMapper(float sdr_white) {
    if (!std::isfinite(sdr_white) || sdr_white < 0.01f || sdr_white > 125.0f) return;
    tables_ = std::make_unique<Tables>();
    const auto relative = 1.0f / sdr_white;
    for (uint16_t code = 0; code < half_infinity; ++code) {
        const auto linear = positive_half(code) * relative;
        tables_->linear[code] = linear;
        tables_->encoded[code] = srgb(linear);
        tables_->factors[code] = highlight_factor(linear);
        if (tables_->threshold == half_infinity && linear > highlight_threshold) tables_->threshold = code;
    }
}

ScrgbToneMapper::~ScrgbToneMapper() = default;

bool ScrgbToneMapper::map(std::span<const std::byte> source, size_t source_pitch, std::span<std::byte> destination,
                        size_t destination_pitch, Point size, ScrgbAlpha alpha_mode, ScrgbShoulder shoulder) const {
    if (!tables_ || size.x <= 0 || size.y <= 0) return false;
    const auto rows_fit = [size](size_t capacity, size_t pitch, size_t pixel_bytes) {
        const auto row_bytes = static_cast<size_t>(size.x) * pixel_bytes;
        return pitch >= row_bytes && capacity >= row_bytes && (capacity - row_bytes) / pitch >= static_cast<size_t>(size.y - 1);
    };
    if (!rows_fit(source.size(), source_pitch, sizeof(HalfPixel)) ||
        !rows_fit(destination.size(), destination_pitch, sizeof(uint32_t))) return false;

    const auto& table = tables_->linear;
    const auto& channel = tables_->encoded;
    const bool preserve_alpha = alpha_mode == ScrgbAlpha::Premultiplied;
    const bool compress = shoulder == ScrgbShoulder::Fixed ||
        has_highlights(source, source_pitch, size, tables_->threshold, table, preserve_alpha);
    if (!compress && !preserve_alpha) {
        // No per-pixel alpha or shoulder calculation for an ordinary opaque monitor frame.
        for (int y = 0; y < size.y; ++y) {
            const auto* row = source.data() + static_cast<size_t>(y) * source_pitch;
            auto* output = destination.data() + static_cast<size_t>(y) * destination_pitch;
            for (int x = 0; x < size.x; ++x) {
                HalfPixel pixel;
                std::memcpy(&pixel, row + static_cast<size_t>(x) * sizeof(pixel), sizeof(pixel));
                const auto value = bgra(channel[pixel.red], channel[pixel.green], channel[pixel.blue]);
                std::memcpy(output + static_cast<size_t>(x) * sizeof(value), &value, sizeof(value));
            }
        }
        return true;
    }
    const auto* encoded = srgb_lookup().data();
    const auto quantize = [encoded](float linear) {
        return encoded[static_cast<size_t>(std::min(linear, 1.0f) * srgb_steps + 0.5f)];
    };

    for (int y = 0; y < size.y; ++y) {
        const auto* row = source.data() + static_cast<size_t>(y) * source_pitch;
        auto* output = destination.data() + static_cast<size_t>(y) * destination_pitch;
        for (int x = 0; x < size.x; ++x) {
            const auto pixel = read_pixel(row, static_cast<size_t>(x));
            const float alpha = preserve_alpha ? opacity(pixel.alpha) : 1.0f;
            uint32_t mapped_pixel{};
            if (alpha > 0.0f) {
                const float red = table[pixel.red];
                const float green = table[pixel.green];
                const float blue = table[pixel.blue];
                // Half floats carry linear premultiplied RGB. The SDR conversion and highlight
                // shoulder operate on the color independently of the window edge opacity.
                const auto peak = std::max({pixel.red, pixel.green, pixel.blue});
                float scale = 1.0f;
                if (alpha == 1.0f) {
                    if (compress) scale = tables_->factors[peak];
                } else {
                    scale = 1.0f / alpha;
                    if (compress) scale *= highlight_factor(table[peak] * scale);
                }
                if (alpha == 1.0f && scale == 1.0f) {
                    mapped_pixel = bgra(channel[pixel.red], channel[pixel.green], channel[pixel.blue]);
                } else {
                    const auto premultiply = [&](float linear) {
                        return static_cast<uint8_t>(quantize(linear * scale) * alpha + 0.5f);
                    };
                    mapped_pixel = bgra(premultiply(red), premultiply(green), premultiply(blue),
                                        static_cast<uint8_t>(alpha * 255.0f + 0.5f));
                }
            }
            std::memcpy(output + static_cast<size_t>(x) * sizeof(mapped_pixel), &mapped_pixel, sizeof(mapped_pixel));
        }
    }
    return true;
}

bool tone_map_scrgb(std::span<const std::byte> source, size_t source_pitch, std::span<std::byte> destination,
                    size_t destination_pitch, Point size, float sdr_white, ScrgbAlpha alpha_mode) {
    return ScrgbToneMapper(sdr_white).map(source, source_pitch, destination, destination_pitch, size,
                                        alpha_mode, ScrgbShoulder::Adaptive);
}

} // namespace wsnip
