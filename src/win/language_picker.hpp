#pragma once

#include <windows.h>
#include <optional>
#include <string>
#include <string_view>

namespace wsnip::win {

enum class LanguageMenu { Source, Target, InputTarget };
// Source and input use 0 = automatic; the text/OCR target uses automatic_translation_target.
struct LanguagePick { int language; std::wstring style{}; };

int source_picker_width(int available, int source, int target, int minimum);
bool initialize_language_combo(HWND combo, bool chinese, LanguageMenu menu, int choice, std::wstring style = {});
void set_automatic_target_label(HWND combo, std::wstring label);
int language_choice(HWND combo);
std::wstring_view language_style(HWND combo);
void set_language_choice(HWND combo, int choice, std::wstring style = {});
bool accept_language_notification(HWND combo, WORD notification);
std::optional<LanguagePick> search_translation_languages(HWND owner, bool chinese, int current, bool allow_style, std::wstring_view style = {});

} // namespace wsnip::win
