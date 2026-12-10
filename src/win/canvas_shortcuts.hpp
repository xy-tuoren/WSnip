#pragma once

#include <windows.h>

#include <array>
#include <optional>
#include <string>

namespace wsnip::win {

enum class CanvasAction : size_t {
    Copy, Save, Pin, Ocr, Translate, Scroll, Record, Cancel,
    Rectangle, Arrow, Pen, Text, Number, Mosaic, Blur, Eraser, Capsule,
    Radius, Watermark, MatchWindow, CopyColor, CopyPosition, ToggleSnap, ToggleHints,
    ToggleMagnifier, Caliper, RelativePosition, Count,
};

using CanvasKeys = std::array<UINT, static_cast<size_t>(CanvasAction::Count)>;
inline constexpr CanvasKeys default_canvas_keys{
    'C', 'S', 'P', 'T', 'Y', 'L', 'V', 'Q',
    'R', 'A', 'D', 'W', 'N', 'M', 'H', 'E', 'K',
    'B', 'J', 'F', 'I', 'X', 'U', VK_OEM_1, 'O', 'Z', 'G',
};

constexpr size_t canvas_index(CanvasAction action) { return static_cast<size_t>(action); }
inline constexpr auto legacy_canvas_key_count = canvas_index(CanvasAction::ToggleMagnifier);

constexpr bool accepts_canvas_key(UINT key) {
    return (key >= 'A' && key <= 'Z') || key == VK_OEM_1 || key == VK_OEM_7 ||
           key == VK_OEM_COMMA || key == VK_OEM_PERIOD || key == VK_OEM_5;
}

std::optional<CanvasAction> canvas_action(const CanvasKeys& keys, UINT key);
bool plain_canvas_shift(const std::array<BYTE, 256>& key_state);
bool valid_canvas_keys(const CanvasKeys& keys);
// Assign the other action the previous key when the requested key is already in use.
std::optional<CanvasAction> bind_canvas_key(CanvasKeys& keys, CanvasAction action, UINT key);
std::wstring canvas_key_name(UINT key);

} // namespace wsnip::win
