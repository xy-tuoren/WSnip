#include "win/screen.hpp"
#include "win/hdr_screen.hpp"

#include <dwmapi.h>
#include <shellscalingapi.h>
#include <utility>

namespace wsnip::win {
namespace {
HMONITOR monitor_at(Point screen) { return MonitorFromPoint({screen.x, screen.y}, MONITOR_DEFAULTTONEAREST); }

MONITORINFO monitor_details(Point screen) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    GetMonitorInfoW(monitor_at(screen), &info);
    return info;
}

BOOL CALLBACK uniform_monitor_dpi(HMONITOR monitor, HDC, LPRECT, LPARAM data) {
    auto& dpi = *reinterpret_cast<UINT*>(data);
    UINT x{}, y{};
    if (FAILED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &x, &y)) || (dpi && dpi != x)) {
        dpi = 0;
        return FALSE;
    }
    dpi = x;
    return TRUE;
}

BOOL CALLBACK collect_work_area(HMONITOR monitor, HDC, LPRECT, LPARAM data) {
    auto& combined = *reinterpret_cast<Rect*>(data);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(monitor, &info)) combined = unite(combined, rect(info.rcWork));
    return TRUE;
}

struct Enumeration {
    Rect screen;
    HWND desktop{GetDesktopWindow()};
    HWND shell{GetShellWindow()};
    std::vector<WindowCandidate> results{};
};

BOOL CALLBACK collect_window(HWND hwnd, LPARAM value) {
    auto& found = *reinterpret_cast<Enumeration*>(value);
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd) || hwnd == found.desktop || hwnd == found.shell) return TRUE;
    const auto style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((style & WS_EX_TRANSPARENT) || (style & WS_EX_NOREDIRECTIONBITMAP)) return TRUE;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return TRUE;
    RECT bounds{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds))) &&
        !GetWindowRect(hwnd, &bounds)) return TRUE;
    const auto pixels = intersect(found.screen, rect(bounds));
    if (pixels.width() >= 12 && pixels.height() >= 12) {
        DWORD process{};
        const auto thread = GetWindowThreadProcessId(hwnd, &process);
        if (thread) found.results.push_back({hwnd, pixels, {}, thread, process});
    }
    return TRUE;
}

void collect_controls(HWND parent, Rect clip, unsigned depth, int& budget, std::vector<ControlCandidate>& controls) {
    constexpr unsigned max_depth = 10;
    if (depth >= max_depth) return;
    for (auto child = GetTopWindow(parent); child && budget > 0; child = GetWindow(child, GW_HWNDNEXT)) {
        --budget;
        if (!IsWindowVisible(child) || (GetWindowLongPtrW(child, GWL_EXSTYLE) & WS_EX_TRANSPARENT)) continue;
        RECT raw{};
        if (!GetWindowRect(child, &raw)) continue;
        const auto bounds = intersect(clip, rect(raw));
        if (bounds.empty()) continue;
        const auto index = controls.size();
        controls.push_back({bounds, index + 1});
        collect_controls(child, bounds, depth + 1, budget, controls);
        controls[index].subtree_end = controls.size();
    }
}
} // namespace

Rect snap_native_control(const WindowCandidate& window, Point point) {
    if (!window.bounds.contains(point)) return {};
    auto selected = window.bounds;
    size_t end = window.controls.size();
    // A higher-z sibling hides the subtree behind it. Only descend into the first hit.
    for (size_t i = 0; i < end;) {
        const auto& control = window.controls[i];
        if (!control.bounds.contains(point)) { i = control.subtree_end; continue; }
        if (control.bounds.width() >= 12 && control.bounds.height() >= 12 &&
            (selected.width() - control.bounds.width() >= 6 || selected.height() - control.bounds.height() >= 6))
            selected = control.bounds;
        end = control.subtree_end;
        ++i;
    }
    return selected;
}

