#pragma once

#include <string>
#include <string_view>

namespace wsnip {

enum class TextTask { Translate, Polish, Correct, Explain };
enum class PolishTone { Natural, Concise, Professional };

std::wstring_view text_task_target(TextTask task, bool automatic, bool chinese, std::wstring_view resolved);
std::string text_task_prompt(TextTask task, PolishTone tone, std::string_view source_language, std::string_view target_language);

std::wstring merge_translation_lines(std::wstring_view text);
std::wstring split_code_identifiers(std::wstring_view text);

} // namespace wsnip
