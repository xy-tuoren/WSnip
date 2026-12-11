#include "win/graphics_capture.hpp"
#include "win/capture_worker.hpp"
#include "win/desktop_duplication.hpp"
#include "win/window_capture_frame.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <dwmapi.h>
#include <future>
#include <string>

namespace {

using namespace wsnip::win;
using Clock = std::chrono::steady_clock;
constexpr uint32_t window_color = 0xff2864c8;
constexpr int repetitions = 100;

struct CaptureWindow {
    HINSTANCE instance = GetModuleHandleW(nullptr);
    HBRUSH brush = CreateSolidBrush(RGB(40, 100, 200));
    HWND window{};
    ATOM registered{};
    static constexpr auto class_name = L"WSnip.CaptureFixture";

    static LRESULT CALLBACK paint_window(HWND window, UINT message, WPARAM wp, LPARAM lp) {
        if (message != WM_PAINT) return DefWindowProcW(window, message, wp, lp);
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(window, &paint);
        const RECT white{0, 0, 48, 48};
        FillRect(dc, &white, reinterpret_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
        EndPaint(window, &paint);
        return 0;
    }

    bool open() {
        WNDCLASSW cls{};
        cls.hbrBackground = brush;
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.hInstance = instance;
        cls.lpfnWndProc = paint_window;
        cls.lpszClassName = class_name;
        registered = RegisterClassW(&cls);
        if (!registered) return false;
        window = CreateWindowExW(0, class_name, L"WSnip isolated capture fixture",
            WS_OVERLAPPEDWINDOW | WS_VISIBLE, 120, 120, 414, 240, nullptr, nullptr, instance, nullptr);
        if (!window) return false;
        UpdateWindow(window);
        DwmFlush();
        return true;
    }

    ~CaptureWindow() {
        if (window) DestroyWindow(window);
        if (registered) UnregisterClassW(class_name, instance);
        if (brush) DeleteObject(brush);
    }
};

struct Resources {
    DWORD handles{};
    DWORD gdi = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    DWORD user = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    bool sample() { return GetProcessHandleCount(GetCurrentProcess(), &handles) != FALSE; }
    bool operator==(const Resources&) const = default;
};

template<typename T>
T wait_for_frame(std::future<T> job) {
    while (job.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 2, QS_ALLINPUT);
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
    }
    return job.get();
}

long long capture_latency(WindowCaptureTarget target) {
    const auto start = Clock::now();
    const auto result = wait_for_frame(std::async(std::launch::async, [target] { return capture_isolated_window(target, {}); }));
    const auto latency = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
    if (!result) {
        std::printf("No capture after %lld ms\n", latency);
        const auto phase = wait_for_frame(std::async(std::launch::async, [target] {
            GraphicsCapture capture;
            auto opened = capture.open_window(target.window, false);
            std::printf("Capture frame capacity=%zu, directly opened=%d\n", window_capture_detail::frame_capacity(target), opened);
            return opened ? static_cast<int>(capture.read([](const auto&) { return true; }, 450)) : -1;
        }));
        std::printf("Direct capture frame status=%d\n", phase);
        return -1;
    }
    const auto pixel = result->image.row(result->image.height() / 2)[result->image.width() / 2];
    if (result->image.width() != result->bounds.width() || result->image.height() != result->bounds.height() || pixel != window_color) {
        std::printf("Unexpected %d x %d image, center pixel %08x\n", result->image.width(), result->image.height(), pixel);
        return -1;
    }
    return latency;
}

bool capture_fp16_window(WindowCaptureTarget target) {
    const auto monitor = MonitorFromWindow(target.window, MONITOR_DEFAULTTONULL);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!monitor || !GetMonitorInfoW(monitor, &info)) return false;
    HdrDisplay display{monitor, rect(info.rcMonitor), 1.0f};
    const auto displays = find_hdr_displays(display.bounds);
    const auto active = std::ranges::find(displays, monitor, &HdrDisplay::monitor);
    std::vector<uint32_t> pixels(window_capture_detail::frame_capacity(target));
    const auto capture = [&] {
        return wait_for_frame(std::async(std::launch::async, [&] {
            return window_capture_detail::read_hdr_window_frame(target, std::as_writable_bytes(std::span(pixels)), display,
                                                                GetTickCount64() + 1500);
        }));
    };
    if (active != displays.end()) {
        display = *active;
    } else {
        // On an SDR desktop the FP16 pipeline can still apply DWM's configured paper white.
        // Calibrate it from the fixture's white patch before comparing its colors with BGRA8.
        constexpr float reference_white = 10.0f;
        display.sdr_white = reference_white;
        const auto reference = capture();
        POINT white{8, 8};
        if (!reference || !ClientToScreen(target.window, &white) || !reference->contains({white.x, white.y})) return false;
        const auto pixel = pixels[static_cast<size_t>(white.y - reference->top) * reference->width() + white.x - reference->left];
        const auto channel = pixel & 255u;
        if (!channel || channel == 255 || pixel != (0xff000000u | channel * 0x010101u)) return false;
        const auto encoded = static_cast<float>(channel) / 255.0f;
        display.sdr_white = reference_white * (encoded <= 0.04045f ? encoded / 12.92f : std::pow((encoded + 0.055f) / 1.055f, 2.4f));
    }
    const auto bounds = capture();
    if (!bounds) {
        std::puts("FP16 window capture failed");
        return false;
    }
    const auto center = pixels[static_cast<size_t>(bounds->height() / 2) * bounds->width() + bounds->width() / 2];
    bool matches = (center >> 24) == 255;
    for (int shift = 0; shift < 24; shift += 8)
        matches &= std::abs(static_cast<int>((center >> shift) & 255) - static_cast<int>((window_color >> shift) & 255)) <= 3;
    std::printf("%s monitor, FP16 window %d x %d, center pixel %08x\n", active == displays.end() ? "SDR" : "HDR",
                bounds->width(), bounds->height(), center);
    return matches;
}

