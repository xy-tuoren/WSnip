#include "win/capture_worker.hpp"
#include "core/hdr_tone_map.hpp"
#include "win/graphics_capture.hpp"
#include "win/hdr_screen.hpp"
#include "win/window_capture_frame.hpp"
#include "win/worker_process.hpp"

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

namespace wsnip::win {
namespace {

constexpr std::wstring_view worker_flag = L"--capture-worker";
constexpr DWORD window_timeout_ms = 1500;

using Handle = std::unique_ptr<void, decltype([](HANDLE handle) { CloseHandle(handle); })>;
using View = std::unique_ptr<std::byte, decltype([](std::byte* base) { UnmapViewOfFile(base); })>;

enum class CaptureKind : uint32_t { Window, Monitor };

struct SharedCapture {
    CaptureKind kind;
    WindowCaptureTarget window;
    HdrDisplay display;
    Rect region;
    size_t capacity{};
    ULONGLONG deadline{};
    Rect bounds;
};

View map_capture(HANDLE mapping, size_t bytes = 0) {
    return View(static_cast<std::byte*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, bytes)));
}

View isolate_capture(SharedCapture& transfer, std::stop_token stop) {
    const auto capacity = transfer.capacity;
    if (!capacity || stop.stop_requested() || GetTickCount64() >= transfer.deadline) return {};
    const auto bytes = sizeof(SharedCapture) + capacity * sizeof(uint32_t);
    SECURITY_ATTRIBUTES inheritable{sizeof(inheritable), nullptr, TRUE};
    const Handle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, &inheritable, PAGE_READWRITE,
                                             0, static_cast<DWORD>(bytes), nullptr));
    if (!mapping) return {};
    auto view = map_capture(mapping.get(), bytes);
    if (!view) return {};

    std::memcpy(view.get(), &transfer, sizeof(transfer));
    // Windows Graphics Capture can retain a compositor handle in the process.
    const auto rc = run_isolated_worker(current_executable(), worker_flag, mapping.get(), stop, transfer.deadline);
    if (rc != 0) {
        const auto* state = reinterpret_cast<const SharedCapture*>(view.get());
        std::printf("Worker rc=%lu stage=%d remaining=%lld\n",rc,state->bounds.left,
                    static_cast<long long>(transfer.deadline)-static_cast<long long>(GetTickCount64()));
        return {};
    }

    std::memcpy(&transfer, view.get(), sizeof(transfer));
    const auto count = capture_pixel_count(transfer.bounds);
    if (!count || count > capacity || stop.stop_requested()) return {};
    return view;
}

bool read_monitor_frame(const SharedCapture& request, std::span<std::byte> pixels) {
    const auto& display = request.display;
    const auto region = request.region;
    if (!display.monitor || intersect(display.bounds, region) != region ||
        capture_pixel_count(region) != request.capacity || !capture_pixel_count(display.bounds)) return false;
    const Rect crop{region.left - display.bounds.left, region.top - display.bounds.top,
                    region.right - display.bounds.left, region.bottom - display.bounds.top};
    const Point display_size{display.bounds.width(), display.bounds.height()};
    return read_graphics_hdr_monitor(display.monitor, crop, display_size, request.deadline,
        [&](const MappedGraphicsFrame& frame) {
            MONITORINFO current{};
            current.cbSize = sizeof(current);
            if (!GetMonitorInfoW(display.monitor, &current) || rect(current.rcMonitor) != display.bounds) return false;
            const auto pitch = static_cast<size_t>(frame.size.x) * sizeof(uint32_t);
            return tone_map_scrgb(frame.bytes, frame.pitch, pixels, pitch, frame.size, display.sdr_white);
        });
}

} // namespace

std::optional<IsolatedWindow> capture_isolated_window(WindowCaptureTarget target, std::stop_token stop) {
    if (stop.stop_requested()) return {};
    SharedCapture transfer{};
    transfer.kind = CaptureKind::Window;
    transfer.window = target;
    transfer.capacity = window_capture_detail::frame_capacity(target);
    transfer.deadline = GetTickCount64() + window_timeout_ms;
    const auto view = isolate_capture(transfer, stop);
    if (!view) return {};
    Image image(transfer.bounds.width(), transfer.bounds.height(), 0);
    std::memcpy(image.pixels().data(), view.get() + sizeof(transfer), image.pixels().size_bytes());
    if (stop.stop_requested()) return {};
    return IsolatedWindow{std::move(image), transfer.bounds};
}

bool capture_hdr_display(const HdrDisplay& display, Rect region, Image& image, ULONGLONG deadline) {
    if (region.width() != image.width() || region.height() != image.height()) return false;
    const auto overlap = intersect(display.bounds, region);
    if (overlap.empty()) return false;
    SharedCapture transfer{};
    transfer.kind = CaptureKind::Monitor;
    transfer.display = display;
    transfer.region = overlap;
    transfer.capacity = capture_pixel_count(overlap);
    transfer.deadline = deadline;
    const auto view = isolate_capture(transfer, {});
    if (!view || transfer.bounds != overlap) return false;

    const auto pitch = static_cast<size_t>(overlap.width()) * sizeof(uint32_t);
    const auto x = overlap.left - region.left;
    const auto y = overlap.top - region.top;
    const auto* data = view.get() + sizeof(transfer);
    for (int row = 0; row < overlap.height(); ++row)
        std::memcpy(image.row(y + row) + x, data + static_cast<size_t>(row) * pitch, pitch);
    return true;
}

std::optional<int> run_capture_worker(std::wstring_view command_line) noexcept {
    const auto separator = command_line.find(L' ');
    if (command_line.substr(0, separator) != worker_flag) return {};
    if (separator == std::wstring_view::npos) return 1;
    try {
        const auto value = read_inherited_handle(command_line.substr(separator + 1));
        if (!value) return 1;
        const auto mapping = reinterpret_cast<HANDLE>(value);
        const auto view = map_capture(mapping);
        if (!view) return 1;
        CloseHandle(mapping); // The mapped view keeps the section alive.
        MEMORY_BASIC_INFORMATION memory{};
        if (!VirtualQuery(view.get(), &memory, sizeof(memory)) || memory.RegionSize < sizeof(SharedCapture)) return 1;
        SharedCapture transfer{};
        std::memcpy(&transfer, view.get(), sizeof(transfer));
        if (!transfer.capacity || transfer.capacity > Image::max_pixels ||
            transfer.capacity > (memory.RegionSize - sizeof(transfer)) / sizeof(uint32_t)) return 1;

        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        const std::span<std::byte> pixels(view.get() + sizeof(transfer), transfer.capacity * sizeof(uint32_t));
        switch (transfer.kind) {
        case CaptureKind::Window: {
            const auto bounds = window_capture_detail::read_window_frame(transfer.window, pixels, transfer.deadline);
            if (!bounds) return 1;
            transfer.bounds = *bounds;
            break;
        }
        case CaptureKind::Monitor:
            reinterpret_cast<SharedCapture*>(view.get())->bounds.left = -1;
            if (!read_monitor_frame(transfer, pixels)) return 1;
            reinterpret_cast<SharedCapture*>(view.get())->bounds.left = -2;
            transfer.bounds = transfer.region;
            break;
        default: return 1;
        }
        std::memcpy(view.get(), &transfer, sizeof(transfer));
        return 0;
    } catch (...) {
        return 1;
    }
}

} // namespace wsnip::win
