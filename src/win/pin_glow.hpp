#pragma once

#include "win/graphics.hpp"

namespace wsnip::win {

class PinGlow {
public:
    enum class Mode { Idle, Active, Passthrough };

    PinGlow() = default;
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
        COLORREF outline{};
        bool operator==(const Style&) const = default;
    };
    struct Side {
        HWND window{};
        Rect screen;
        Rect image;
    };
    std::array<Side, 4> sides_{};
    Style style_{};
};

// Recognize the rounded edges of a cropped screenshot from its alpha channel.
double pin_corner_ratio(const Image& image);

} // namespace wsnip::win
