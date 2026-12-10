#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace wsnip {

enum class ColorFormat { Hex, Rgb, Hsl, Hsv, RgbLabel, HslLabel };

std::optional<uint32_t> parse_clipboard_color(std::wstring_view text);
std::wstring format_color(uint32_t pixel, ColorFormat format);

} // namespace wsnip
