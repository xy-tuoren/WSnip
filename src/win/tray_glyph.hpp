#pragma once

#include "win/graphics.hpp"

namespace wsnip::win {
inline constexpr UINT tray_open_collage = 248;

void draw_tray_glyph(Painter& pen, ID2D1StrokeStyle* stroke, UINT command, bool submenu,
                     Point center, float scale, D2D1_COLOR_F ink);
}
