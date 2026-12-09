#include "win/capture_worker.hpp"
#include "core/hdr_tone_map.hpp"
#include "win/graphics_capture.hpp"
#include "win/hdr_screen.hpp"
#include "win/window_capture_frame.hpp"

#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <vector>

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

uintptr_t read_handle(std::wstring_view argument) {
    uintptr_t result{};
    for (const auto ch : argument) {
        if (ch < L'0' || ch > L'9') return 0;
        const auto digit = static_cast<uintptr_t>(ch - L'0');
        if (result > (std::numeric_limits<uintptr_t>::max() - digit) / 10) return 0;
        result = result * 10 + digit;
    }
    return result;
}

View map_capture(HANDLE mapping, size_t bytes = 0) {
    return View(static_cast<std::byte*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, bytes)));
}

bool capture_in_child(HANDLE mapping, HANDLE canceled, std::stop_token stop, ULONGLONG deadline) {
    std::wstring executable(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (!length || length >= executable.size()) return false;
    executable.resize(length);
    auto command = L"\"" + executable + L"\" ";
    command += worker_flag;
    command += L" " + std::to_wstring(reinterpret_cast<uintptr_t>(mapping));

    // Closing the job also ends a stalled capture or one whose parent exits.
    Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))) return false;

    SIZE_T bytes{};
    InitializeProcThreadAttributeList(nullptr, 2, 0, &bytes);
    if (!bytes) return false;
    std::vector<std::byte> storage(bytes);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 2, 0, &bytes)) return false;
    struct Attributes {
        LPPROC_THREAD_ATTRIBUTE_LIST list;
        ~Attributes() { DeleteProcThreadAttributeList(list); }
    } attributes{startup.lpAttributeList};
    auto job_handle = job.get();
    if (!UpdateProcThreadAttribute(attributes.list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &mapping, sizeof(mapping), nullptr, nullptr) ||
        !UpdateProcThreadAttribute(attributes.list, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job_handle, sizeof(job_handle), nullptr, nullptr) ||
        stop.stop_requested() || GetTickCount64() >= deadline) return false;

    PROCESS_INFORMATION child{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
                        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr, &startup.StartupInfo, &child)) return false;
    CloseHandle(child.hThread);
    const Handle process(child.hProcess);
    const HANDLE waits[]{canceled, process.get()};
    const auto now = GetTickCount64();
    const auto wait = now < deadline ? static_cast<DWORD>(deadline - now) : 0;
    if (WaitForMultipleObjects(2, waits, FALSE, wait) != WAIT_OBJECT_0 + 1) {
        job.reset();
        WaitForSingleObject(process.get(), 200);
        return false;
    }
    DWORD code{};
    return !stop.stop_requested() && GetExitCodeProcess(process.get(), &code) && code == 0;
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
    const Handle canceled(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!view || !canceled) return {};

    std::memcpy(view.get(), &transfer, sizeof(transfer));
    const std::stop_callback cancel(stop, [event = canceled.get()] { SetEvent(event); });
    // Windows Graphics Capture can retain a compositor handle in the process.
    if (!capture_in_child(mapping.get(), canceled.get(), stop, transfer.deadline)) return {};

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
        const auto value = read_handle(command_line.substr(separator + 1));
        if (!value || value == std::numeric_limits<uintptr_t>::max()) return 1;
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
            if (!read_monitor_frame(transfer, pixels)) return 1;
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
