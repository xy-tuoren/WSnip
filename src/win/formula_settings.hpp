#pragma once

#include "win/formula_service.hpp"
#include "win/preferences.hpp"

namespace wsnip::win {

void edit_formula_credentials(HWND owner, const Preferences& prefs, FormulaService provider);

} // namespace wsnip::win
