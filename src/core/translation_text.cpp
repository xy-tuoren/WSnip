#include "core/translation_text.hpp"

#include "core/ocr.hpp"

namespace wsnip {
namespace {
constexpr bool lower(wchar_t ch) { return ch >= L'a' && ch <= L'z'; }
constexpr bool upper(wchar_t ch) { return ch >= L'A' && ch <= L'Z'; }
constexpr bool digit(wchar_t ch) { return ch >= L'0' && ch <= L'9'; }
constexpr bool word(wchar_t ch) { return lower(ch) || upper(ch) || digit(ch); }
constexpr bool whitespace(wchar_t ch) {
    return (ch >= 9 && ch <= 13) || ch == L' ' || ch == 0x85 || ch == 0xa0 || ch == 0x1680 ||
           (ch >= 0x2000 && ch <= 0x200a) || ch == 0x2028 || ch == 0x2029 || ch == 0x202f || ch == 0x205f || ch == 0x3000;
}
} // namespace

std::wstring merge_translation_lines(std::wstring_view text) {
    std::wstring clean(text);
    std::erase_if(clean, [](wchar_t ch) { return (ch >= 0x200b && ch <= 0x200d) || ch == 0xfeff; });
    std::wstring_view trimmed(clean);
    while (!trimmed.empty() && whitespace(trimmed.front())) trimmed.remove_prefix(1);
    while (!trimmed.empty() && whitespace(trimmed.back())) trimmed.remove_suffix(1);
    if (trimmed.find_first_of(L"\r\n") == trimmed.npos) return std::wstring(trimmed);
    return merge_ocr_transcript(trimmed);
}

std::wstring split_code_identifiers(std::wstring_view text) {
    std::wstring out;
    out.reserve(text.size());
    bool at_separator = true;
    for (size_t i = 0; i < text.size(); ++i) {
        const wchar_t ch = text[i];
        const wchar_t prev = i ? text[i - 1] : 0;
        const wchar_t next = i + 1 < text.size() ? text[i + 1] : 0;
        if (ch == L'_' || (ch == L'-' && word(prev) && word(next))) {
            if (!at_separator) out += L' ';
            at_separator = true;
            continue;
        }
        if (upper(ch) && (lower(prev) || digit(prev) || (upper(prev) && lower(next)))) out += L' ';
        out += ch;
        at_separator = whitespace(ch);
    }
    return out;
}

} // namespace wsnip
