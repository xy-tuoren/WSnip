#pragma once

#include "win/preferences.hpp"

#include <optional>

namespace wsnip::win {

std::filesystem::path choose_preferences_file(HWND owner, const Preferences& prefs, bool exporting, HRESULT& status);
void show_diagnostic_report(HWND owner, const Preferences& prefs, const std::filesystem::path& log_directory);
std::optional<int> choose_pin_glow(HWND owner, const Preferences& prefs);
std::wstring service_test_excerpt(std::wstring sample, size_t limit);

} // namespace wsnip::win
