#pragma once

#include "core/image.hpp"

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <memory>
#include <string_view>

namespace wsnip::win {

using Microsoft::WRL::ComPtr;

inline Point point(POINT p) { return {static_cast<int>(p.x), static_cast<int>(p.y)}; }
inline Rect rect(RECT r) { return {static_cast<int>(r.left), static_cast<int>(r.top), static_cast<int>(r.right), static_cast<int>(r.bottom)}; }
inline RECT native(Rect r) { return {r.left, r.top, r.right, r.bottom}; }
inline D2D1_POINT_2F vector(Point p) { return D2D1::Point2F(static_cast<float>(p.x), static_cast<float>(p.y)); }
inline D2D1_RECT_F box(Rect r) {
    return D2D1::RectF(static_cast<float>(r.left), static_cast<float>(r.top),
                       static_cast<float>(r.right), static_cast<float>(r.bottom));
}
inline Point screen_cursor() {
    POINT p{};
    GetCursorPos(&p);
    return point(p);
}
inline Point client_cursor(HWND hwnd) {
    POINT p{};
    GetCursorPos(&p);
    ScreenToClient(hwnd, &p);
    return point(p);
}

struct Graphics {
    ComPtr<ID2D1Factory> d2d;
    ComPtr<IDWriteFactory> type;
    mutable std::shared_ptr<struct ToolbarGlyphCache> toolbar_glyphs;
    bool open();
    ComPtr<IDWriteTextLayout> layout(std::wstring_view text, float size, bool semibold,
                                    float width = 2000, float height = 1000) const;
};

struct WindowSurface {
    ComPtr<ID2D1HwndRenderTarget> target;
    ComPtr<ID2D1Bitmap> bitmap;
    bool open(const Graphics& graphics, HWND window, const Image& image, bool full_source = true);
    void reset();
};

// Top-down 32-bit DIB selected into a memory DC for GDI and layered windows.
class BgraDib {
public:
    BgraDib() = default;
    ~BgraDib();
    BgraDib(const BgraDib&) = delete;
    BgraDib& operator=(const BgraDib&) = delete;
    bool resize(Point size);
    HDC dc() const { return dc_; }
    uint32_t* pixels() const { return pixels_; }

private:
    void reset();
    HDC dc_{};
    HBITMAP bitmap_{};
    HGDIOBJ old_{};
    uint32_t* pixels_{};
    Point size_;
};

enum class Appearance { System, Light, Dark };
bool system_dark();
bool dark_appearance(Appearance appearance);
bool high_contrast();

struct Palette {
    D2D1_COLOR_F panel;
    D2D1_COLOR_F edge;
    D2D1_COLOR_F ink;
    D2D1_COLOR_F muted;
    D2D1_COLOR_F hover;
    D2D1_COLOR_F selected;
    D2D1_COLOR_F blue;
    D2D1_COLOR_F blue_fill;
    D2D1_COLOR_F on_blue;
    bool contrast{};
    static Palette load(Appearance appearance);
};

D2D1_COLOR_F color(uint32_t argb);
ComPtr<IWICImagingFactory> imaging_factory();
ComPtr<ID2D1Bitmap> make_bitmap(ID2D1RenderTarget& target, const Image& image);
ComPtr<ID2D1Bitmap> make_bitmap(ID2D1RenderTarget& target, const Image& image, Rect source);
HBITMAP fit_thumbnail_bitmap(const Image& image, Point size);

class Painter {
public:
    Painter(ID2D1RenderTarget& target, const Graphics& graphics);
    ID2D1RenderTarget& target() const { return target_; }
    const Graphics& graphics() const { return graphics_; }
    ID2D1SolidColorBrush* brush(D2D1_COLOR_F fill);
    void fill(Rect area, D2D1_COLOR_F fill);
    void border(Rect area, D2D1_COLOR_F ink, float thickness = 1);
    void round(Rect area, float radius, D2D1_COLOR_F fill);
    void round_border(Rect area, float radius, D2D1_COLOR_F ink, float thickness = 1);
    void line(Point from, Point to, D2D1_COLOR_F ink, float thickness = 1);
    void circle(Point center, float radius, D2D1_COLOR_F fill);
    void ring(Point center, float radius, D2D1_COLOR_F ink, float thickness = 1);
    Point measure(std::wstring_view value, float size, bool semibold = false) const;
    void text(Point origin, std::wstring_view value, float size, D2D1_COLOR_F ink, bool semibold = false);
    void centered(Rect area, std::wstring_view value, float size, D2D1_COLOR_F ink, bool semibold = false);

private:
    ID2D1RenderTarget& target_;
    const Graphics& graphics_;
    ComPtr<ID2D1SolidColorBrush> brush_;
};

} // namespace wsnip::win
