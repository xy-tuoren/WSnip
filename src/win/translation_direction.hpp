#pragma once

#include "win/translation_service.hpp"

#include <iterator>
#include <optional>

namespace wsnip::win {

// The source picker starts with Detect. The target picker appends Auto after
// the explicit languages so saved history keeps its original selection indices.
inline constexpr int automatic_translation_target = static_cast<int>(std::size(translation_languages));

struct TextTranslationDirection {
    int source, target; // concrete, zero-based translation_languages indices
    TextTranslationDirection swapped() const;
};

std::optional<TextTranslationDirection> resolve_text_direction(int source_choice, int target_choice, std::wstring_view sample);

} // namespace wsnip::win
