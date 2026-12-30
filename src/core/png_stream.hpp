#pragma once

#include "core/image.hpp"

#include <functional>
#include <span>

namespace wsnip {

// Export an image at its original size or reduced to the requested dimensions.
// The sink consumes each block synchronously and may return false to stop.
using PngSink = std::function<bool(std::span<const uint8_t>)>;
bool write_png(const Image& image, Point size, const PngSink& write);

} // namespace wsnip
