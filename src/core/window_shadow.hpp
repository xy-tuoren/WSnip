#pragma once

#include "core/image.hpp"

#include <stop_token>

namespace wsnip {

struct WindowShadow {
    Image image;
    Point content_origin;
};

// Add a black drop shadow based on the captured premultiplied alpha. The
// content origin lets a pinned image keep its position on the desktop.
WindowShadow add_window_shadow(const Image& source, int dpi, std::stop_token stop = {});

} // namespace wsnip
