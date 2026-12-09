#pragma once

#include "core/geometry.hpp"

#include <cstddef>
#include <span>

namespace wsnip {

enum class ScrgbAlpha { Opaque, Premultiplied };

// scRGB is linear sRGB in half-float RGBA order. One unit is 80 nits.
// Output is sRGB BGRA8, using the display's SDR white. Window frames retain premultiplied alpha.
bool tone_map_scrgb(std::span<const std::byte> source, size_t source_pitch, std::span<std::byte> destination,
                    size_t destination_pitch, Point size, float sdr_white, ScrgbAlpha alpha = ScrgbAlpha::Opaque);

} // namespace wsnip
