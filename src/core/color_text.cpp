#include "core/color_text.hpp"

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <iterator>

namespace wsnip {
namespace {
constexpr auto whitespace = L" \t\r\n\v\f";

std::wstring_view trim(std::wstring_view text) {
    const auto first = text.find_first_not_of(whitespace);
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(whitespace) - first + 1);
}

wchar_t ascii_lower(wchar_t digit) {
    return digit >= L'A' && digit <= L'Z' ? static_cast<wchar_t>(digit + (L'a' - L'A')) : digit;
}

std::optional<uint32_t> parse_hex(std::wstring_view text) {
    if (text.size() != 3 && text.size() != 6) return {};
    uint32_t rgb = 0;
    for (auto digit : text) {
        digit = ascii_lower(digit);
        if (digit >= L'0' && digit <= L'9') rgb = rgb << 4 | (digit - L'0');
        else if (digit >= L'a' && digit <= L'f') rgb = rgb << 4 | (digit - L'a' + 10);
        else return {};
    }
    if (text.size() == 3) {
        const auto red = ((rgb >> 8) & 15) * 17;
        const auto green = ((rgb >> 4) & 15) * 17;
        const auto blue = (rgb & 15) * 17;
        rgb = red << 16 | green << 8 | blue;
    }
    return 0xff000000u | rgb;
}

std::optional<uint32_t> parse_channel(std::wstring_view text) {
    text = trim(text);
    if (text.starts_with(L'+')) text.remove_prefix(1);
    if (text.empty()) return {};
    uint32_t value = 0;
    for (const auto digit : text) {
        if (digit < L'0' || digit > L'9') return {};
        value = value * 10 + (digit - L'0');
        if (value > 255) return {};
    }
    return value;
}
} // namespace

std::optional<uint32_t> parse_clipboard_color(std::wstring_view text) {
    text = trim(text);
    if (text.size() < 3 || text.size() > 32) return {};
    if (text.starts_with(L'#')) return parse_hex(text.substr(1));
    if (auto color = parse_hex(text)) return color;
    if (text.size() < 5 || ascii_lower(text[0]) != L'r' || ascii_lower(text[1]) != L'g' ||
        ascii_lower(text[2]) != L'b' || text[3] != L'(' || text.back() != L')') return {};
    auto body = text.substr(4, text.size() - 5);
    uint32_t rgb = 0;
    for (int channel = 0; channel < 3; ++channel) {
        const auto comma = body.find(L',');
        if ((comma == body.npos) != (channel == 2)) return {};
        const auto value = parse_channel(body.substr(0, comma));
        if (!value) return {};
        rgb = rgb << 8 | *value;
        if (comma != body.npos) body.remove_prefix(comma + 1);
    }
    return 0xff000000u | rgb;
}

std::wstring format_color(uint32_t pixel, ColorFormat format) {
    const auto red = static_cast<unsigned>((pixel >> 16) & 255);
    const auto green = static_cast<unsigned>((pixel >> 8) & 255);
    const auto blue = static_cast<unsigned>(pixel & 255);
    wchar_t text[48]{};
    if (format == ColorFormat::Hex) {
        std::swprintf(text, std::size(text), L"#%06X", static_cast<unsigned>(pixel & 0xffffff));
    } else if (format == ColorFormat::Rgb || format == ColorFormat::RgbLabel) {
        const auto pattern = format == ColorFormat::Rgb ? L"rgb(%u, %u, %u)" : L"RGB: %u, %u, %u";
        std::swprintf(text, std::size(text), pattern, red, green, blue);
    } else {
        const double r = red / 255.0, g = green / 255.0, b = blue / 255.0;
        const double high = std::max({r, g, b}), low = std::min({r, g, b});
        const double chroma = high - low;
        double hue = 0;
        if (chroma > 0) {
            if (high == r) hue = (g - b) / chroma;
            else if (high == g) hue = (b - r) / chroma + 2;
            else hue = (r - g) / chroma + 4;
            if (hue < 0) hue += 6;
        }
        const auto angle = static_cast<int>(std::lround(hue * 60)) % 360;
        if (format == ColorFormat::Hsv) {
            const auto saturation = high == 0 ? 0.0 : chroma / high;
            std::swprintf(text, std::size(text), L"hsv(%d, %ld%%, %ld%%)", angle,
                          std::lround(saturation * 100), std::lround(high * 100));
        } else {
            const auto lightness = (high + low) / 2;
            const auto saturation = chroma == 0 ? 0.0 : chroma / (1 - std::abs(2 * lightness - 1));
            const auto pattern = format == ColorFormat::Hsl ? L"hsl(%d, %ld%%, %ld%%)" : L"HSL: %d\u00b0, %ld%%, %ld%%";
            std::swprintf(text, std::size(text), pattern, angle,
                          std::lround(saturation * 100), std::lround(lightness * 100));
        }
    }
    return text;
}

} // namespace wsnip
