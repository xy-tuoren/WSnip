#include "win/window_capture_frame.hpp"
#include "win/graphics_capture.hpp"

#include <cstring>
#include <dwmapi.h>

namespace wsnip::win::window_capture_detail {
namespace {

bool is_current(WindowCaptureTarget target) {
    DWORD process{};
    if (!target.thread || GetWindowThreadProcessId(target.window, &process) != target.thread ||
        process != target.process || !IsWindowVisible(target.window) || IsIconic(target.window)) return false;
    DWORD cloaked{};
    return FAILED(DwmGetWindowAttribute(target.window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) || !cloaked;
}

struct DpiContext {
    DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ~DpiContext() { if (previous) SetThreadDpiAwarenessContext(previous); }
};

Rect frame_bounds(HWND window, Point size) {
    RECT window_rect{}, visible{};
    if (!GetWindowRect(window, &window_rect)) return {};
    const auto matches = [size](Rect r) { return r.width() == size.x && r.height() == size.y; };
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &visible, sizeof(visible))) &&
        matches(rect(visible))) return rect(visible);
    return matches(rect(window_rect)) ? rect(window_rect) : Rect{};
}

} // namespace

size_t pixel_count(Rect bounds) { return capture_pixel_count(bounds); }

size_t frame_capacity(WindowCaptureTarget target) {
    const DpiContext dpi_context;
    RECT outer{}, visible{};
    if (!is_current(target) || !GetWindowRect(target.window, &outer)) return 0;
    DwmGetWindowAttribute(target.window, DWMWA_EXTENDED_FRAME_BOUNDS, &visible, sizeof(visible));
    return std::max(pixel_count(rect(outer)), pixel_count(rect(visible)));
}

std::optional<Rect> read_window_frame(WindowCaptureTarget target, std::span<std::byte> pixels) {
    const DpiContext dpi_context;
    if (!is_current(target)) return {};
    Rect bounds;
    const bool copied = read_graphics_window(target.window, [&](const MappedGraphicsFrame& frame) {
        if (!is_current(target)) return false;
        bounds = frame_bounds(target.window, frame.size);
        const auto row_bytes = static_cast<size_t>(frame.size.x) * sizeof(uint32_t);
        if (bounds.empty() || pixels.size() < row_bytes * frame.size.y) return false;
        for (int y = 0; y < frame.size.y; ++y) {
            const auto row = static_cast<size_t>(y);
            std::memcpy(pixels.data() + row * row_bytes, frame.bytes.data() + row * frame.pitch, row_bytes);
        }
        return true;
    });
    if (!copied) return {};
    return bounds;
}

} // namespace wsnip::win::window_capture_detail
