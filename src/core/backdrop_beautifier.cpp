#include "core/backdrop_beautifier.hpp"

#include <algorithm>
#include <cmath>

namespace wsnip {
namespace {

uint32_t pack_bgra(unsigned r, unsigned g, unsigned b, unsigned a) {
    return (a << 24) | (r << 16) | (g << 8) | b;
}

uint32_t premultiply_rgb(unsigned r, unsigned g, unsigned b, unsigned a) {
    const auto pm = [a](unsigned c) { return (c * a + 127u) / 255u; };
    return pack_bgra(pm(r), pm(g), pm(b), a);
}

uint32_t multiply_alpha(uint32_t pixel, unsigned alpha) {
    const auto rb = ((pixel & 0xff00ffu) * alpha + 0x800080u) >> 8;
    const auto ag = (((pixel >> 8) & 0xff00ffu) * alpha + 0x800080u) & 0xff00ff00u;
    return (rb & 0xff00ffu) | ag;
}

uint32_t over(uint32_t fg, uint32_t bg) {
    const auto alpha = fg >> 24;
    if (!alpha) return bg;
    if (alpha == 255 || !bg) return fg;
    const auto round_div_255 = [](uint32_t lanes) {
        lanes += 0x800080u;
        return ((lanes + ((lanes >> 8) & 0xff00ffu)) >> 8) & 0xff00ffu;
    };
    const auto inv = 255u - alpha;
    const auto rb = round_div_255((bg & 0xff00ffu) * inv);
    const auto ag = round_div_255(((bg >> 8) & 0xff00ffu) * inv);
    return fg + (rb | (ag << 8));
}

uint32_t lerp_stop(uint32_t a, uint32_t b, double t) {
    const auto ch = [t](uint32_t c0, uint32_t c1, int shift) {
        const double v0 = static_cast<double>((c0 >> shift) & 0xffu);
        const double v1 = static_cast<double>((c1 >> shift) & 0xffu);
        return static_cast<unsigned>(std::clamp(std::lround(v0 + (v1 - v0) * t), 0l, 255l));
    };
    return pack_bgra(ch(a, b, 16), ch(a, b, 8), ch(a, b, 0), 255u);
}

uint32_t sample_gradient(const BackdropColorStops& stops, double t) {
    const double u = std::clamp(t, 0.0, 1.0);
    if (u <= 0.5) return lerp_stop(stops.rgb[0], stops.rgb[1], u * 2.0);
    return lerp_stop(stops.rgb[1], stops.rgb[2], (u - 0.5) * 2.0);
}

// Signed distance to rounded rectangle (negative inside, positive outside).
float rounded_rect_sdf(float x, float y, Rect box, float radius) {
    const float dx = std::max({box.left + radius - x, x - (box.right - radius), 0.f});
    const float dy = std::max({box.top + radius - y, y - (box.bottom - radius), 0.f});
    if (dx == 0.f || dy == 0.f) return std::max(dx, dy) - radius;
    return std::sqrt(dx * dx + dy * dy) - radius;
}

double aspect_numeric(BackdropAspectRatio aspect) {
    switch (aspect) {
    case BackdropAspectRatio::Ratio16x9: return 16.0 / 9.0;
    case BackdropAspectRatio::Ratio4x3:  return 4.0 / 3.0;
    case BackdropAspectRatio::Ratio1x1:  return 1.0;
    case BackdropAspectRatio::Auto:
    default:                             return 0.0;
    }
}

} // namespace

BackdropColorStops backdrop_gradient_stops(BackdropStyle style) {
    switch (style) {
    case BackdropStyle::OceanAurora: return {{{0x4338CAu, 0x7E22CEu, 0x0EA5E9u}}};
    case BackdropStyle::WarmSunset:  return {{{0xF43F5Eu, 0xF97316u, 0xFBBF24u}}};
    case BackdropStyle::EmeraldMist: return {{{0x0D9488u, 0x10B981u, 0x6EE7B7u}}};
    case BackdropStyle::CleanStudio: return {{{0xECF0F6u, 0xD6DEEBu, 0xC9D3E3u}}};
    case BackdropStyle::NoirCarbon:  return {{{0x222734u, 0x141720u, 0x0D0F16u}}};
    case BackdropStyle::None:
    default:                         return {{{0u, 0u, 0u}}};
    }
}

int backdrop_padding_dip(int logical_w, int logical_h) {
    const double min_edge = static_cast<double>(std::max(1, std::min(logical_w, logical_h)));
    return static_cast<int>(std::lround(std::clamp(min_edge * 0.12, 32.0, 68.0)));
}

BackdropResult apply_backdrop_beautifier(const Image& source, BackdropStyle style, int dpi,
                                         int inner_corner_radius_px, BackdropAspectRatio aspect,
                                         std::stop_token stop) {
    if (source.empty() || style == BackdropStyle::None || stop.stop_requested()) {
        return {source, source.bounds()};
    }

    const double scale = std::clamp(static_cast<double>(dpi) / 96.0, 1.0, 4.0);
    const int logical_w = std::max(1, static_cast<int>(std::lround(source.width() / scale)));
    const int logical_h = std::max(1, static_cast<int>(std::lround(source.height() / scale)));
    const int pad_px = std::max(16, static_cast<int>(std::lround(backdrop_padding_dip(logical_w, logical_h) * scale)));

    int canvas_w = source.width() + pad_px * 2;
    int canvas_h = source.height() + pad_px * 2;
    const double target_ratio = aspect_numeric(aspect);
    if (target_ratio > 0.0) {
        const double cur_ratio = static_cast<double>(canvas_w) / std::max(1, canvas_h);
        if (cur_ratio < target_ratio) {
            canvas_w = static_cast<int>(std::lround(canvas_h * target_ratio));
        } else if (cur_ratio > target_ratio) {
            canvas_h = static_cast<int>(std::lround(canvas_w / target_ratio));
        }
    }
    if (static_cast<uint64_t>(canvas_w) * static_cast<uint64_t>(canvas_h) > Image::max_pixels) {
        return {source, source.bounds()};
    }

    const int card_x = (canvas_w - source.width()) / 2;
    const int card_y = (canvas_h - source.height()) / 2;
    const Rect card_rect{card_x, card_y, card_x + source.width(), card_y + source.height()};

    const float default_radius = static_cast<float>(12.0 * scale);
    const float max_radius = static_cast<float>(std::min(source.width(), source.height())) * 0.5f;
    const float radius = std::min(inner_corner_radius_px > 0 ? static_cast<float>(inner_corner_radius_px) : default_radius, max_radius);

    // Dual-layer soft drop shadow matching MSnip's elevated card shadow.
    const float shadow_blur = static_cast<float>(28.0 * scale);
    const int shadow_offset_y = static_cast<int>(std::lround(10.0 * scale));
    const Rect shadow_box = card_rect.offset(0, shadow_offset_y);
    const Rect shadow_extent = intersect({0, 0, canvas_w, canvas_h},
                                         shadow_box.inflated(static_cast<int>(std::ceil(shadow_blur)) + 2));

    const float ambient_blur = static_cast<float>(10.0 * scale);
    const Rect ambient_box = card_rect.offset(0, static_cast<int>(std::lround(2.0 * scale)));

    const float border_width = std::max(1.0f, static_cast<float>(0.85 * scale));
    const uint32_t border_color = backdrop_is_light(style)
        ? premultiply_rgb(255u, 255u, 255u, 150u)
        : premultiply_rgb(255u, 255u, 255u, 62u);

    const auto stops = backdrop_gradient_stops(style);
    const double denom = std::max(1.0, static_cast<double>((canvas_w - 1) + (canvas_h - 1)));

    Image canvas(canvas_w, canvas_h, 0xff000000u);
    for (int y = 0; y < canvas_h; ++y) {
        if (stop.stop_requested()) return {};
        auto* out = canvas.row(y);
        const bool in_shadow_y = y >= shadow_extent.top && y < shadow_extent.bottom;
        const bool in_card_y = y >= card_rect.top && y < card_rect.bottom;
        const uint32_t* src_row = in_card_y ? source.row(y - card_rect.top) : nullptr;
        const float fy = static_cast<float>(y) + 0.5f;

        for (int x = 0; x < canvas_w; ++x) {
            // 1) Diagonal top-left -> bottom-right linear gradient backdrop.
            uint32_t px = sample_gradient(stops, static_cast<double>(x + y) / denom);
            const float fx = static_cast<float>(x) + 0.5f;

            // 2) Soft floating drop shadow + tight contact shadow outside/underneath card.
            const float card_d = rounded_rect_sdf(fx, fy, card_rect, radius);
            if (in_shadow_y && x >= shadow_extent.left && x < shadow_extent.right && card_d > -1.0f) {
                const float sd = rounded_rect_sdf(fx, fy, shadow_box, radius);
                if (sd < shadow_blur) {
                    const float t = std::clamp(1.f - std::max(0.f, sd) / shadow_blur, 0.f, 1.f);
                    // Smooth cubic falloff approximates Gaussian blur cleanly with zero allocation.
                    const float falloff = t * t * (3.f - 2.f * t);
                    const unsigned alpha = static_cast<unsigned>(std::lround(falloff * falloff * 96.f));
                    if (alpha > 0) px = over(alpha << 24, px);
                }
                const float ad = rounded_rect_sdf(fx, fy, ambient_box, radius);
                if (ad < ambient_blur) {
                    const float t = std::clamp(1.f - std::max(0.f, ad) / ambient_blur, 0.f, 1.f);
                    const unsigned alpha = static_cast<unsigned>(std::lround(t * t * 38.f));
                    if (alpha > 0) px = over(alpha << 24, px);
                }
            }

            // 3) Rounded-rect antialiased card compositing.
            if (src_row && x >= card_rect.left && x < card_rect.right && card_d < 0.75f) {
                const uint32_t src_px = src_row[x - card_rect.left];
                if (card_d <= -0.75f) {
                    px = over(src_px, px);
                } else {
                    const float cov = std::clamp(0.5f - card_d, 0.f, 1.f);
                    const unsigned mask = static_cast<unsigned>(std::lround(cov * 255.f));
                    px = over(multiply_alpha(src_px, mask), px);
                }
            }

            // 4) Crisp hairline glass rim highlight along the card perimeter.
            if (std::abs(card_d) < border_width * 0.5f + 0.75f) {
                const float rim = std::clamp(1.0f - (std::abs(card_d) - border_width * 0.5f + 0.5f), 0.f, 1.f);
                if (rim > 0.f) {
                    const unsigned mask = static_cast<unsigned>(std::lround(rim * 255.f));
                    px = over(multiply_alpha(border_color, mask), px);
                }
            }

            out[x] = px;
        }
    }
    return {std::move(canvas), card_rect};
}

} // namespace wsnip
