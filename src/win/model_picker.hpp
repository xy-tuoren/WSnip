#pragma once

#include "win/preferences.hpp"

namespace wsnip::win {

std::wstring choose_translation_model(HWND owner, const Preferences& prefs, std::span<const std::wstring> models,
                                      std::wstring_view current);

} // namespace wsnip::win
