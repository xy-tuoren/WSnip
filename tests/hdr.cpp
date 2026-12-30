#include "core/gif_writer.hpp"
#include "core/hdr_tone_map.hpp"
#include "win/capture_worker.hpp"
#include "win/clip_reader.hpp"
#include "win/graphics_capture.hpp"
#include "win/hdr_recording_capture.hpp"
#include "win/hdr_screen.hpp"
#include "win/mp4_writer.hpp"
#include "win/screen.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <dwmapi.h>
#include <fstream>
#include <limits>
#include <objbase.h>
#include <string>
#include <vector>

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

bool test_recording_rows(const ScrgbToneMapper& mapper) {
    // Odd row count, a partial last batch and padding that is not a whole FP16 pixel.
    constexpr Point size{2049, 1003};
    constexpr size_t row_bytes = sizeof(HalfPixel) * size.x;
    constexpr size_t pitch = row_bytes + 5;
    constexpr size_t output_pitch = size.x * sizeof(uint32_t);
    std::vector<std::byte> source(pitch * (size.y - 1) + row_bytes, std::byte{0xff});
    for (int y = 0; y < size.y; ++y) {
        for (int x = 0; x < size.x; ++x) {
            const auto code = static_cast<uint16_t>(y * size.x + x);
            const HalfPixel sample{code, static_cast<uint16_t>(code ^ 0xc451),
                                   static_cast<uint16_t>(0x3400 + (code & 0xfff)), 0x3c00};
            std::memcpy(source.data() + pitch * y + sizeof(sample) * x, &sample, sizeof(sample));
        }
    }
    const MappedGraphicsFrame frame{size, source, pitch};
    std::vector<std::byte> serial(output_pitch * size.y), output(serial.size());
    if (!require(mapper.map(source, pitch, serial, output_pitch, size, ScrgbAlpha::Opaque, ScrgbShoulder::Fixed),
                 "Convert a complete reference image")) return false;
    for (int i = 0; i < 3; ++i) {
        std::ranges::fill(output, std::byte{0});
        if (!require(map_recording_frame(mapper, frame, output) && output == serial,
                     "Recording row batches must preserve every byte and include the last row")) return false;
    }
    const auto short_input = frame.bytes.first(frame.bytes.size() - 1);
    return require(!map_recording_frame(mapper, {size, short_input, pitch}, output) &&
                   !map_recording_frame(mapper, {size, source, row_bytes - 1}, output) &&
                   !map_recording_frame(mapper, frame, std::span(output).first(output.size() - 1)) && output == serial,
                   "Reject short input, pitch or output before writing any rows");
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
    const ScrgbToneMapper recording_map(2.0f);
    if (!test_recording_rows(recording_map)) return 1;
    std::array<uint32_t, 3> with_hdr{}, without_hdr{};
    const auto record = [&](std::span<const HalfPixel> input, std::span<uint32_t> out) {
        return recording_map.map(std::as_bytes(input), input.size_bytes(), std::as_writable_bytes(out),
                                 out.size_bytes(), {static_cast<int>(input.size()), 1}, ScrgbAlpha::Opaque, ScrgbShoulder::Fixed);
    };
    constexpr std::array bright_frame{white, highlight, peak};
    constexpr std::array sdr_frame{white, black, color};
    if (!require(record(bright_frame, with_hdr) && record(sdr_frame, without_hdr), "Fixed recording tone map failed") ||
        !require(with_hdr[0] == without_hdr[0] && with_hdr[0] < with_hdr[1] && with_hdr[1] < with_hdr[2],
                 "Recording white changed or HDR highlights merged")) return 1;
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
    const auto phase = GetWindowLongPtrW(window, GWLP_USERDATA);
    if (phase) {
        constexpr int values[]{130, 166, 255};
        for (int i = 0; i < 3; ++i) {
            const RECT stripe{i * window_width / 3, 0, (i + 1) * window_width / 3, window_height};
            const int value = i == 2 && phase == 2 ? 111 : values[i];
            SetDCBrushColor(dc, RGB(value, value, value));
            FillRect(dc, &stripe, brush);
        }
    } else {
        SetDCBrushColor(dc, RGB(40, 100, 200));
        FillRect(dc, &left, brush);
        SetDCBrushColor(dc, RGB(190, 144, 80));
        FillRect(dc, &right, brush);
    }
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
    const auto started = GetTickCount64();
    // This SDR-only calibration is the first use of the graphics provider on a clean desktop.
    // The crop and all 30 timed captures below still have the application's 450 ms budget.
    if (!capture_hdr_display({monitor, bounds, reference}, sample, measured, started + 1500)) {
        std::fprintf(stderr, "Could not capture the FP16 reference patch after %llu ms\n", GetTickCount64() - started);
        return 0;
    }
    std::printf("Cold FP16 white calibration in %llu ms\n", GetTickCount64() - started);
    const auto pixel = measured.row(0)[0];
    const auto channel = pixel & 0xff;
    if (channel == 0 || channel == 255 || pixel != (0xff000000u | channel * 0x010101u)) {
        std::fprintf(stderr, "FP16 reference patch was not a neutral value in range\n");
        return 0;
    }
    const auto code = static_cast<float>(channel) / 255.0f;
    return reference * (code <= 0.04045f ? code / 12.92f : std::pow((code + 0.055f) / 1.055f, 2.4f));
}

