#pragma once

#include <windows.h>

#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace wsnip::win {

struct EditableSelection {
    HWND window{}, control{};
    DWORD thread{}, process{};
    std::wstring value;
    size_t first{}, last{};
    bool rich{};
    bool automation_multiline{};
    std::vector<int> automation_runtime_id;

    bool whole() const { return first == last; }
    std::wstring_view source() const {
        const std::wstring_view text(value);
        return whole() ? text : text.substr(first, last - first);
    }
};

enum class ReplaceSelectionStatus { Complete, TargetChanged, InvalidText, Failed, Canceled, PreserveUndo };

// A read-only decision. Enabling the shaping engine can erase native editing history.
enum class RichEditUndoPlan { Replace, EnableBidi, Copy };
RichEditUndoPlan rich_edit_undo_plan(HWND control, const std::wstring& replacement);

bool private_translation_image(std::wstring_view image_path);
bool allows_external_text(DWORD process);
HWND foreground_text_focus(HWND foreground);
std::wstring explicit_selected_text(HWND foreground, HWND focus, std::stop_token stop);
std::wstring selected_text(HWND foreground, const RECT* required_area = nullptr);
std::optional<EditableSelection> editable_input(HWND foreground, HWND expected_control = nullptr, bool* privacy_blocked = nullptr);
std::optional<EditableSelection> editable_selection(HWND foreground, std::wstring_view selected);
ReplaceSelectionStatus replace_selection(const EditableSelection& selection, HWND translator,
                                         std::wstring_view replacement, std::stop_token stop);

} // namespace wsnip::win
