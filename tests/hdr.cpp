#include "core/hdr_tone_map.hpp"
#include "win/capture_worker.hpp"
#include "win/hdr_screen.hpp"
#include "win/screen.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <dwmapi.h>
#include <limits>
#include <objbase.h>
#include <string>

namespace {

using namespace wsnip;
using namespace wsnip::win;
using Clock = std::chrono::steady_clock;
using HalfPixel = std::array<uint16_t, 4>;
constexpr uint32_t untouched = 0xff012345;

bool require(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "%s\n", message);
    return condition;
}

int test_tone_map() {
    constexpr HalfPixel black{};
    constexpr HalfPixel white{0x4000, 0x4000, 0x4000, 0};
    constexpr HalfPixel color{0x3c00, 0x3800, 0x3400, 0x3c00};
    // Non-finite and negative channels are treated as black. Row padding is ignored.
    constexpr HalfPixel invalid{0x7c01, 0x7c00, 0xc000, 0};
    constexpr HalfPixel highlight{0x4400, 0x4400, 0x4400, 0};
    constexpr HalfPixel peak{0x4c00, 0x4c00, 0x4c00, 0};
    constexpr std::array padded_rows{white, color, peak, black, invalid};
    const auto padded = std::as_bytes(std::span(padded_rows));
    constexpr size_t pitch = 3 * sizeof(HalfPixel);
    Image image(4, 4, untouched);
    constexpr Rect area{1, 1, 3, 3};
    const auto output = std::as_writable_bytes(image.pixels()).subspan(5 * sizeof(uint32_t));
    constexpr Point size{area.width(), area.height()};
    constexpr size_t output_pitch = 4 * sizeof(uint32_t);
    if (!require(tone_map_scrgb(padded, pitch, output, output_pitch, size, 2.0f), "SDR-in-HDR rows failed") ||
        !require(image.row(1)[1] == 0xffffffff, "160 nit paper white should map to sRGB white without HDR content") ||
        !require(image.row(1)[2] == 0xffbc8963, "Half-float channel order, SDR white scaling or gamma is wrong") ||
        !require(image.row(2)[1] == 0xff000000 && image.row(2)[2] == 0xff000000, "Black and invalid samples must be opaque black")) return 1;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            if (!area.contains({x, y}) && !require(image.row(y)[x] == untouched, "Mapping changed pixels outside the destination")) return 1;

    constexpr std::array hdr_row{white, highlight, peak, color, HalfPixel{0x4400, 0x4000, 0x0000, 0}};
    const auto hdr = std::as_bytes(std::span(hdr_row));
    Image highlights(static_cast<int>(hdr_row.size()), 1);
    if (!require(tone_map_scrgb(hdr, hdr.size(), std::as_writable_bytes(highlights.pixels()), highlights.pixels().size_bytes(),
                                {highlights.width(), 1}, 2.0f), "HDR rows failed")) return 1;
    const auto* pixels = highlights.row(0);
    if (!require(pixels[0] < pixels[1] && pixels[1] < pixels[2], "SDR white and brighter HDR highlights must stay distinct") ||
        !require(pixels[3] == 0xffbc8963, "HDR shoulder altered midtones") ||
        !require((pixels[4] & 0xff0000ffu) == 0xff000000u && ((pixels[4] >> 8) & 0xffu) > 160 &&
                 ((pixels[4] >> 8) & 0xffu) < 205, "Highlight compression changed a near-orange color to yellow")) return 1;

    if (!require(!tone_map_scrgb(padded.first(padded.size() - 1), pitch, output, output_pitch, size, 2.0f), "Truncated rows accepted") ||
        !require(!tone_map_scrgb(padded, sizeof(HalfPixel), output, output_pitch, size, 2.0f), "Malformed row pitch accepted") ||
        !require(!tone_map_scrgb(padded, pitch, output.first(output_pitch), output_pitch, size, 2.0f), "Truncated destination accepted") ||
        !require(!tone_map_scrgb(padded, pitch, output, output_pitch, size, std::numeric_limits<float>::quiet_NaN()), "Invalid white level accepted") ||
        !require(image.row(1)[1] == 0xffffffff, "Invalid input modified the previous image")) return 1;

    constexpr std::array edges{HalfPixel{0x4400, 0x4400, 0x4400, 0}, HalfPixel{0x3400, 0, 0, 0x3800},
        HalfPixel{0x3800, 0x3800, 0x3800, 0x3800}, HalfPixel{0x3c00, 0x3c00, 0x3c00, 0x3c00},
        HalfPixel{0x4400, 0x4400, 0x4400, 0x7e00}};
    std::array<uint32_t, edges.size()> mapped{};
    const auto pixels_in = std::as_bytes(std::span(edges));
    const auto pixels_out = std::as_writable_bytes(std::span(mapped));
    if (!require(tone_map_scrgb(pixels_in, pixels_in.size(), pixels_out, pixels_out.size(),
                               {static_cast<int>(edges.size()), 1}, 1.0f, ScrgbAlpha::Premultiplied), "Premultiplied window rows failed") ||
        !require(mapped[0] == 0 && mapped[4] == 0, "Zero and invalid alpha must not leak hidden colors") ||
        !require(mapped[1] == 0x805e0000 && mapped[2] == 0x80808080, "Map linear color before premultiplying in sRGB") ||
        !require(mapped[3] == 0xffffffff, "Hidden highlights must not dim opaque SDR white")) return 1;

    constexpr std::array translucent_peaks{HalfPixel{0x3800, 0x3800, 0x3800, 0x3800}, HalfPixel{0x3c00, 0x3c00, 0x3c00, 0x3800}};
    const auto peaks = std::as_bytes(std::span(translucent_peaks));
    if (!require(tone_map_scrgb(peaks, peaks.size(), pixels_out, pixels_out.size(), {2, 1}, 1.0f, ScrgbAlpha::Premultiplied),
                 "Translucent HDR window rows failed") ||
        !require(mapped[0] < mapped[1] && mapped[1] <= 0x80808080 && (mapped[0] >> 24) == 128 && (mapped[1] >> 24) == 128,
                 "Translucent highlights stay distinct and retain opacity")) return 1;
    return 0;
}

