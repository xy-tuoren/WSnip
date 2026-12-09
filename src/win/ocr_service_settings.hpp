#pragma once

#include "win/ocr_service.hpp"
#include "win/preferences.hpp"

namespace wsnip::win {

void choose_ocr_service_settings(HWND owner, HWND anchor, const Preferences& prefs);

} // namespace wsnip::win
