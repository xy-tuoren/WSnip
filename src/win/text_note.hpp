#pragma once

#include "win/graphics.hpp"

namespace wsnip::win {

inline constexpr size_t text_note_pixel_budget = 1040ull * 1232;
Image render_text_note(std::wstring_view text, bool chinese);

} // namespace wsnip::win
