#pragma once

#include "win/preferences_format.hpp"

namespace wsnip::win {

bool export_preferences_file(const std::filesystem::path& destination, const Preferences& settings);
bool import_preferences_file(const std::filesystem::path& source, Preferences& settings);

} // namespace wsnip::win
