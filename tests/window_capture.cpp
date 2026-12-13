#include "core/recording.hpp"
#include "core/scroll_stitcher.hpp"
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

    bool open(bool topmost) {
        WNDCLASSW cls{};
        cls.hbrBackground = brush;
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.hInstance = instance;
        cls.lpfnWndProc = paint_window;
        cls.lpszClassName = class_name;
        registered = RegisterClassW(&cls);
        if (!registered) return false;
        window = CreateWindowExW(topmost ? WS_EX_TOPMOST : 0, class_name, L"WSnip capture fixture",
            WS_OVERLAPPEDWINDOW, 120, 120, 414, 240, nullptr, nullptr, instance, nullptr);
        if (!window) return false;
        // The desktop crop compares samples taken on either side of a mouse move.
        const BOOL disable_transitions = TRUE;
        if (FAILED(DwmSetWindowAttribute(window, DWMWA_TRANSITIONS_FORCEDISABLED,
                                         &disable_transitions, sizeof(disable_transitions)))) return false;
        ShowWindow(window, SW_SHOW);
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

bool verify_recording_texture() {
    using namespace wsnip;
    constexpr Point source{123, 89};
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                 nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context))) return false;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = source.x;
    desc.Height = source.y;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Image original(source.x, source.y);
    uint32_t value = 47;
    for (auto& pixel : original.pixels()) pixel = value = value * 1664525u + 1013904223u;
    const D3D11_SUBRESOURCE_DATA data{original.pixels().data(), source.x * sizeof(uint32_t), 0};
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(device->CreateTexture2D(&desc, &data, &texture))) return false;
    original.make_opaque();
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(texture.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
    const auto snapshot = FrameReadback{}.read_texture(mapped, source);
    bool valid = snapshot && snapshot->bounds() == original.bounds() &&
                 std::ranges::equal(snapshot->pixels(), original.pixels());
    for (bool horizontal : {false, true}) {
        auto reference = horizontal ? transpose(original) : original;
        const FrameReadback native{{}, &reference, horizontal};
        valid &= !native.read_texture(mapped, source);
        reference.pixels().back() ^= 1;
        const auto refreshed = native.read_texture(mapped, source);
        valid &= refreshed && std::ranges::equal(refreshed->pixels(), original.pixels());
    }
    for (const Point size : {source, Point{122, 88}, Point{71, 49}}) {
        const auto expected = scale_recording_frame(original, size);
        const auto fresh = FrameReadback{size}.read_texture(mapped, source);
        const auto repeat = FrameReadback{size, &expected}.read_texture(mapped, source);
        valid &= fresh && fresh->bounds() == expected.bounds() &&
                 std::ranges::equal(fresh->pixels(), expected.pixels()) && !repeat;
    }
    context->Unmap(texture.Get(), 0);
    valid &= snapshot && std::ranges::equal(snapshot->pixels(), original.pixels());
    std::printf("D3D11 staging texture: 492 visible bytes, pitch %u, screenshot/native/cropped/scaled %s\n",
                mapped.RowPitch, valid ? "matched" : "failed");
    return valid;
}

