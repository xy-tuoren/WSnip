#pragma once

#include "win/preferences.hpp"

namespace wsnip::win {

std::wstring build_diagnostic_report(const Preferences& prefs, const std::filesystem::path& log_directory);

} // namespace wsnip::win
