#include "win/capture_worker.hpp"
#include "win/window_capture.hpp"

#include <algorithm>
#include <array>
#include <chrono>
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

    bool open() {
        WNDCLASSW cls{};
        cls.hbrBackground = brush;
        cls.hInstance = instance;
        cls.lpfnWndProc = DefWindowProcW;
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

long long capture_latency(WindowCaptureTarget target) {
    const auto start = Clock::now();
    auto job = std::async(std::launch::async, [target] { return capture_isolated_window(target, {}); });
    while (job.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 2, QS_ALLINPUT);
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
    }
    const auto result = job.get();
    const auto latency = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
    if (!result) {
        std::printf("No capture after %lld ms\n", latency);
        return -1;
    }
    const auto pixel = result->image.row(result->image.height() / 2)[result->image.width() / 2];
    if (result->image.width() != result->bounds.width() || result->image.height() != result->bounds.height() || pixel != window_color) {
        std::printf("Unexpected %d x %d image, center pixel %08x\n", result->image.width(), result->image.height(), pixel);
        return -1;
    }
    return latency;
}

int run_fixture() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CaptureWindow target;
    if (!target.open()) return 2;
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
    return before == after ? 0 : 5;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc > 1) {
        std::wstring command(argv[1]);
        for (int i = 2; i < argc; ++i) {
            command += L' ';
            command += argv[i];
        }
        return run_capture_worker(command).value_or(2);
    }
    if (!GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0)) return 77;
    return run_fixture();
}
