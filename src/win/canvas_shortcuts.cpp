#include "win/canvas_shortcuts.hpp"

#include <algorithm>

namespace wsnip::win {

bool plain_canvas_shift(const std::array<BYTE, 256>& key_state) {
    if (key_state[VK_LSHIFT] & key_state[VK_RSHIFT] & 0x80) return false;
    for (size_t key = 0; key < key_state.size(); ++key) {
        if (key == VK_SHIFT || key == VK_LSHIFT || key == VK_RSHIFT) continue;
        if (key_state[key] & 0x80) return false;
    }
    return true;
}

std::optional<CanvasAction> canvas_action(const CanvasKeys& keys, UINT key) {
    if (!accepts_canvas_key(key)) return {};
    const auto found = std::find(keys.begin(), keys.end(), key);
    if (found == keys.end()) return {};
    return static_cast<CanvasAction>(found - keys.begin());
}

bool valid_canvas_keys(const CanvasKeys& keys) {
    for (size_t i = 0; i < keys.size(); ++i) {
        if (canvas_action(keys, keys[i]) != static_cast<CanvasAction>(i)) return false;
    }
    return true;
}

std::optional<CanvasAction> bind_canvas_key(CanvasKeys& keys, CanvasAction action, UINT key) {
    auto& current = keys[canvas_index(action)];
    if (current == key || !accepts_canvas_key(key)) return {};
    const auto other = canvas_action(keys, key);
    if (other) keys[canvas_index(*other)] = current;
    current = key;
    return other;
}

std::wstring canvas_key_name(UINT key) {
    if (key >= 'A' && key <= 'Z') return std::wstring(1, static_cast<wchar_t>(key));
    const auto character = MapVirtualKeyW(key, MAPVK_VK_TO_CHAR);
    if (character >= 0x20 && character <= 0xffff && character != 0x7f)
        return std::wstring(1, static_cast<wchar_t>(character));
    switch (key) {
    case VK_OEM_1: return L";";
    case VK_OEM_7: return L"'";
    case VK_OEM_COMMA: return L",";
    case VK_OEM_PERIOD: return L".";
    case VK_OEM_5: return L"\\";
    default: return {};
    }
}

} // namespace wsnip::win
