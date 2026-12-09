#pragma once

#include <windows.h>

#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

namespace wsnip::win {

struct EditableSelection {
    HWND window{}, control{};
    DWORD thread{}, process{};
    std::wstring value;
    size_t first{}, last{};
    bool rich{};
};

enum class ReplaceSelectionStatus { Complete, TargetChanged, InvalidText, Failed, Canceled };

std::wstring selected_text(HWND foreground);
std::optional<EditableSelection> editable_selection(HWND foreground, std::wstring_view selected);
ReplaceSelectionStatus replace_selection(const EditableSelection& selection, HWND translator,
                                         std::wstring_view replacement, std::stop_token stop);

} // namespace wsnip::win
