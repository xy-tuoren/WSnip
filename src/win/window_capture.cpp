#include "win/window_capture_frame.hpp"
#include "core/hdr_tone_map.hpp"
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

size_t frame_capacity(WindowCaptureTarget target) {
    const DpiContext dpi_context;
    RECT outer{}, visible{};
    if (!is_current(target) || !GetWindowRect(target.window, &outer)) return 0;
    DwmGetWindowAttribute(target.window, DWMWA_EXTENDED_FRAME_BOUNDS, &visible, sizeof(visible));
    return std::max(capture_pixel_count(rect(outer)), capture_pixel_count(rect(visible)));
}

namespace {

std::optional<Rect> copy_window_frame(WindowCaptureTarget target, std::span<std::byte> pixels,
                                     const HdrDisplay* display, ULONGLONG deadline) {
    if (!is_current(target)) return {};
    Rect bounds;
    const bool copied = read_graphics_window(target.window, display != nullptr, deadline, [&](const MappedGraphicsFrame& frame) {
        if (!is_current(target)) return false;
        bounds = frame_bounds(target.window, frame.size);
        const auto row_bytes = static_cast<size_t>(frame.size.x) * sizeof(uint32_t);
        if (bounds.empty() || pixels.size() < row_bytes * frame.size.y) return false;
        if (display) {
            if (MonitorFromWindow(target.window, MONITOR_DEFAULTTONULL) != display->monitor) return false;
            return tone_map_scrgb(frame.bytes, frame.pitch, pixels, row_bytes, frame.size, display->sdr_white,
                                   ScrgbAlpha::Premultiplied);
        }
        for (int y = 0; y < frame.size.y; ++y) {
            const auto row = static_cast<size_t>(y);
            std::memcpy(pixels.data() + row * row_bytes, frame.bytes.data() + row * frame.pitch, row_bytes);
        }
        return true;
    });
    if (!copied) return {};
    return bounds;
}

} // namespace

std::optional<Rect> read_hdr_window_frame(WindowCaptureTarget target, std::span<std::byte> pixels,
                                         const HdrDisplay& display, ULONGLONG deadline) {
    const DpiContext dpi_context;
    return copy_window_frame(target, pixels, &display, deadline);
}

std::optional<Rect> read_window_frame(WindowCaptureTarget target, std::span<std::byte> pixels, ULONGLONG deadline) {
    const DpiContext dpi_context;
    if (!is_current(target)) return {};
    const auto monitor = MonitorFromWindow(target.window, MONITOR_DEFAULTTONULL);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (monitor && GetMonitorInfoW(monitor, &info)) {
        const auto displays = find_hdr_displays(rect(info.rcMonitor));
        const auto display = std::ranges::find(displays, monitor, &HdrDisplay::monitor);
        // Reserve enough time for the ordinary capture if FP16 fails or the window moves to a different display.
        constexpr ULONGLONG fallback_budget = 400;
        if (display != displays.end() && GetTickCount64() + fallback_budget < deadline) {
            if (const auto bounds = copy_window_frame(target, pixels, &*display, deadline - fallback_budget)) return bounds;
        }
    }
    return copy_window_frame(target, pixels, nullptr, deadline);
}

} // namespace wsnip::win::window_capture_detail
