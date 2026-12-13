#pragma once

#include "core/scroll_stitcher.hpp"

namespace wsnip::win {
// Consumes the session and returns one contiguous BGRA image.
Image export_scroll(ScrollStitcher& stitch);
} // namespace wsnip::win