bool capture_region_without_pointer(HWND target) {
    using namespace wsnip;
    const auto fail = [](const char* check) {
        std::printf("Region fixture failed: %s (Win32 status %lu)\n", check, GetLastError());
        return false;
    };
    if (!SetWindowPos(target, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)) return fail("set topmost");
    struct RestoreOrder {
        HWND window;
        ~RestoreOrder() { SetWindowPos(window, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); }
    } restore_order{target};
    POINT corner{64, 64};
    if (!ClientToScreen(target, &corner)) return fail("map client coordinates");
    const Rect region{static_cast<int>(corner.x), static_cast<int>(corner.y),
                      static_cast<int>(corner.x + 128), static_cast<int>(corner.y + 96)};
    const auto hit = WindowFromPoint({region.left + 26, region.top + 24});
    if (hit != target) {
        wchar_t name[128]{};
        GetClassNameW(hit, name, 128);
        std::printf("Point hit window class %ls, expected the fixture\n", name);
        return fail("window at the sample point");
    }
    POINT original{};
    if (!GetCursorPos(&original)) return fail("query original cursor position");
    struct RestoreCursor { POINT position; ~RestoreCursor() { SetCursorPos(position.x, position.y); } } restore{original};
    if (!SetCursorPos(region.left - 32, region.top + 24)) return fail("move cursor outside");
    DwmFlush();
    ScreenGrabber reference(region);
    if (!reference.sample()) return fail("reference GDI sample");
    if (!SetCursorPos(region.left + 26, region.top + 24)) return fail("move cursor inside");
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
    DwmFlush();
    CURSORINFO pointer{};
    pointer.cbSize = sizeof(pointer);
    if (!GetCursorInfo(&pointer)) return fail("query cursor info");
    std::printf("Cursor flags=%lu shape=%p x=%ld y=%ld, region at %d,%d\n", pointer.flags,
                static_cast<void*>(pointer.hCursor), pointer.ptScreenPos.x, pointer.ptScreenPos.y, region.left, region.top);
    if (pointer.flags != CURSOR_SHOWING || !region.contains(point(pointer.ptScreenPos))) return fail("visible cursor in region");
    RegionCaptureSource source(region, RegionCaptureSource::Mode::WithoutCursor);
    Image actual;
    const auto state = source.sample(actual, true);
    if (state != DesktopDuplication::State::Changed || actual.bounds() != Rect{0, 0, 128, 96}) return fail("capture pixel dimensions");
    const auto expected = reference.image();
    const auto mismatch = std::ranges::mismatch(actual.pixels(), expected.pixels());
    const bool exact = mismatch.in1 == actual.pixels().end();
    if (!exact) {
        std::printf("First changed pixel at offset %td: %08x vs %08x\n", mismatch.in1 - actual.pixels().begin(),
                    *mismatch.in1, *mismatch.in2);
    }
    std::printf("Scrolling sample via %s with a visible pointer: %s\n", source.last_from_gdi() ? "GDI" : "DXGI",
                exact ? "all pixels match" : "unexpected pixels");
    return exact;
}

int run_fixture(bool pointer_only) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CaptureWindow target;
    if (!target.open()) {
        std::printf("Could not create fixture window: %lu\n", GetLastError());
        return 2;
    }
    if (pointer_only) return capture_region_without_pointer(target.window) ? 0 : 7;
    DWORD process{};
    const auto thread = GetWindowThreadProcessId(target.window, &process);
    const WindowCaptureTarget source{target.window, thread, process};
    const auto first = capture_latency(source);
    if (first < 0) return 3;
    for (int i = 0; i < 5; ++i) if (capture_latency(source) < 0) return 3;

    Resources before;
    if (!before.sample()) return 4;
    std::array<long long, repetitions> timings{};
    for (auto& timing : timings) {
        timing = capture_latency(source);
        if (timing < 0) return 3;
    }
    Resources after;
    if (!after.sample()) return 4;
    std::sort(timings.begin(), timings.end());
    std::printf("%d captures, first %lld ms, p50 %lld ms, p95 %lld ms, max %lld ms\n", repetitions,
                first, timings[repetitions / 2], timings[repetitions * 95 / 100 - 1], timings.back());
    std::printf("Process handles %lu -> %lu, GDI %lu -> %lu, USER %lu -> %lu\n",
                before.handles, after.handles, before.gdi, after.gdi, before.user, after.user);
    if (before != after) return 5;
    if (!capture_fp16_window(source)) return 6;
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc == 2 && std::wstring_view(argv[1]) == L"--without-pointer")
        return GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0) ? run_fixture(true) : 77;
    if (argc > 1) {
        std::wstring command(argv[1]);
        for (int i = 2; i < argc; ++i) {
            command += L' ';
            command += argv[i];
        }
        if (const auto handled = run_capture_worker(command)) return *handled;
        std::printf("Unexpected fixture argument %ls\n", argv[1]);
        return 2;
    }
    if (!GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0)) return 77;
    return run_fixture(false);
}
