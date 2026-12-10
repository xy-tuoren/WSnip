#include "win/translation_selection_copy.hpp"
#include "win/translation_selection.hpp"
#include "win/translation_service.hpp"

#include <iterator>

namespace wsnip::win {
namespace {
// Scintilla's public scalar window messages. Pointer-valued messages such as SCI_GETSELTEXT
// are process-local. Reading the selected UTF-8 bytes also works with a delayed image on the clipboard.
constexpr UINT get_char_at = 2007, get_code_page = 2137, get_mode = 2423, get_selections = 2570,
               get_start = 2585, get_end = 2587, get_start_space = 2726, get_end_space = 2727;

std::optional<DWORD_PTR> scalar(HWND editor, UINT message, DWORD_PTR position = 0) {
    DWORD_PTR value{};
    if (!SendMessageTimeoutW(editor, message, position, 0, SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT, 80, &value)) return {};
    return value;
}
} // namespace

std::optional<std::wstring> scintilla_selection(HWND foreground, HWND focus, std::stop_token stop) {
    wchar_t name[64]{};
    if (!GetClassNameW(focus, name, static_cast<int>(std::size(name))) || _wcsicmp(name, L"Scintilla")) return {};
    if (scalar(focus, get_code_page) != CP_UTF8 || scalar(focus, get_mode) != 0 || scalar(focus, get_selections) != 1 ||
        scalar(focus, get_start_space) != 0 || scalar(focus, get_end_space) != 0) return {};
    const auto begin = scalar(focus, get_start), end = scalar(focus, get_end);
    if (!begin || !end || *end <= *begin || *end - *begin > 4 * translation_text_limit) return std::wstring{};
    const auto stable = [&] {
        return !stop.stop_requested() && foreground_text_focus(foreground) == focus && scalar(focus, get_start) == begin &&
               scalar(focus, get_end) == end && scalar(focus, get_selections) == 1;
    };
    std::string bytes(*end - *begin, '\0');
    const auto deadline = GetTickCount64() + 200;
    // Read twice to detect edits of the same length. For long selections the editor's native Copy is faster.
    for (int pass = 0; pass < 2; ++pass) {
        for (size_t i = 0; i < bytes.size(); ++i) {
            if (i % 64 == 0) {
                if (!stable()) return std::wstring{};
                if (GetTickCount64() >= deadline) return {};
            }
            const auto value = scalar(focus, get_char_at, *begin + i);
            if (!value) return {};
            const auto byte = static_cast<char>(*value);
            if (!byte || (pass && byte != bytes[i])) return std::wstring{};
            bytes[i] = byte;
        }
    }
    if (!stable() || scalar(focus, get_code_page) != CP_UTF8 || scalar(focus, get_mode) != 0 ||
        scalar(focus, get_start_space) != 0 || scalar(focus, get_end_space) != 0) return std::wstring{};
    const auto count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    if (count <= 0 || count > translation_text_limit) return std::wstring{};
    std::wstring text(count, L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), text.data(), count) != count ||
        text.find_first_not_of(L" \t\r\n") == text.npos) return std::wstring{};
    return text;
}

} // namespace wsnip::win
