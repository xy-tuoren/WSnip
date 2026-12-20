#pragma once

#include "win/translation_service.hpp"

#include <iterator>
#include <optional>
#include <span>

namespace wsnip::win {

// Logical value for the automatic text/OCR target. Menu row numbers are separate.
inline constexpr int automatic_translation_target = static_cast<int>(std::size(translation_languages));
// Logical value for "Reverse last translation" in Translate & Replace.
inline constexpr int reverse_last_translation_target = automatic_translation_target + 1;

inline constexpr int translation_style_limit = 128;
bool valid_translation_style(std::wstring_view style);
int language_for_style(std::wstring_view style);
int translation_language_index_for_code(std::string_view normalized_code);
std::string app_memory_key(HWND window);

struct TextTranslationDirection {
    int source, target; // concrete, zero-based translation_languages indices
    TextTranslationDirection swapped() const;
};

std::optional<TextTranslationDirection> resolve_text_direction(int source_choice, int target_choice, std::wstring_view sample);

int automatic_block_translation_target(std::span<const std::wstring> blocks);

} // namespace wsnip::win