constexpr uint32_t left_color = 0xff2864c8;
constexpr uint32_t right_color = 0xffbe9050;
constexpr int window_width = 160;
constexpr int window_height = 100;

LRESULT CALLBACK paint_fixture(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message != WM_PAINT) return DefWindowProcW(window, message, wp, lp);
    PAINTSTRUCT paint{};
    const auto dc = BeginPaint(window, &paint);
    const RECT left{0, 0, window_width / 2, window_height};
    const RECT right{window_width / 2, 0, window_width, window_height};
    const RECT white{0, 72, window_width, window_height};
    const auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
    SetDCBrushColor(dc, RGB(40, 100, 200));
    FillRect(dc, &left, brush);
    SetDCBrushColor(dc, RGB(190, 144, 80));
    FillRect(dc, &right, brush);
    SetDCBrushColor(dc, RGB(255, 255, 255));
    FillRect(dc, &white, brush);
    EndPaint(window, &paint);
    return 0;
}

bool close_color(uint32_t actual, uint32_t expected, int tolerance) {
    if ((actual >> 24) != 255) return false;
    for (int shift = 0; shift < 24; shift += 8)
        if (std::abs(static_cast<int>((actual >> shift) & 255) - static_cast<int>((expected >> shift) & 255)) > tolerance)
            return false;
    return true;
}

float fixture_sdr_white(HMONITOR monitor, Rect bounds, Point white_patch) {
    // Measure a known white patch with enough headroom to fit the FP16 value
    // into the linear range before quantization to sRGB.
    constexpr float reference = 10.0f;
    const Rect sample{white_patch.x, white_patch.y, white_patch.x + 1, white_patch.y + 1};
    Image measured(1, 1);
    if (!capture_hdr_display({monitor, bounds, reference}, sample, measured, GetTickCount64() + 450)) return 0;
    const auto pixel = measured.row(0)[0];
    const auto channel = pixel & 0xff;
    if (channel == 0 || channel == 255 || pixel != (0xff000000u | channel * 0x010101u)) return 0;
    const auto code = static_cast<float>(channel) / 255.0f;
    return reference * (code <= 0.04045f ? code / 12.92f : std::pow((code + 0.055f) / 1.055f, 2.4f));
}

