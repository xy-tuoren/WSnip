#include "win/pin_glow.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"

#include <cmath>
#include <vector>

namespace wsnip::win {
namespace {
constexpr auto class_name = L"WSnip.PinGlow";
constexpr auto grip_class = L"WSnip.PinResizeBand";
constexpr int grip_outer_dip = 4;

LRESULT CALLBACK glow_message(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    switch (message) {
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    default: return DefWindowProcW(window, message, wp, lp);
    }
}

HWND create_side(HWND pin, WNDPROC grip_proc) {
    WNDCLASSW cls{};
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpfnWndProc = grip_proc ? grip_proc : glow_message;
    cls.lpszClassName = grip_proc ? grip_class : class_name;
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return nullptr;
    const DWORD style = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_LAYERED;
    return CreateWindowExW(grip_proc ? style : style | WS_EX_TRANSPARENT,
                           cls.lpszClassName, nullptr, WS_POPUP, 0, 0, 0, 0, pin, nullptr, cls.hInstance, nullptr);
}

int contour_radius(Rect image, double ratio) {
    const auto half = std::min(image.width(), image.height()) / 2;
    return static_cast<int>(std::lround(half * ratio));
}

double axis_offset(double pixel_center, int lower, int upper, int radius) {
    return std::max(lower + radius - pixel_center, pixel_center - (upper - radius));
}

double contour_distance(double x, double y, int radius) {
    if (radius && x > 0 && y > 0) return std::sqrt(x * x + y * y) - radius;
    return std::max(x, y) - radius;
}

uint32_t premultiplied(double alpha, double red, double green, double blue) {
    const auto channel = [](double component) { return static_cast<uint32_t>(std::lround(component)); };
    return (channel(alpha * 255) << 24) | (channel(alpha * red) << 16) |
           (channel(alpha * green) << 8) | channel(alpha * blue);
}

std::vector<uint32_t> glow_palette(PinGlow::Mode mode, int percent, int dpi, int pad,
                                   bool contrast, COLORREF outline, COLORREF backing) {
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
            // The window behind the pin may use the very same color as
            // the outline. Keep both halves of the system color pair.
            const auto color = distance <= 1 ? outline : backing;
            colors[index] = premultiplied(1, GetRValue(color), GetGValue(color), GetBValue(color));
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

void draw_side(BgraDib& dib, Point size, Rect image, int radius, const std::vector<uint32_t>& colors, int grip_pad) {
    for (int y = 0; y < size.y; ++y) {
        auto* line = dib.pixels() + static_cast<size_t>(y) * size.x;
        const double dy = axis_offset(y + 0.5, image.top, image.bottom, radius);
        for (int x = 0; x < size.x; ++x) {
            const double dx = axis_offset(x + 0.5, image.left, image.right, radius);
            const double distance = contour_distance(dx, dy, radius);
            if (grip_pad) {
                // Layered windows route input only on nonzero alpha pixels. A separate mask
                // lets the wider glow remain click-through even at high opacity.
                line[x] = distance > 0 && distance <= grip_pad ? 0x01000000u : 0;
                continue;
            }
            const auto index = static_cast<size_t>(std::max(0.0, distance * 4.0 + 0.5));
            line[x] = index < colors.size() ? colors[index] : 0;
        }
    }
}
} // namespace

PinGlow::~PinGlow() { reset(); }

void PinGlow::reset() {
    reset_sides(grips_);
    reset_sides(sides_);
}

void PinGlow::reset_sides(Perimeter& sides) {
    for (auto& side : sides) {
        const auto window = side.window;
        side = {};
        if (window) DestroyWindow(window);
    }
}

void PinGlow::update(HWND pin, Rect image, int dpi, double corner_ratio, Mode mode, int percent, BYTE opacity) {
    if (image.empty()) { reset(); return; }
    const bool contrast = high_contrast();
    // Click-through dims the image. The two system contrast colors on
    // its separate outline must remain opaque over any background.
    if (contrast) opacity = 255;
    const bool idle = mode == Mode::Idle;
    const auto outline = contrast ? GetSysColor(idle ? COLOR_WINDOWTEXT : COLOR_HIGHLIGHT) : COLORREF{};
    const auto backing = contrast ? GetSysColor(idle ? COLOR_WINDOW : COLOR_HIGHLIGHTTEXT) : COLORREF{};
    const int radius = contour_radius(image, corner_ratio);
    const Style style{dpi, radius, mode, percent, opacity, contrast, outline, backing};
    const auto desktop = desktop_bounds();
    // Monitor and resize events can repeat even when these strips did not change.
    // Position-only updates reuse the system's layered surfaces. The image stays
    // on its own window, so rectangular pins use buffers proportional to the perimeter.
    const int top = image.top + radius;
    const int bottom = std::max(top, image.bottom - radius);
    BgraDib pixels;
    const auto update_sides = [&](Perimeter& sides, int pad, WNDPROC grip_proc, bool reuse) {
        const auto outer = image.inflated(pad);
        const std::array bounds{
            Rect{outer.left, outer.top, outer.right, top}, Rect{outer.left, bottom, outer.right, outer.bottom},
            Rect{outer.left, top, image.left, bottom}, Rect{image.right, top, outer.right, bottom},
        };
        std::vector<uint32_t> colors;
        for (size_t i = 0; i < sides.size(); ++i) {
            auto& side = sides[i];
            const auto screen = intersect(bounds[i], desktop);
            if (screen.empty()) {
                if (side.window) DestroyWindow(side.window);
                side = {};
                continue;
            }
            const auto content = image.offset(-screen.left, -screen.top);
            const Point size{screen.width(), screen.height()};
            if (side.window && reuse && content == side.image &&
                size == Point{side.screen.width(), side.screen.height()}) {
                if (screen != side.screen && SetWindowPos(side.window, nullptr, screen.left, screen.top, 0, 0,
                                                           SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOSIZE)) side.screen = screen;
                continue;
            }
            if (!side.window) side.window = create_side(pin, grip_proc);
            if (!side.window) continue;
            if (pixels.resize(size)) {
                if (!grip_proc && colors.empty()) colors = glow_palette(mode, percent, dpi, pad, contrast, outline, backing);
                draw_side(pixels, size, content, radius, colors, grip_proc ? pad : 0);
                POINT to{screen.left, screen.top}, from{};
                SIZE dimensions{size.x, size.y};
                BLENDFUNCTION blend{AC_SRC_OVER, 0, grip_proc ? BYTE{255} : opacity, AC_SRC_ALPHA};
                if (UpdateLayeredWindow(side.window, nullptr, &to, &dimensions, pixels.dc(), &from, 0, &blend, ULW_ALPHA)) {
                    if (!IsWindowVisible(side.window)) {
                        // Keep owned popups next to their pin so a pin above it covers both bands.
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
    };
    if (mode != Mode::Idle || percent != 0)
        update_sides(sides_, dip(contrast ? 2 : 14, dpi), nullptr, style == style_);
    else reset_sides(sides_);
    if (mode != Mode::Passthrough)
        update_sides(grips_, dip(grip_outer_dip, dpi), grip_proc_, style.dpi == style_.dpi && style.radius == style_.radius);
    else reset_sides(grips_);
    style_ = style;
}

Handle pin_resize_grip(Rect image, Point pointer, int dpi, double corner_ratio) {
    const int reach = dip(grip_outer_dip, dpi);
    if (image.empty() || !image.inflated(reach).contains(pointer)) return Handle::None;
    const int half = std::max(1, (std::min(image.width(), image.height()) - 1) / 2);
    const int corner = std::min(dip(14, dpi), half);
    const int edge = std::min(dip(7, dpi), half);
    const bool west = pointer.x < image.left + image.width() / 2;
    const bool north = pointer.y < image.top + image.height() / 2;
    const auto horizontal = west ? Handle::W : Handle::E;
    const auto vertical = north ? Handle::N : Handle::S;
    const auto diagonal = north ? (west ? Handle::NW : Handle::NE) : (west ? Handle::SW : Handle::SE);
    const double x = pointer.x + 0.5, y = pointer.y + 0.5;
    const double dx = west ? x - image.left : image.right - x;
    const double dy = north ? y - image.top : image.bottom - y;
    const int radius = contour_radius(image, corner_ratio);
    if (radius > 0 && dx < radius && dy < radius) {
        const double from_center_x = radius - dx, from_center_y = radius - dy;
        const auto distance = contour_distance(from_center_x, from_center_y, radius);
        if (distance > reach || distance < -std::max(edge, std::min(dip(11, dpi), corner))) return Handle::None;
        constexpr double tangent = 0.245; // tan(0.24 radians) at the join with a straight edge.
        if (radius > corner) {
            if (from_center_y < from_center_x * tangent) return horizontal;
            if (from_center_x < from_center_y * tangent) return vertical;
        }
        return diagonal;
    }
    if (dx <= corner && dy <= corner && (radius == 0 || dx <= edge || dy <= edge)) return diagonal;
    if (dx <= edge) return horizontal;
    if (dy <= edge) return vertical;
    return Handle::None;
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
