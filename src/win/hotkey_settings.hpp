#pragma once

#include "win/preferences.hpp"

namespace wsnip::win {

enum class ApplyPreferences { Saved, ShortcutConflict, SaveFailed, ShortcutRestoreFailed };

ApplyPreferences apply_preferences(HWND host, int first_id, std::array<bool, default_hotkeys.size()>& registered,
                                   Preferences& current, Preferences desired);

} // namespace wsnip::win