bool check_recording_output(const Image& first, const Image& second) {
    GUID unique{};
    wchar_t name[39]{};
    if (FAILED(CoCreateGuid(&unique)) || !StringFromGUID2(unique, name, static_cast<int>(std::size(name)))) return false;
    const auto base = std::filesystem::temp_directory_path() / (std::wstring(L"WSnip-Hdr-") + name);
    struct Files {
        std::filesystem::path gif, mp4;
        ~Files() { DeleteFileW(gif.c_str()); DeleteFileW(mp4.c_str()); }
    } files{base.wstring() + L".gif", base.wstring() + L".mp4"};
    const Point size{first.width(), first.height()};
    constexpr int64_t change = media_second / 4;
    constexpr int64_t end = media_second / 2;
    {
        std::ofstream stream(files.gif, std::ios::binary);
        GifWriter writer(stream, size);
        if (!writer.valid() || !writer.add(first, 0) || !writer.add(second, change) || !writer.finish(end)) return false;
        stream.close();
        if (!stream) return false;
    }
    {
        Mp4Writer writer;
        if (FAILED(writer.open(files.mp4, size, 30, RecordingQuality::High)) || FAILED(writer.add(first, 0)) ||
            FAILED(writer.add(second, change)) || FAILED(writer.finish(end))) return false;
    }
    for (const auto format : {RecordingFormat::Gif, RecordingFormat::Mp4}) {
        const auto& path = format == RecordingFormat::Gif ? files.gif : files.mp4;
        Image initial, updated;
        if (FAILED(read_clip_frame(path, format, 0, initial)) || FAILED(read_clip_frame(path, format, change + media_second / 10, updated)) ||
            initial.bounds() != first.bounds() || updated.bounds() != first.bounds()) return false;
        const auto* row = initial.row(20);
        const auto* next = updated.row(20);
        const int tolerance = format == RecordingFormat::Gif ? 0 : 5;
        if (!(row[8] < row[60] && row[60] < row[112] && next[112] < row[8]) ||
            !close_color(row[8], next[8], tolerance) || !close_color(row[112], first.row(20)[112], tolerance)) {
            std::printf("Decoded %s patches %08x %08x %08x -> %08x %08x %08x\n",
                        format == RecordingFormat::Gif ? "GIF" : "MP4", row[8], row[60], row[112], next[8], next[60], next[112]);
            return false;
        }
    }
    return true;
}

bool test_recording_stream(HdrDisplay display, Rect region, HWND fixture) {
    // Use the window's known grey patches as above-white values, even on SDR hardware.
    display.sdr_white /= 4;
    const auto paint = [&](LONG_PTR phase) {
        SetWindowLongPtrW(fixture, GWLP_USERDATA, phase);
        RedrawWindow(fixture, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        DwmFlush();
    };
    using State = DesktopDuplication::State;
    DWORD before{}, after{};
    Image first, second;
    constexpr int sessions = 8;
    if (!GetProcessHandleCount(GetCurrentProcess(), &before)) return false;
    for (int i = 0; i < sessions; ++i) {
        paint(1);
        HdrRecordingCapture capture;
        if (!require(capture.open(display, region), "Could not start the HDR recording worker") ||
            !require(capture.sample(first, 1500) == State::Changed, "Could not read the first FP16 recording frame")) return false;
        const auto* row = first.row(20);
        if (!require(row[8] < row[60] && row[60] < row[112] && row[112] > 0xfffafafa,
                     "FP16 recording lost highlight detail or selected the wrong crop")) return false;
        if (!i) {
            capture.discard_pending();
            if (!require(capture.sample(second, 1500) == State::Unchanged, "Recording reused a discarded frame")) return false;
        }
        paint(2);
        bool changed = false;
        const auto deadline = GetTickCount64() + 900;
        while (GetTickCount64() < deadline) {
            const auto state = capture.sample(second, 75);
            if (state == State::Unavailable) return false;
            if (state == State::Changed && second.row(20)[112] < row[8]) { changed = true; break; }
        }
        if (!require(changed && second.row(20)[8] == row[8], "Recording did not follow desktop updates with stable paper white")) return false;
    }
    if (!GetProcessHandleCount(GetCurrentProcess(), &after)) return false;
    std::printf("%d FP16 recording sessions, handles %lu -> %lu\n", sessions, before, after);
    return require(after <= before + 2, "FP16 recording retained process handles") &&
        require(check_recording_output(first, second), "HDR-to-SDR GIF or MP4 did not preserve the two frames");
}

// Only the test executable handles this signal. The child takes ownership
// before blocking, so an abandoned mutex proves that it ran and was stopped.
constexpr auto stall_variable = L"WSNIP_HDR_TEST_BLOCK";
bool blocked_test_worker() {
    wchar_t name[96]{};
    const DWORD length = GetEnvironmentVariableW(stall_variable, name, static_cast<DWORD>(std::size(name)));
    if (!length || length >= std::size(name)) return false;
    const auto mutex = OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, name);
    if (!mutex) return true;
    const auto state = WaitForSingleObject(mutex, 0);
    if (state == WAIT_OBJECT_0) Sleep(8000);
    // A second worker after the first timeout would inherit an abandoned
    // mutex and release it here. The parent then detects the extra launch.
    if (state == WAIT_OBJECT_0 || state == WAIT_ABANDONED) ReleaseMutex(mutex);
    CloseHandle(mutex);
    return true;
}

