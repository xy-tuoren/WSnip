#pragma once

#include <windows.h>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

struct IUIAutomation;
struct IUIAutomationElement;

namespace wsnip::win {

struct BorrowedSelection {
    std::wstring text;
    bool restored_menu_text{};
    DWORD restored_sequence{};
};

struct MenuCopyRequest {
    DWORD clipboard_sequence{};
    std::function<bool()> still_allowed;
};

std::optional<std::wstring> scintilla_selection(HWND foreground, HWND focus, std::stop_token stop);
// Missing means there is no native menu. Zero explicitly rules out dispatch (disabled or ambiguous).
std::optional<UINT> edit_menu_copy_id(HMENU menu);
bool selection_copy_stays_local();
bool same_text_element(IUIAutomation& automation, IUIAutomationElement& initial, DWORD process);
std::vector<int> selection_runtime_id(IUIAutomationElement& element);
bool menu_copy_context(IUIAutomation& automation, IUIAutomationElement& element, HWND foreground);
BorrowedSelection copy_focused_selection(HWND foreground, HWND focus, DWORD process, IUIAutomation& automation,
                                         IUIAutomationElement& element, std::stop_token stop,
                                         const MenuCopyRequest* menu_only = nullptr);
std::wstring passive_copied_text(HWND source, DWORD process, DWORD original_sequence, DWORD current_sequence,
                                 std::stop_token stop, bool terminal);

} // namespace wsnip::win
