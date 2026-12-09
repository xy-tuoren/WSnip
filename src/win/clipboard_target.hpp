#pragma once

#include <windows.h>
#include <string_view>

namespace wsnip::win {

enum class ClipboardTarget { Image, Terminal, Editor };

ClipboardTarget clipboard_target(HWND window, DWORD process);
ClipboardTarget classify_clipboard_target(std::wstring_view executable, std::wstring_view window_class);
bool is_terminal_input(std::wstring_view class_name, std::wstring_view automation_id);
bool focused_terminal_input(HWND foreground, DWORD process);

} // namespace wsnip::win