bool check_expired_capture(HdrDisplay display, Rect region) {
    const auto reference = capture_screen_on_displays(region, {}, 0);
    if (!require(!reference.empty(), "Capture the ordinary desktop reference")) return false;
    const auto unchanged = [&](const Image& image) {
        return image.bounds() == reference.bounds() && std::ranges::equal(image.pixels(), reference.pixels());
    };
    const auto name = L"Local\\WSnip.HdrTest." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64());
    HANDLE mutex = CreateMutexW(nullptr, FALSE, name.c_str());
    if (!require(mutex != nullptr, "Create the capture worker fixture")) return false;
    struct Lease {
        HANDLE mutex;
        ~Lease() { SetEnvironmentVariableW(stall_variable, nullptr); CloseHandle(mutex); }
    } cleanup{mutex};
    if (!require(SetEnvironmentVariableW(stall_variable, name.c_str()), "Prepare the capture worker fixture")) return false;
    const std::array single{display};
    if (!require(unchanged(capture_screen_on_displays(region, single, GetTickCount64())),
                 "An expired deadline must return the ordinary desktop pixels")) return false;
    const int middle = region.left + region.width() / 2;
    auto halves = std::array{display, display};
    halves[0].bounds.right = halves[1].bounds.left = middle;
    for (auto screens : {std::span<const HdrDisplay>(single), std::span<const HdrDisplay>(halves)}) {
        const auto start = GetTickCount64();
        const auto pixels = capture_screen_on_displays(region, screens, start + 450);
        const auto elapsed = GetTickCount64() - start;
        const auto wait = WaitForSingleObject(mutex, 1500);
        if (wait == WAIT_ABANDONED || wait == WAIT_OBJECT_0) ReleaseMutex(mutex);
        std::printf("FP16 timeout with %zu display(s), ordinary capture after %llu ms, worker stopped=%d\n",
                    screens.size(), elapsed, int(wait == WAIT_ABANDONED));
        if (!require(wait == WAIT_ABANDONED, "A stalled capture child must terminate on timeout") ||
            !require(elapsed < 4000, "Do not wait for the blocked worker to exit on its own") ||
            !require(unchanged(pixels), "Failed captures must preserve all ordinary desktop pixels")) return false;
    }
    return true;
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
        WS_POPUP, x, y, window_width, window_height, nullptr, nullptr, instance, nullptr);
    if (!require(window != nullptr, "Could not open the test window")) return 2;
    struct WindowLease { HWND value; ~WindowLease() { DestroyWindow(value); } } lease{window};
    const BOOL disable_transitions = TRUE;
    if (!require(SUCCEEDED(DwmSetWindowAttribute(window, DWMWA_TRANSITIONS_FORCEDISABLED,
                                                 &disable_transitions, sizeof(disable_transitions))),
                 "Could not disable test window transitions")) return 2;
    ShowWindow(window, SW_SHOWNOACTIVATE);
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
    for (size_t i = 0; i < times.size(); ++i) {
        const auto started = Clock::now();
        Image full(bounds.width(), bounds.height());
        const bool ok = capture_hdr_display(display, bounds, full, GetTickCount64() + 450);
        times[i] = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count();
        if (!ok) {
            std::fprintf(stderr, "FP16 capture %zu of %zu failed after %lld ms\n", i + 1, times.size(), times[i]);
            return 3;
        }
    }
    if (!GetProcessHandleCount(GetCurrentProcess(), &after)) return 3;
    std::sort(times.begin(), times.end());
    std::printf("%d monitor captures at %d x %d, p50 %lld ms, p95 %lld ms, handles %lu -> %lu\n",
        repetitions, bounds.width(), bounds.height(), times[repetitions / 2], times[(repetitions * 95 + 99) / 100 - 1], before, after);
    if (!require(after <= before + 2, "Repeated isolated monitor captures retained process handles")) return 3;
    if (!check_expired_capture(display, region)) return 5;
    return test_recording_stream(display, {x + 16, y + 12, x + 144, y + 68}, window) ? 0 : 4;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 2 && std::wstring_view(argv[1]) == L"--desktop") return test_desktop();
    if (argc == 3) {
        if (std::wstring_view(argv[1]) == L"--capture-worker" && blocked_test_worker()) return 2;
        const auto command = std::wstring(argv[1]) + L" " + argv[2];
        if (const auto capture = run_capture_worker(command)) return *capture;
        return run_hdr_recording_worker(command).value_or(2);
    }
    return argc == 1 ? test_tone_map() : 2;
}
