#pragma once

#include "win/preferences.hpp"

namespace wsnip::win {

// Opens the zero-resident Quick Tips welcome card window (modal to owner, freed immediately on close).
void show_quick_tips(HWND owner, const Preferences& prefs);

} // namespace wsnip::win
