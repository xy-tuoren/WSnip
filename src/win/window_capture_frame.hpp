#pragma once

#include "win/window_capture.hpp"

#include <cstddef>

namespace wsnip::win::window_capture_detail {

size_t pixel_count(Rect bounds);
size_t frame_capacity(WindowCaptureTarget target);
std::optional<Rect> read_window_frame(WindowCaptureTarget target, std::span<std::byte> pixels);

} // namespace wsnip::win::window_capture_detail