bool capture_region_without_pointer(HWND target) {
    using namespace wsnip;
    const auto fail = [](const char* check) {
        std::printf("Cursor-free region setup failed: %s\n", check);
        return false;
    };
    POINT corner{64, 64};
    if (!ClientToScreen(target, &corner)) return fail("could not locate the client area");
    const Rect region{static_cast<int>(corner.x), static_cast<int>(corner.y),
                      static_cast<int>(corner.x + 128), static_cast<int>(corner.y + 96)};
    const POINT inside{region.left + 26, region.top + 24};
    if (const auto hit = WindowFromPoint(inside); hit != target) {
        wchar_t name[128]{};
        GetClassNameW(hit, name, static_cast<int>(std::size(name)));
        std::printf("The sample point hit window class %ls\n", name);
        return fail("the fixture was covered");
    }
    POINT original{};
    if (!GetCursorPos(&original)) return fail("could not read the pointer position");
    struct RestoreCursor { POINT position; ~RestoreCursor() { SetCursorPos(position.x, position.y); } } restore{original};
    if (!SetCursorPos(region.left - 32, region.top + 24)) return fail("could not move the pointer out of the crop");
    DwmFlush();
    ScreenGrabber reference(region);
    if (!reference.sample()) return fail("could not sample the reference pixels");
    if (!SetCursorPos(inside.x, inside.y)) return fail("could not move the pointer into the crop");
    // SetCursorPos alone can leave the cursor suppressed on a hosted desktop.
    INPUT movement{};
    movement.type = INPUT_MOUSE;
    movement.mi.dwFlags = MOUSEEVENTF_MOVE;
    movement.mi.dx = 2;
    if (SendInput(1, &movement, sizeof(movement)) != 1) return fail("could not deliver a mouse move");
    const auto deadline = GetTickCount64() + 500;
    CURSORINFO pointer{};
    pointer.cbSize = sizeof(pointer);
    for (;;) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
        if (GetCursorInfo(&pointer) && pointer.flags == CURSOR_SHOWING && region.contains(point(pointer.ptScreenPos))) break;
        if (GetTickCount64() >= deadline) {
            std::printf("Cursor flags %lu\n", pointer.flags);
            return fail("no visible pointer inside the crop");
        }
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
    }
    DwmFlush();
    RegionCaptureSource source(region, RegionCaptureSource::Mode::WithoutCursor);
    Image actual;
    const auto state = source.sample(actual, true);
    if (state != DesktopDuplication::State::Changed || actual.bounds() != Rect{0, 0, 128, 96}) {
        std::puts("Could not capture a 128 x 96 region");
        return false;
    }
    const auto expected = reference.image();
    const auto mismatch = std::ranges::mismatch(actual.pixels(), expected.pixels());
    const bool exact = mismatch.in1 == actual.pixels().end();
    if (!exact)
        std::printf("First mismatch at pixel %td: %08x vs %08x\n", mismatch.in1 - actual.pixels().begin(),
                    *mismatch.in1, *mismatch.in2);
    std::printf("Scrolling sample via %s with a visible pointer: %s\n", source.last_from_gdi() ? "GDI" : "DXGI",
                exact ? "all pixels match" : "unexpected pixels");
    if (!exact) return false;

    using State = DesktopDuplication::State;
    for (bool horizontal : {false, true}) {
        RegionCaptureSource scroll(region, RegionCaptureSource::Mode::Gdi);
        auto saved = horizontal ? transpose(expected) : expected;
        const FrameReadback native{{}, &saved, horizontal};
        Image initial, repeat, resumed;
        if (scroll.sample(initial, false, nullptr, native) != State::Changed ||
            !std::ranges::equal(initial.pixels(), expected.pixels())) return fail("read the first native frame");
        if (scroll.sample(repeat, false, nullptr, native) != State::Unchanged || !repeat.empty())
            return fail("skip the unmodified scrolling frame");
        if (scroll.sample(resumed, true, nullptr, native) != State::Changed ||
            !std::ranges::equal(resumed.pixels(), expected.pixels())) return fail("force a scroll resample");
        saved.pixels().back() ^= 1;
        if (scroll.sample(repeat, false, nullptr, native) != State::Changed ||
            !std::ranges::equal(repeat.pixels(), expected.pixels())) return fail("read a one-bit scroll change");
    }
    std::puts("Native GDI readback on both axes: first, repeat, forced resample and one-bit change passed");
    RegionCaptureSource recording(region, RegionCaptureSource::Mode::Gdi);
    for (const Point size : {Point{128, 96}, Point{73, 59}}) {
        const auto clean = scale_recording_frame(expected, size);
        Image fresh;
        if (recording.sample(fresh, true, nullptr, {size, &clean}) != State::Changed ||
            !std::ranges::equal(fresh.pixels(), clean.pixels())) return fail("force the first uncomposited frame");
        Image repeat;
        if (recording.sample(repeat, false, nullptr, {size, &clean}) != State::Unchanged || !repeat.empty())
            return fail("skip an exact repeat with a visible system pointer");
        Image stale = clean;
        stale.pixels().back() ^= 1;
        if (recording.sample(repeat, false, nullptr, {size, &stale}) != State::Changed ||
            !std::ranges::equal(repeat.pixels(), clean.pixels())) return fail("refresh the last pixel");
        Image resumed;
        if (recording.sample(resumed, true, nullptr, {size, &clean}) != State::Changed ||
            !std::ranges::equal(resumed.pixels(), clean.pixels())) return fail("force a fresh frame after resume");
    }
    std::puts("GDI recording at 128 x 96 and 73 x 59: first, repeat, last pixel and resume passed");
    return true;
}

int run_window_capture(HWND window) {
    DWORD process{};
    const auto thread = GetWindowThreadProcessId(window, &process);
    const WindowCaptureTarget source{window, thread, process};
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
    const bool without_pointer = argc == 2 && std::wstring_view(argv[1]) == L"--without-pointer";
    if (argc > 1 && !without_pointer) {
        std::wstring command(argv[1]);
        for (int i = 2; i < argc; ++i) {
            command += L' ';
            command += argv[i];
        }
        return run_capture_worker(command).value_or(2);
    }
    if (!GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0)) return 77;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CaptureWindow target;
    if (!target.open(without_pointer)) {
        std::puts("Could not open the capture fixture");
        return 2;
    }
    if (without_pointer) {
        if (!capture_region_without_pointer(target.window)) return 7;
        if (!verify_recording_texture()) { std::puts("D3D11 recording texture test failed"); return 8; }
        return 0;
    }
    return run_window_capture(target.window);
}
