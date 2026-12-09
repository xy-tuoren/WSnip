#include "win/pin_glow.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"

#include <cmath>
#include <vector>

namespace wsnip::win {
namespace {
constexpr auto class_name = L"WSnip.PinGlow";

LRESULT CALLBACK glow_message(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    switch (message) {
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    default: return DefWindowProcW(window, message, wp, lp);
    }
}

HWND create_side(HWND pin) {
    WNDCLASSW cls{};
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpfnWndProc = glow_message;
    cls.lpszClassName = class_name;
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return nullptr;
    return CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT,
                           class_name, nullptr, WS_POPUP, 0, 0, 0, 0, pin, nullptr, cls.hInstance, nullptr);
}

uint32_t premultiplied(double alpha, double red, double green, double blue) {
    const auto channel = [](double component) { return static_cast<uint32_t>(std::lround(component)); };
    return (channel(alpha * 255) << 24) | (channel(alpha * red) << 16) |
           (channel(alpha * green) << 8) | channel(alpha * blue);
}

std::vector<uint32_t> glow_palette(PinGlow::Mode mode, int percent, int dpi, int pad, bool contrast, COLORREF outline) {
    // Sample the falloff at quarter-pixel intervals and share it across all four sides.
    std::vector<uint32_t> colors(static_cast<size_t>(4 * pad + 1));
    const double strength = percent / 100.0;
    const bool active = mode == PinGlow::Mode::Active;
    const bool idle = mode == PinGlow::Mode::Idle;
    const double effective = active ? std::max(0.35, strength) : strength;
    const double spread = idle ? 2.5 + 5.0 * effective : 2.8 + 6.0 * effective;
    for (size_t index = 1; index < colors.size(); ++index) {
        const double distance = index * 24.0 / dpi;
        if (contrast) {
            if (distance <= 2) colors[index] = premultiplied(1, GetRValue(outline), GetGValue(outline), GetBValue(outline));
            continue;
        }
        const double taper = 1.0 - static_cast<double>(index) / (colors.size() - 1);
        const double scaled = distance / spread;
        const double fog = std::exp(-2 * scaled * scaled) * taper;
        const double line = std::clamp(1.45 - distance, 0.0, 1.0);
        if (idle) {
            const double white = (0.27 + 0.34 * strength) * line + (0.12 + 0.24 * strength) * fog;
            const double shadow = (0.16 + 0.21 * strength) * fog;
            const double alpha = std::min(1.0, white + shadow * (1 - white));
            const double gray = alpha > 0 ? (255 * white / alpha) : 0;
            colors[index] = premultiplied(alpha, gray, gray, gray);
        } else {
            const double alpha = std::min(1.0, (active ? 0.89 : 0.56) * line + (0.16 + 0.25 * effective) * fog);
            colors[index] = premultiplied(alpha, 76, 158, 255);
        }
    }
    return colors;
}

void draw_side(BgraDib& dib, Point size, Rect image, int radius, const std::vector<uint32_t>& colors) {
    const auto radius_f = static_cast<double>(radius);
    for (int y = 0; y < size.y; ++y) {
        auto* line = dib.pixels() + static_cast<size_t>(y) * size.x;
        const double py = y + 0.5;
        const double dy = std::max({image.top + radius_f - py, py - (image.bottom - radius_f), 0.0});
        for (int x = 0; x < size.x; ++x) {
            const double px = x + 0.5;
            const double dx = std::max({image.left + radius_f - px, px - (image.right - radius_f), 0.0});
            const double distance = (dx > 0 && dy > 0 ? std::sqrt(dx * dx + dy * dy) : std::max(dx, dy)) - radius_f;
            // The decoration is confined to the outside of the image contour.
            const auto index = static_cast<size_t>(std::max(0.0, distance * 4.0 + 0.5));
            line[x] = index < colors.size() ? colors[index] : 0;
        }
    }
}
} // namespace

PinGlow::~PinGlow() { reset(); }

void PinGlow::reset() {
    for (auto& side : sides_) {
        const auto window = side.window;
        side = {};
        if (window) DestroyWindow(window);
    }
}

