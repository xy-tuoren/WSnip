#include "win/hotkey_settings.hpp"

#include <type_traits>
#include <utility>

namespace wsnip::win {

ApplyPreferences apply_preferences(HWND host, int first_id, std::array<bool, default_hotkeys.size()>& registered,
                                   Preferences& current, Preferences desired) {
    const auto previous_registration = registered;
    std::array<bool, default_hotkeys.size()> changed{};
    for (size_t i = 0; i < registered.size(); ++i) {
        changed[i] = current.hotkeys[i] != desired.hotkeys[i];
        if (changed[i] && registered[i]) {
            UnregisterHotKey(host, first_id + static_cast<int>(i));
            registered[i] = false;
        }
    }
    const auto bind = [&](size_t i, Hotkey shortcut) {
        return RegisterHotKey(host, first_id + static_cast<int>(i), shortcut.modifiers | MOD_NOREPEAT, shortcut.key) != FALSE;
    };
    const auto restore = [&] {
        for (size_t i = 0; i < registered.size(); ++i) {
            if (changed[i] && registered[i]) UnregisterHotKey(host, first_id + static_cast<int>(i));
        }
        bool restored = true;
        for (size_t i = 0; i < registered.size(); ++i) {
            if (!changed[i]) continue;
            registered[i] = previous_registration[i] && bind(i, current.hotkeys[i]);
            if (previous_registration[i] && !registered[i]) restored = false;
        }
        return restored;
    };
    for (size_t i = 0; i < registered.size(); ++i) {
        if (!changed[i] || !desired.hotkeys[i].key) continue;
        registered[i] = bind(i, desired.hotkeys[i]);
        if (!registered[i]) return restore() ? ApplyPreferences::ShortcutConflict : ApplyPreferences::ShortcutRestoreFailed;
    }
    bool saved = false;
    try { saved = desired.save(); } catch (...) {}
    if (!saved) return restore() ? ApplyPreferences::SaveFailed : ApplyPreferences::ShortcutRestoreFailed;
    static_assert(std::is_nothrow_move_assignable_v<Preferences>);
    current = std::move(desired);
    return ApplyPreferences::Saved;
}

} // namespace wsnip::win
