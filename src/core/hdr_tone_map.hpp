#pragma once

#include "core/geometry.hpp"

#include <cstddef>
#include <span>

namespace wsnip {

// scRGB is linear sRGB in half-float RGBA order. One unit is 80 nits.
// The output uses the SDR white for that display and opaque sRGB BGRA8.
bool tone_map_scrgb(std::span<const std::byte> source, size_t source_pitch, std::span<std::byte> destination,
                    size_t destination_pitch, Point size, float sdr_white);

} // namespace wsnip
