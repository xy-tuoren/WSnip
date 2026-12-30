#pragma once

// Only fixed, locally generated content on the opt-in hosted input desktop.
#include "environment.hpp"
#include "win/image_io.hpp"
#include "win/screen.hpp"

#include <dwmapi.h>
#include <stdexcept>

namespace desktop_test {
inline void save_view(HWND window, const std::wstring& file, HWND help = nullptr, wsnip::Rect part = {}) {
    using namespace wsnip;
    using namespace wsnip::win;
    const auto require = [](bool ok, const char* reason) { if (!ok) throw std::runtime_error(reason); };
    DWORD pid{};
    GetWindowThreadProcessId(window, &pid);
    require(window && pid == GetCurrentProcessId() && IsWindowVisible(window), "Require our own visible fixture window");
    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    DwmFlush();
    RECT bounds{};
    require(GetClientRect(window, &bounds) != FALSE, "Measure the fixture client area");
    if (!part.empty()) {
        require(intersect(part, rect(bounds)) == part, "Limit the requested surface to the fixture client");
        bounds = native(part);
    }
    MapWindowPoints(window, nullptr, reinterpret_cast<POINT*>(&bounds), 2);
    const auto box = rect(bounds);
    const auto work = work_area({box.left, box.top});
    require(!box.empty() && intersect(box, work) == box && box.width() <= 2200 && box.height() <= 1800,
          "The entire fixture client must fit on screen");
    const auto visible = [&] {
        if (!desktop_test::hosted_view_desktop() || GetForegroundWindow() != window) return false;
        if (help) {
            RECT bubble{};
            DWORD owner{};
            GetWindowThreadProcessId(help, &owner);
            if (owner != pid || GetWindow(help, GW_OWNER) != window || !IsWindowVisible(help) ||
                !GetWindowRect(help, &bubble) || intersect(box, rect(bubble)) != rect(bubble) ||
                WindowFromPoint({(bubble.left + bubble.right) / 2, (bubble.top + bubble.bottom) / 2}) != help)
                return false;
        }
        for (const int x : {box.left + 10, (box.left + box.right) / 2, box.right - 11})
            for (const int y : {box.top + 10, (box.top + box.bottom) / 2, box.bottom - 11}) {
                const auto surface = GetAncestor(WindowFromPoint({x, y}), GA_ROOT);
                if (surface != window && (!help || surface != help)) return false;
            }
        return true;
    };
    require(visible(), "The fixture must own the unobscured foreground");
    const auto pixels = capture_screen(box);
    require(visible() && !pixels.empty(), "Read the fixture client on the private desktop");
    require(save_image(pixels, ImageFormat::PNG, L"window-views\\" + file + L".png"), "Save the fixture client");
}

inline void size_view(HWND panel, int width, int height) {
    using namespace wsnip;
    using namespace wsnip::win;
    if (!hosted_view_desktop()) throw std::runtime_error("Require the disposable input desktop");
    const auto work = work_area({0, 0});
    const auto dpi = GetDpiForWindow(panel);
    width = std::min(work.width() - 16, MulDiv(width, dpi, 96));
    height = std::min(work.height() - 16, MulDiv(height, dpi, 96));
    if (width < 420 || height < 300 ||
        !SetWindowPos(panel, nullptr, work.left + (work.width() - width) / 2, work.top + (work.height() - height) / 2,
                      width, height, SWP_NOZORDER | SWP_SHOWWINDOW))
        throw std::runtime_error("Place the result fixture within the work area");
    SetForegroundWindow(panel);
}
} // namespace desktop_test
