#include "core/hdr_tone_map.hpp"
#include "win/graphics_capture.hpp"
#include "win/hdr_screen.hpp"
#include "win/screen.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <dwmapi.h>
#include <limits>
#include <objbase.h>
#include <string_view>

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
    if (!require(tone_map_scrgb(padded, pitch, 2.0f, image, area), "SDR-in-HDR rows failed") ||
        !require(image.row(1)[1] == 0xffffffff, "160 nit paper white should map to sRGB white without HDR content") ||
        !require(image.row(1)[2] == 0xffbc8963, "Half-float channel order, SDR white scaling or gamma is wrong") ||
        !require(image.row(2)[1] == 0xff000000 && image.row(2)[2] == 0xff000000, "Black and invalid samples must be opaque black")) return 1;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            if (!area.contains({x, y}) && !require(image.row(y)[x] == untouched, "Mapping changed pixels outside the destination")) return 1;

    constexpr std::array hdr_row{white, highlight, peak, color, HalfPixel{0x4400, 0x4000, 0x0000, 0}};
    const auto hdr = std::as_bytes(std::span(hdr_row));
    Image highlights(static_cast<int>(hdr_row.size()), 1);
    if (!require(tone_map_scrgb(hdr, hdr.size(), 2.0f, highlights, highlights.bounds()), "HDR rows failed")) return 1;
    const auto* pixels = highlights.row(0);
    if (!require(pixels[0] < pixels[1] && pixels[1] < pixels[2], "SDR white and brighter HDR highlights must stay distinct") ||
        !require(pixels[3] == 0xffbc8963, "HDR shoulder altered midtones") ||
        !require((pixels[4] & 0xff0000ffu) == 0xff000000u && ((pixels[4] >> 8) & 0xffu) > 160 &&
                 ((pixels[4] >> 8) & 0xffu) < 205, "Highlight compression changed a near-orange color to yellow")) return 1;

    if (!require(!tone_map_scrgb(padded.first(padded.size() - 1), pitch, 2.0f, image, area), "Truncated rows accepted") ||
        !require(!tone_map_scrgb(padded, sizeof(HalfPixel), 2.0f, image, area), "Malformed row pitch accepted") ||
        !require(!tone_map_scrgb(padded, pitch, 2.0f, image, {-1, 0, 2, 2}), "Out-of-bounds destination accepted") ||
        !require(!tone_map_scrgb(padded, pitch, std::numeric_limits<float>::quiet_NaN(), image, area), "Invalid white level accepted") ||
        !require(image.row(1)[1] == 0xffffffff, "Invalid input modified the previous image")) return 1;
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
    // FP16 capture can use a different reference white on SDR hardware than
    // the scRGB unit. Measure the known white patch when forcing that format.
    float white{};
    const Point origin{white_patch.x - bounds.left, white_patch.y - bounds.top};
    const Rect sample{origin.x, origin.y, origin.x + 1, origin.y + 1};
    const bool read = read_graphics_hdr_monitor(monitor, sample, {bounds.width(), bounds.height()},
        GetTickCount64() + 450, [&](const MappedGraphicsFrame& frame) {
            HalfPixel rgba{};
            std::memcpy(rgba.data(), frame.bytes.data(), sizeof(rgba));
            if (rgba[0] < 0x3800 || rgba[0] >= 0x7c00 || rgba[0] != rgba[1] || rgba[0] != rgba[2]) return false;
            const auto exponent = (rgba[0] >> 10) - 25;
            white = std::ldexp(static_cast<float>(1024 + (rgba[0] & 0x3ff)), exponent);
            return true;
        });
    return read ? white : 0.0f;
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
    std::printf("FP16 readback in STA, %lld ms\n", static_cast<long long>(fp16_ms));
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    return argc == 2 && std::string_view(argv[1]) == "--desktop" ? test_desktop() : test_tone_map();
}