Rect desktop_bounds() {
    const int x = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    return {x, y, x + GetSystemMetrics(SM_CXVIRTUALSCREEN), y + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
}

Rect desktop_work_area() {
    Rect combined{};
    EnumDisplayMonitors(nullptr, nullptr, collect_work_area, reinterpret_cast<LPARAM>(&combined));
    return combined.empty() ? desktop_bounds() : combined;
}

Rect monitor_bounds(Point screen) { return rect(monitor_details(screen).rcMonitor); }
Rect work_area(Point screen) { return rect(monitor_details(screen).rcWork); }

int monitor_dpi(Point screen) {
    UINT x = 96, y = 96;
    if (FAILED(GetDpiForMonitor(monitor_at(screen), MDT_EFFECTIVE_DPI, &x, &y))) return 96;
    return static_cast<int>(x);
}

Rect centered_window_frame(Rect area, Point size, int target_dpi, int source_dpi) {
    if (area.empty() || size.x <= 0 || size.y <= 0 || target_dpi <= 0 || source_dpi <= 0) return {};
    const int width = std::clamp(MulDiv(size.x, target_dpi, source_dpi), 1, area.width());
    const int height = std::clamp(MulDiv(size.y, target_dpi, source_dpi), 1, area.height());
    const int x = area.left + (area.width() - width) / 2;
    const int y = area.top + (area.height() - height) / 2;
    return {x, y, x + width, y + height};
}

int capture_dpi(Rect region) {
    if (region.empty()) return 0;
    auto clipping = native(region);
    UINT dpi{};
    // A region crossing different monitor scales has no single ratio from
    // physical pixels to DIPs. Keep those captures at their stored dimensions.
    if (!EnumDisplayMonitors(nullptr, &clipping, uniform_monitor_dpi, reinterpret_cast<LPARAM>(&dpi))) return 0;
    return static_cast<int>(dpi);
}

ScreenGrabber::ScreenGrabber(Rect region) : region_(region) {
    if (region.empty() || static_cast<uint64_t>(region.width()) * region.height() > Image::max_pixels) return;
    desktop_ = GetDC(nullptr);
    if (!desktop_) return;
    context_ = CreateCompatibleDC(desktop_);
    if (!context_) return;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = region.width();
    info.bmiHeader.biHeight = -region.height();
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    bitmap_ = CreateDIBSection(desktop_, &info, DIB_RGB_COLORS, &bits_, nullptr, 0);
    if (bitmap_ && bits_) old_ = SelectObject(context_, bitmap_);
}

ScreenGrabber::~ScreenGrabber() {
    if (old_ && old_ != HGDI_ERROR) SelectObject(context_, old_);
    if (bitmap_) DeleteObject(bitmap_);
    if (context_) DeleteDC(context_);
    if (desktop_) ReleaseDC(nullptr, desktop_);
}

bool ScreenGrabber::sample() {
    sampled_ = ready() && BitBlt(context_, 0, 0, region_.width(), region_.height(), desktop_,
                                region_.left, region_.top, SRCCOPY | CAPTUREBLT);
    if (sampled_) GdiFlush();
    return sampled_;
}

std::span<const uint32_t> ScreenGrabber::bgrx() const {
    if (!sampled_) return {};
    return {static_cast<const uint32_t*>(bits_), static_cast<size_t>(region_.width()) * region_.height()};
}

Image ScreenGrabber::image() const {
    return Image::from_bgrx(region_.width(), region_.height(), bgrx());
}

Image ScreenGrabber::take_image() && {
    if (!sampled_) return {};
    // sample() has flushed pending GDI drawing. Deselect the DIB on the
    // capture thread before handing its pixels to another thread.
    if (SelectObject(context_, old_) != bitmap_) return image();
    old_ = nullptr;
    sampled_ = false;
    const auto dispose = [](void* bitmap) noexcept { DeleteObject(static_cast<HBITMAP>(bitmap)); };
    auto* data = static_cast<uint32_t*>(std::exchange(bits_, nullptr));
    Image::Buffer pixels{data, {dispose, std::exchange(bitmap_, nullptr)}};
    auto result = Image::from_buffer(region_.width(), region_.height(),
                                     static_cast<size_t>(region_.width()) * region_.height(), std::move(pixels));
    result.make_opaque();
    return result;
}

Image capture_screen(Rect screen) {
    if (screen.empty() || static_cast<uint64_t>(screen.width()) * screen.height() > Image::max_pixels) return {};
    const auto hdr = find_hdr_displays(screen);
    return capture_screen_on_displays(screen, hdr, GetTickCount64() + 450);
}

Image capture_screen_on_displays(Rect screen, std::span<const HdrDisplay> hdr, ULONGLONG deadline) {
    if (screen.empty() || static_cast<uint64_t>(screen.width()) * screen.height() > Image::max_pixels) return {};
    const auto capture_gdi = [screen] {
        ScreenGrabber grabber(screen);
        return grabber.sample() ? std::move(grabber).take_image() : Image{};
    };
    if (hdr.empty() || GetTickCount64() >= deadline) return capture_gdi();

    if (hdr.size() == 1 && intersect(hdr.front().bounds, screen) == screen) {
        Image image(screen.width(), screen.height());
        if (capture_hdr_display(hdr.front(), screen, image, deadline)) return image;
    } else {
        // Seed mixed-display captures with the SDR desktop. Replace each HDR
        // intersection in place, retaining the GDI pixels if that capture fails.
        auto image = capture_gdi();
        if (image.empty()) return {};
        for (const auto& display : hdr) {
            if (GetTickCount64() >= deadline) break;
            capture_hdr_display(display, screen, image, deadline);
        }
        return image;
    }
    return capture_gdi();
}

std::vector<WindowCandidate> capture_candidates(Rect screen) {
    Enumeration result{screen};
    EnumWindows(collect_window, reinterpret_cast<LPARAM>(&result));
    constexpr int budget_per_window = 160;
    int remaining = 960;
    for (auto& window : result.results) {
        const int limit = std::min(budget_per_window, remaining);
        int budget = limit;
        collect_controls(window.window, window.bounds, 0, budget, window.controls);
        remaining -= limit - budget;
        if (remaining <= 0) break;
    }
    return std::move(result.results);
}

bool qa_capture_allowed() {
    static const bool allowed = [] {
        wchar_t value[4]{};
        return GetEnvironmentVariableW(L"WSNIP_QA_ALLOW_CAPTURE", value, 4) == 1 && value[0] == L'1';
    }();
    return allowed;
}

void set_excluded_from_capture(HWND hwnd) {
    if (qa_capture_allowed()) return;
    SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE);
}

} // namespace wsnip::win
