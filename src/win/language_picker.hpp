#pragma once

#include <windows.h>
#include <optional>

namespace wsnip::win {

enum class LanguageMenu { Source, Target, InputTarget };
// Source and input use 0 = automatic; the text/OCR target uses automatic_translation_target.
bool initialize_language_combo(HWND combo, bool chinese, LanguageMenu menu, int choice);
int language_choice(HWND combo);
void set_language_choice(HWND combo, int choice);
bool accept_language_notification(HWND combo, WORD notification);
std::optional<int> search_translation_languages(HWND owner, bool chinese, int current);

} // namespace wsnip::win
