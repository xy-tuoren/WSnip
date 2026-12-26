#pragma once

#include <string>
#include <string_view>

namespace wsnip {

// Format a filesystem path for pasting into a Windows terminal (cmd, PowerShell,
// Git Bash, Windows Terminal). Plain paths without spaces or shell metacharacters
// are returned unchanged; paths containing spaces or shell metacharacters are wrapped
// in double quotes so the argument is not split or interpreted by the shell.
inline std::wstring format_terminal_clipboard_path(std::wstring_view path) {
    if (path.empty()) return {};
    constexpr std::wstring_view shell_unsafe = L" \t\r\n&|<>^()!%;,'\"$[]{}*?";
    if (path.find_first_of(shell_unsafe) == std::wstring_view::npos) {
        return std::wstring(path);
    }
    std::wstring quoted;
    quoted.reserve(path.size() + 2);
    quoted.push_back(L'"');
    for (const wchar_t ch : path) {
        if (ch == L'"') quoted.append(L"\\\"");
        else quoted.push_back(ch);
    }
    quoted.push_back(L'"');
    return quoted;
}

} // namespace wsnip
