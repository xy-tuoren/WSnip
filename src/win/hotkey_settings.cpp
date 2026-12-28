#include "win/hotkey_settings.hpp"

#include <type_traits>
#include <utility>

namespace wsnip::win {
namespace {
constexpr Hotkeys alt_letters{{
    {MOD_ALT, 'A'}, {MOD_ALT, 'T'}, {MOD_ALT, 'S'}, {MOD_ALT, 'W'}, {}, {},
    {MOD_ALT, 'R'}, {MOD_ALT, 'Q'}, {MOD_ALT, 'X'}, {MOD_ALT | MOD_SHIFT, 'X'},
    {MOD_ALT, 'E'}, {MOD_ALT, 'D'}, {MOD_ALT, 'L'}, {},
}};
constexpr Hotkeys ctrl_digits{{
    {MOD_CONTROL, '1'}, {MOD_CONTROL, '2'}, {MOD_CONTROL, '3'}, {MOD_CONTROL, '8'}, {}, {},
    {MOD_CONTROL, '7'}, {MOD_CONTROL, '0'}, {MOD_CONTROL, '4'}, {MOD_CONTROL | MOD_SHIFT, '4'},
    {MOD_CONTROL, '6'}, {MOD_CONTROL, '5'}, {MOD_CONTROL, '9'}, {},
}};
constexpr Hotkeys function_keys{{
    {0, VK_F1}, {0, VK_F2}, {0, VK_F3}, {0, VK_F8}, {}, {},
    {0, VK_F7}, {0, VK_F10}, {0, VK_F4}, {MOD_SHIFT, VK_F4},
    {0, VK_F6}, {0, VK_F5}, {0, VK_F9}, {},
}};

bool bind_hotkey(HWND host, int first_id, size_t index, Hotkey key) {
    if (key.double_tap) {
        if (key.is_modifier_only()) {
            return key.modifiers == MOD_CONTROL || key.modifiers == MOD_ALT || key.modifiers == MOD_SHIFT;
        }
        return key.key != 0 && key.key <= 255;
    }
    return RegisterHotKey(host, first_id + static_cast<int>(index), key.modifiers | MOD_NOREPEAT, key.key) != FALSE;
}

void unbind_hotkey(HWND host, int first_id, size_t index, Hotkey key) {
    if (!key.double_tap) UnregisterHotKey(host, first_id + static_cast<int>(index));
}

bool has_duplicate(const Hotkeys& keys, size_t index) {
    const auto& cur = keys[index];
    if (!cur.key) return false;
    for (size_t i = 0; i < keys.size(); ++i) {
        if (i == index || !keys[i].key) continue;
        // Same modifier + key conflicts even when one binding is single-tap and the other is double-tap.
        if (keys[i].modifiers == cur.modifiers && keys[i].key == cur.key) return true;
    }
    return false;
}
} // namespace

std::wstring shortcut_text(Hotkey shortcut) {
    if (!shortcut.key) return {};
    if (shortcut.is_modifier_only()) {
        if (shortcut.modifiers == MOD_CONTROL) return L"Ctrl×2";
        if (shortcut.modifiers == MOD_ALT) return L"Alt×2";
        if (shortcut.modifiers == MOD_SHIFT) return L"Shift×2";
        return L"";
    }
    std::wstring result;
    if (shortcut.modifiers & MOD_CONTROL) result += L"Ctrl+";
    if (shortcut.modifiers & MOD_ALT) result += L"Alt+";
    if (shortcut.modifiers & MOD_SHIFT) result += L"Shift+";
    if (shortcut.key >= VK_F1 && shortcut.key <= VK_F24) {
        result += L"F" + std::to_wstring(shortcut.key - VK_F1 + 1);
    } else {
        const auto scan = MapVirtualKeyW(shortcut.key, MAPVK_VK_TO_VSC_EX);
        const auto scan_bits = ((scan & 0xff) << 16) | ((scan & 0xff00) ? 0x01000000 : 0);
        wchar_t name[64]{};
        if (GetKeyNameTextW(static_cast<LONG>(scan_bits), name, static_cast<int>(std::size(name)))) result += name;
        else result += std::to_wstring(shortcut.key);
    }
    if (shortcut.double_tap) result += L" ×2";
    return result;
}

std::wstring selection_bar_help(const Preferences& prefs, const HotkeyRegistrations& registered) {
    constexpr auto index = static_cast<size_t>(Shortcut::Translation);
    const auto shortcut = prefs.hotkeys[index];
    const auto name = shortcut_text(shortcut);
    if (prefs.hotkeys_enabled && registered[index] && !name.empty() && !copy_double_tap(shortcut)) {
        return prefs.chinese() ? L"没弹出？选字后按 " + name + L" 翻译，留意增强划词提示。"
                               : L"No bar? Press " + name + L". Try Enhanced Selection if offered.";
    }
    return prefs.label(L"没弹出？选字后从托盘打开「划词与文本翻译」，留意增强划词提示。",
                       L"No bar? Use Text translation in the tray. Try Enhanced Selection if offered.");
}

const Hotkeys& preset_hotkeys(ShortcutPreset preset) {
    switch (preset) {
    case ShortcutPreset::AltLetters: return alt_letters;
    case ShortcutPreset::CtrlDigits: return ctrl_digits;
    case ShortcutPreset::FunctionKeys: return function_keys;
    default: return default_hotkeys;
    }
}

ShortcutStatus shortcut_status(const Hotkeys& keys, const HotkeyRegistrations& registered, size_t index) {
    if (!keys[index].key) return ShortcutStatus::Unassigned;
    if (registered[index]) return ShortcutStatus::Active;
    return has_duplicate(keys, index) ? ShortcutStatus::Duplicate : ShortcutStatus::Unavailable;
}

void register_missing_hotkeys(HWND host, int first_id, const Hotkeys& keys, HotkeyRegistrations& registered) {
    for (size_t i = 0; i < registered.size(); ++i) {
        if (registered[i] || !keys[i].key) continue;
        // Use the same ordering at startup and on an explicit retry.
        bool bound_to_other_action = false;
        for (size_t j = 0; j < registered.size(); ++j) {
            if (registered[j] && keys[j] == keys[i]) {
                bound_to_other_action = true;
                break;
            }
        }
        if (!bound_to_other_action) registered[i] = bind_hotkey(host, first_id, i, keys[i]);
    }
}

PreferenceChange apply_preferences(HWND host, int first_id, HotkeyRegistrations& registered,
                                   Preferences& current, Preferences desired) {
    const auto previous_registration = registered;
    // Resuming restores available bindings as on startup. Edits applied while enabled remain atomic.
    const bool resuming = desired.hotkeys_enabled && !current.hotkeys_enabled && desired.hotkeys == current.hotkeys;
    std::array<bool, default_hotkeys.size()> changed{};
    for (size_t i = 0; i < registered.size(); ++i) {
        const bool binding_changed = current.hotkeys[i] != desired.hotkeys[i];
        changed[i] = binding_changed || current.hotkeys_enabled != desired.hotkeys_enabled;
        if (binding_changed && desired.hotkeys[i].key && has_duplicate(desired.hotkeys, i))
            return {ApplyPreferences::ShortcutConflict, i};
    }
    for (size_t i = 0; i < registered.size(); ++i) {
        if (changed[i] && registered[i]) {
            unbind_hotkey(host, first_id, i, current.hotkeys[i]);
            registered[i] = false;
        }
    }
    const auto restore = [&] {
        for (size_t i = 0; i < registered.size(); ++i) {
            if (changed[i] && registered[i]) unbind_hotkey(host, first_id, i, desired.hotkeys[i]);
        }
        bool restored = true;
        for (size_t i = 0; i < registered.size(); ++i) {
            if (!changed[i]) continue;
            registered[i] = previous_registration[i] && bind_hotkey(host, first_id, i, current.hotkeys[i]);
            if (previous_registration[i] && !registered[i]) restored = false;
        }
        return restored;
    };
    for (size_t i = 0; i < registered.size(); ++i) {
        if (!desired.hotkeys_enabled || resuming || !changed[i] || !desired.hotkeys[i].key) continue;
        registered[i] = bind_hotkey(host, first_id, i, desired.hotkeys[i]);
        if (!registered[i])
            return {restore() ? ApplyPreferences::ShortcutConflict : ApplyPreferences::ShortcutRestoreFailed, i};
    }
    bool saved = false;
    try { saved = desired.save(); } catch (...) {}
    if (!saved) return {restore() ? ApplyPreferences::SaveFailed : ApplyPreferences::ShortcutRestoreFailed};
    static_assert(std::is_nothrow_move_assignable_v<Preferences>);
    current = std::move(desired);
    if (resuming) register_missing_hotkeys(host, first_id, current.hotkeys, registered);
    return {ApplyPreferences::Saved};
}

} // namespace wsnip::win
