#include "win/screen.hpp"

#include <dwmapi.h>
#include <shellscalingapi.h>
#include <cstring>

namespace wsnip::win {
namespace {
HMONITOR monitor_at(Point screen) { return MonitorFromPoint({screen.x, screen.y}, MONITOR_DEFAULTTONEAREST); }

MONITORINFO monitor_details(Point screen) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    GetMonitorInfoW(monitor_at(screen), &info);
    return info;
}

struct Enumeration {
    Rect screen;
    std::vector<WindowCandidate> results;
};

BOOL CALLBACK collect_window(HWND hwnd, LPARAM value) {
    auto& found = *reinterpret_cast<Enumeration*>(value);
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd) || hwnd == GetDesktopWindow() || hwnd == GetShellWindow()) return TRUE;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return TRUE;
    const auto style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((style & WS_EX_TRANSPARENT) || (style & WS_EX_NOREDIRECTIONBITMAP)) return TRUE;
    RECT bounds{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds))) &&
        !GetWindowRect(hwnd, &bounds)) return TRUE;
    const auto pixels = intersect(found.screen, rect(bounds));
    if (pixels.width() >= 12 && pixels.height() >= 12) found.results.push_back({hwnd, pixels});
    return TRUE;
}
} // namespace

Rect desktop_bounds() {
    const int x = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    return {x, y, x + GetSystemMetrics(SM_CXVIRTUALSCREEN), y + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
}

Rect monitor_bounds(Point screen) { return rect(monitor_details(screen).rcMonitor); }
Rect work_area(Point screen) { return rect(monitor_details(screen).rcWork); }

int monitor_dpi(Point screen) {
    UINT x = 96, y = 96;
    if (FAILED(GetDpiForMonitor(monitor_at(screen), MDT_EFFECTIVE_DPI, &x, &y))) return 96;
    return static_cast<int>(x);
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

Image ScreenGrabber::image() const {
    if (!sampled_) return {};
    Image result(region_.width(), region_.height());
    std::memcpy(result.pixels().data(), bits_, result.pixels().size_bytes());
    result.make_opaque();
    return result;
}

Image capture_screen(Rect screen) {
    ScreenGrabber grabber(screen);
    return grabber.sample() ? grabber.image() : Image{};
}

std::vector<WindowCandidate> capture_candidates(Rect screen) {
    Enumeration result{screen, {}};
    EnumWindows(collect_window, reinterpret_cast<LPARAM>(&result));
    return result.results;
}

void set_excluded_from_capture(HWND hwnd) { SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE); }

} // namespace wsnip::win
