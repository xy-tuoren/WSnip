#pragma once

#include "core/image.hpp"

#include <array>
#include <cstdint>
#include <stop_token>

namespace wsnip {

// One-click screenshot beautification backdrop presets matching MSnip's BackdropStyle.
enum class BackdropStyle : int {
    None = 0,
    OceanAurora = 1,
    WarmSunset = 2,
    EmeraldMist = 3,
    CleanStudio = 4,
    NoirCarbon = 5,
    Count = 6,
};

enum class BackdropAspectRatio : int {
    Auto = 0,
    Ratio16x9 = 1,
    Ratio4x3 = 2,
    Ratio1x1 = 3,
    Count = 4,
};

inline constexpr BackdropStyle next_backdrop_style(BackdropStyle style) {
    const int n = static_cast<int>(style);
    if (n < 0 || n >= static_cast<int>(BackdropStyle::Count)) return BackdropStyle::OceanAurora;
    return static_cast<BackdropStyle>((n + 1) % static_cast<int>(BackdropStyle::Count));
}

inline constexpr bool backdrop_is_light(BackdropStyle style) {
    return style == BackdropStyle::CleanStudio;
}

struct BackdropColorStops {
    // 3 RGB colors (0x00RRGGBB) defining top-left -> center -> bottom-right diagonal gradient.
    std::array<uint32_t, 3> rgb{};
};

BackdropColorStops backdrop_gradient_stops(BackdropStyle style);

struct BackdropResult {
    Image image;
    Rect card_rect{}; // Location of the framed screenshot inside `image` (physical px).
};

// Balanced padding in logical DIP for a screenshot of logical size `(logical_w, logical_h)`.
int backdrop_padding_dip(int logical_w, int logical_h);

// Compose a beautified gradient backdrop with balanced padding, optional aspect-ratio expansion,
// dual-layer floating drop shadow, rounded card clipping, and crisp glass hairline border.
// `dpi` scales logical DIP metrics cleanly (96 = 1.0x, 144 = 1.5x).
// `inner_corner_radius_px`: 0 uses MSnip's default 12 DIP inner card radius.
BackdropResult apply_backdrop_beautifier(const Image& source, BackdropStyle style, int dpi,
                                         int inner_corner_radius_px = 0,
                                         BackdropAspectRatio aspect = BackdropAspectRatio::Auto,
                                         std::stop_token stop = {});

} // namespace wsnip
