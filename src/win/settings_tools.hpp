#pragma once

#include "win/preferences.hpp"

namespace wsnip::win {

std::filesystem::path choose_preferences_file(HWND owner, const Preferences& prefs, bool exporting, HRESULT& status);
void show_diagnostic_report(HWND owner, const Preferences& prefs);

} // namespace wsnip::win
