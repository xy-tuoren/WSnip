#pragma once

#include "win/preferences.hpp"

namespace wsnip::win {

enum class PreferencesScope { Portable, Local };
inline constexpr size_t preferences_file_limit = 512 * 1024;

std::string encode_preferences(const Preferences& settings, PreferencesScope scope);
bool decode_preferences(std::string_view bytes, PreferencesScope scope, Preferences& settings);

} // namespace wsnip::win