int test_desktop() {
    if (!GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0)) return 77;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (!require(SUCCEEDED(OleInitialize(nullptr)), "Could not initialize the desktop test STA")) return 2;
    struct Apartment { ~Apartment() { OleUninitialize(); } } apartment;
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.hInstance = instance;
    cls.lpfnWndProc = paint_fixture;
    cls.lpszClassName = L"WSnip.HdrCaptureFixture";
    if (!require(RegisterClassW(&cls) != 0, "Could not register the test window")) return 2;
    const auto monitor = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!require(GetMonitorInfoW(monitor, &info) != FALSE, "Could not resolve the test display")) return 2;
    const auto bounds = rect(info.rcMonitor);
    const auto x = bounds.left + 64;
    const auto y = bounds.top + 72;
    const auto window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, cls.lpszClassName, L"",
        WS_POPUP | WS_VISIBLE, x, y, window_width, window_height, nullptr, nullptr, instance, nullptr);
    if (!require(window != nullptr, "Could not open the test window")) return 2;
    struct WindowLease { HWND value; ~WindowLease() { DestroyWindow(value); } } lease{window};
    UpdateWindow(window);
    DwmFlush();
    const Rect region{x + 16, y + 14, x + 140, y + 67};
    auto displays = find_hdr_displays(region);
    const auto start = Clock::now();
    const auto captured = capture_screen(region);
    const auto desktop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
    if (!require(captured.bounds() == Rect{0, 0, region.width(), region.height()}, "Capture dimensions changed")) return 2;
    if (!require(close_color(captured.row(9)[12], left_color, 2) && close_color(captured.row(9)[118], right_color, 2),
                 "Desktop capture shifted or recolored the crop")) {
        std::printf("Desktop crop pixels %08x, %08x\n", captured.row(9)[12], captured.row(9)[118]);
        return 2;
    }
    std::printf("%s display, screenshot crop %d x %d in %lld ms\n", displays.empty() ? "SDR" : "HDR",
                region.width(), region.height(), static_cast<long long>(desktop_ms));

    const auto paper_white = displays.empty() ? fixture_sdr_white(monitor, bounds, {x + 24, y + 80})
                                              : displays.front().sdr_white;
    if (!require(paper_white > 0, "FP16 reference white could not be measured")) return 2;
    std::printf("FP16 reference white %.1f nits\n", static_cast<double>(paper_white) * 80.0);
    const HdrDisplay display{monitor, bounds, paper_white};
    // Force the FP16 path even on SDR hardware. Resolve its crop relative to the
    // display, and leave a negative-offset area unmodified next to it.
    const Rect destination{bounds.left - 16, region.top, region.right, region.bottom};
    Image output(destination.width(), destination.height(), untouched);
    const auto fp16_started = Clock::now();
    if (!require(capture_hdr_display(display, destination, output, GetTickCount64() + 450), "FP16 monitor capture failed")) return 2;
    const auto fp16_ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - fp16_started).count();
    const auto offset = region.left - destination.left;
    if (!require(output.row(9)[0] == untouched, "Monitor capture drew into the area outside its bounds") ||
        !require(close_color(output.row(9)[offset + 12], left_color, 7) &&
                 close_color(output.row(9)[offset + 118], right_color, 7), "FP16 crop shifted or recolored the test window")) {
        std::printf("FP16 crop pixels %08x, %08x\n", output.row(9)[offset + 12], output.row(9)[offset + 118]);
        return 2;
    }
    std::printf("Isolated FP16 readback in %lld ms\n", static_cast<long long>(fp16_ms));

    DWORD before{}, after{};
    constexpr int repetitions = 30;
    std::array<long long, repetitions> times{};
    if (!GetProcessHandleCount(GetCurrentProcess(), &before)) return 3;
    for (auto& time : times) {
        const auto started = Clock::now();
        Image full(bounds.width(), bounds.height());
        if (!require(capture_hdr_display(display, bounds, full, GetTickCount64() + 450), "Repeated FP16 capture failed")) return 3;
        time = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count();
    }
    if (!GetProcessHandleCount(GetCurrentProcess(), &after)) return 3;
    std::sort(times.begin(), times.end());
    std::printf("%d monitor captures at %d x %d, p50 %lld ms, p95 %lld ms, handles %lu -> %lu\n",
        repetitions, bounds.width(), bounds.height(), times[repetitions / 2], times[(repetitions * 95 + 99) / 100 - 1], before, after);
    return require(after <= before + 2, "Repeated isolated monitor captures retained process handles") ? 0 : 3;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 2 && std::wstring_view(argv[1]) == L"--desktop") return test_desktop();
    if (argc == 3) return run_capture_worker(std::wstring(argv[1]) + L" " + argv[2]).value_or(2);
    return argc == 1 ? test_tone_map() : 2;
}
