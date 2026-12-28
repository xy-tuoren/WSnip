#pragma once

#include <windows.h>

#include <optional>
#include <string>
#include <string_view>

namespace wsnip::win {

// The human-readable executable name is kept in memory only. A rule belongs to one installation.
struct SelectionApp {
    std::wstring id;
    std::wstring name;
    bool operator==(const SelectionApp&) const = default;
};

enum class SelectionRule { Unknown, Disabled, Enabled };
std::optional<SelectionApp> selection_app_from_path(std::wstring_view path);
std::optional<SelectionApp> selection_app(DWORD process);
SelectionRule selection_rule(const SelectionApp& app);
bool set_selection_rule(const SelectionApp& app, bool enable);
bool take_selection_suggestion(const SelectionApp& app);

} // namespace wsnip::win
