#include "win/screen.hpp"

#include <dwmapi.h>
#include <shellscalingapi.h>
#include <cstring>

namespace wsnip::win {
namespace {
HMONITOR monitor_at(Point screen) { return MonitorFromPoint({screen.x, screen.y}, MONITOR_DEFAULTTONEAREST); }

struct DesktopDC {
    HDC value{GetDC(nullptr)};
    ~DesktopDC() { if (value) ReleaseDC(nullptr, value); }
};

struct Dib {
    HDC context{};
    HBITMAP bitmap{};
    HGDIOBJ old{};
    void* bits{};
    ~Dib() {
        if (old && old != HGDI_ERROR) SelectObject(context, old);
        if (bitmap) DeleteObject(bitmap);
        if (context) DeleteDC(context);
    }
};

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

Image capture_screen(Rect screen) {
    if (screen.empty() || static_cast<uint64_t>(screen.width()) * screen.height() > Image::max_pixels) return {};
    DesktopDC dc;
    if (!dc.value) return {};
    Dib dib;
    dib.context = CreateCompatibleDC(dc.value);
    if (!dib.context) return {};
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = screen.width();
    info.bmiHeader.biHeight = -screen.height();
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    dib.bitmap = CreateDIBSection(dc.value, &info, DIB_RGB_COLORS, &dib.bits, nullptr, 0);
    if (!dib.bitmap || !dib.bits) return {};
    dib.old = SelectObject(dib.context, dib.bitmap);
    if (!dib.old || dib.old == HGDI_ERROR) return {};
    if (!BitBlt(dib.context, 0, 0, screen.width(), screen.height(), dc.value, screen.left, screen.top,
                SRCCOPY | CAPTUREBLT)) return {};
    GdiFlush();
    Image image(screen.width(), screen.height());
    std::memcpy(image.pixels().data(), dib.bits, image.pixels().size_bytes());
    image.make_opaque();
    return image;
}

std::vector<WindowCandidate> capture_candidates(Rect screen) {
    Enumeration result{screen, {}};
    EnumWindows(collect_window, reinterpret_cast<LPARAM>(&result));
    return result.results;
}

void set_excluded_from_capture(HWND hwnd) { SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE); }

} // namespace wsnip::win
