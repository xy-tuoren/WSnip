#pragma once

#include "win/preferences.hpp"

#include <optional>

namespace wsnip::win {

enum class ShortcutPreset { Default, AltLetters, CtrlDigits, FunctionKeys };
enum class ShortcutStatus { Unassigned, Active, Duplicate, Unavailable };
enum class ApplyPreferences { Saved, ShortcutConflict, SaveFailed, ShortcutRestoreFailed };

struct PreferenceChange {
    ApplyPreferences outcome;
    std::optional<size_t> blocked_shortcut{};
};

using HotkeyRegistrations = std::array<bool, default_hotkeys.size()>;

const Hotkeys& preset_hotkeys(ShortcutPreset preset);
ShortcutStatus shortcut_status(const Hotkeys& keys, const HotkeyRegistrations& registered, size_t index);
void register_missing_hotkeys(HWND host, int first_id, const Hotkeys& keys, HotkeyRegistrations& registered);
PreferenceChange apply_preferences(HWND host, int first_id, HotkeyRegistrations& registered,
                                   Preferences& current, Preferences desired);

} // namespace wsnip::win
