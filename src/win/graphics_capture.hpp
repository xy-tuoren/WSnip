#pragma once

#include "win/graphics.hpp"

#include <cstddef>
#include <functional>

namespace wsnip::win {

struct MappedGraphicsFrame {
    Point size;
    std::span<const std::byte> bytes;
    size_t pitch;
};

// The mapped rows are valid only for the duration of this callback.
using FrameReader = std::function<bool(const MappedGraphicsFrame&)>;

size_t capture_pixel_count(Rect bounds);
bool read_graphics_window(HWND window, bool hdr, ULONGLONG deadline, const FrameReader& read);
bool read_graphics_hdr_monitor(HMONITOR monitor, Rect crop, Point display_size, ULONGLONG deadline,
                               const FrameReader& read);

} // namespace wsnip::win
