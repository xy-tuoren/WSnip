#pragma once

#include "win/graphics.hpp"

namespace wsnip::win {

class PinGlow {
public:
    enum class Mode { Idle, Active, Passthrough };

    explicit PinGlow(WNDPROC grip_proc) : grip_proc_(grip_proc) {}
    ~PinGlow();
    PinGlow(const PinGlow&) = delete;
    PinGlow& operator=(const PinGlow&) = delete;
    void update(HWND pin, Rect image, int dpi, double corner_ratio, Mode mode, int percent, BYTE opacity);
    void reset();

private:
    struct Style {
        int dpi{};
        int radius{};
        Mode mode{};
        int percent{};
        BYTE opacity{};
        bool contrast{};
        COLORREF outline{}, backing{};
        bool operator==(const Style&) const = default;
    };
    struct Side {
        HWND window{};
        Rect screen;
        Rect image;
    };
    using Perimeter = std::array<Side, 4>;
    static void reset_sides(Perimeter& sides);
    Perimeter sides_{};
    Perimeter grips_{};
    WNDPROC grip_proc_;
    Style style_{};
};

// Recognize the rounded edges of a cropped screenshot from its alpha channel.
double pin_corner_ratio(const Image& image);
Handle pin_resize_grip(Rect image, Point pointer, int dpi, double corner_ratio);

} // namespace wsnip::win
