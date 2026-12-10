#pragma once

#include "win/graphics.hpp"

namespace wsnip::win {

inline constexpr size_t text_note_pixel_budget = 1040ull * 1232;
// Collage sources use a fixed 2x raster. Desktop pins pass their target monitor DPI.
Image render_text_note(std::wstring_view text, bool chinese, int dpi = 192);

} // namespace wsnip::win
