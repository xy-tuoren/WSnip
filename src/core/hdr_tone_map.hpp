#pragma once

#include "core/image.hpp"

#include <cstddef>

namespace wsnip {

// scRGB is linear sRGB in half-float RGBA order. One unit is 80 nits.
// The output uses the SDR white for that display and opaque sRGB BGRA8.
bool tone_map_scrgb(std::span<const std::byte> source, size_t pitch, float sdr_white, Image& image, Rect area);

} // namespace wsnip
