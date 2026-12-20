#pragma once

#include "win/preferences.hpp"

#include <string>

namespace wsnip::win {

std::wstring selection_action_title(SelectionActionKind kind, bool chinese);
std::wstring selection_search_engine_title(SelectionSearchEngine engine, bool chinese);
std::wstring resolved_action_title(const SelectionResolvedAction& action, bool chinese);

bool edit_selection_actions(HWND owner, Preferences& prefs);

} // namespace wsnip::win
