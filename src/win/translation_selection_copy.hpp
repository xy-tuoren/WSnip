#pragma once

#include <windows.h>
#include <optional>
#include <stop_token>
#include <string>

struct IUIAutomation;
struct IUIAutomationElement;

namespace wsnip::win {

std::optional<std::wstring> scintilla_selection(HWND foreground, HWND focus, std::stop_token stop);
bool selection_copy_stays_local();
bool same_text_element(IUIAutomation& automation, IUIAutomationElement& initial, DWORD process);
std::wstring copy_focused_selection(HWND foreground, HWND focus, DWORD process, IUIAutomation& automation,
                                    IUIAutomationElement& element, std::stop_token stop);

} // namespace wsnip::win