void PinGlow::update(HWND pin, Rect image, int dpi, double corner_ratio, Mode mode, int percent, BYTE opacity) {
    if (image.empty() || (mode == Mode::Idle && percent == 0)) { reset(); return; }
    const bool contrast = high_contrast();
    const auto outline = contrast ? GetSysColor(mode == Mode::Idle ? COLOR_WINDOWTEXT : COLOR_HIGHLIGHT) : COLORREF{};
    const int half = std::min(image.width(), image.height()) / 2;
    const int radius = static_cast<int>(std::lround(half * corner_ratio));
    const Style style{dpi, radius, mode, percent, opacity, contrast, outline};
    const int pad = dip(contrast ? 2 : 14, dpi);
    const auto outer = image.inflated(pad);
    const auto desktop = desktop_bounds();
    // Monitor and resize events can repeat even when these strips did not change.
    // Position-only updates reuse the system's layered surfaces. The image stays
    // on its own window, so rectangular pins use buffers proportional to the perimeter.
    const int top = image.top + radius;
    const int bottom = std::max(top, image.bottom - radius);
    const std::array bounds{
        Rect{outer.left, outer.top, outer.right, top}, Rect{outer.left, bottom, outer.right, outer.bottom},
        Rect{outer.left, top, image.left, bottom}, Rect{image.right, top, outer.right, bottom},
    };
    std::vector<uint32_t> colors;
    BgraDib pixels;
    for (size_t i = 0; i < sides_.size(); ++i) {
        auto& side = sides_[i];
        const auto screen = intersect(bounds[i], desktop);
        if (screen.empty()) {
            if (side.window) DestroyWindow(side.window);
            side = {};
            continue;
        }
        const auto content = image.offset(-screen.left, -screen.top);
        const Point size{screen.width(), screen.height()};
        if (side.window && style == style_ && content == side.image &&
            size == Point{side.screen.width(), side.screen.height()}) {
            if (screen != side.screen && SetWindowPos(side.window, nullptr, screen.left, screen.top, 0, 0,
                                                       SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOSIZE)) side.screen = screen;
            continue;
        }
        if (!side.window) side.window = create_side(pin);
        if (!side.window) continue;
        if (pixels.resize(size)) {
            if (colors.empty()) colors = glow_palette(mode, percent, dpi, pad, contrast, outline);
            draw_side(pixels, size, content, radius, colors);
            POINT to{screen.left, screen.top}, from{};
            SIZE dimensions{size.x, size.y};
            BLENDFUNCTION blend{AC_SRC_OVER, 0, opacity, AC_SRC_ALPHA};
            if (UpdateLayeredWindow(side.window, nullptr, &to, &dimensions, pixels.dc(), &from, 0, &blend, ULW_ALPHA)) {
                if (!IsWindowVisible(side.window)) {
                    // Owned topmost popups start at the front of the topmost band.
                    // Place each strip next to its pin so a pin above it covers the glow.
                    const auto above_pin = GetWindow(pin, GW_HWNDPREV);
                    const UINT flags = SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW;
                    SetWindowPos(side.window, above_pin ? above_pin : HWND_TOPMOST, 0, 0, 0, 0,
                                 flags | (above_pin == side.window ? SWP_NOZORDER : 0));
                }
                side.screen = screen;
                side.image = content;
                continue;
            }
        }
        DestroyWindow(side.window);
        side = {};
    }
    style_ = style;
}

double pin_corner_ratio(const Image& image) {
    const int width = image.width(), height = image.height();
    const int side = std::min(width, height) / 2;
    if (side < 8) return 0;
    const auto alpha = [&](int x, int y) { return image.row(y)[x] >> 24; };
    if (alpha(width / 2, 0) < 200 || alpha(width / 2, height - 1) < 200 ||
        alpha(0, height / 2) < 200 || alpha(width - 1, height / 2) < 200) return 0;
    std::array<double, 4> radii{};
    for (size_t index = 0; index < radii.size(); ++index) {
        const auto corner_alpha = [&](int x, int y) {
            return alpha(index & 1 ? width - 1 - x : x, index & 2 ? height - 1 - y : y);
        };
        auto before = corner_alpha(0, 0);
        if (before >= 64) return 0;
        for (int p = 1; p < side; ++p) {
            const auto after = corner_alpha(p, p);
            if (after >= 128) {
                constexpr double diagonal = 1 - 0.7071067811865475244;
                radii[index] = (p - 0.5 + (128.0 - before) / (after - before)) / diagonal;
                // Confirm the arc approaches the edge at the expected height.
                const double r = radii[index];
                if (r > side + 3) return 0;
                const int edge = static_cast<int>(std::floor(r - std::sqrt(std::max(0.0, r - 0.25)) - 2));
                if (edge > 0 && edge < side && (corner_alpha(0, edge) >= 128 || corner_alpha(edge, 0) >= 128)) return 0;
                break;
            }
            before = after;
        }
        if (radii[index] <= 0) return 0;
    }
    std::ranges::sort(radii);
    const double center = (radii[1] + radii[2]) * 0.5;
    if (radii.back() - radii.front() > std::max(3.0, center * 0.15)) return 0;
    return std::min(1.0, center / side);
}

} // namespace wsnip::win
