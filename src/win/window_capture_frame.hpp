#pragma once

#include "win/hdr_screen.hpp"
#include "win/window_capture.hpp"

#include <cstddef>

namespace wsnip::win::window_capture_detail {

size_t frame_capacity(WindowCaptureTarget target);
std::optional<Rect> read_window_frame(WindowCaptureTarget target, std::span<std::byte> pixels, ULONGLONG deadline);
std::optional<Rect> read_hdr_window_frame(WindowCaptureTarget target, std::span<std::byte> pixels,
                                         const HdrDisplay& display, ULONGLONG deadline);

} // namespace wsnip::win::window_capture_detail
