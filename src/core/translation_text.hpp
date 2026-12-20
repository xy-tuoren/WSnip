#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace wsnip {

enum class TextTask { Translate, Polish, Correct, Explain };
enum class PolishTone { Natural, Concise, Professional };

std::wstring_view text_task_target(TextTask task, bool automatic, bool chinese, std::wstring_view resolved);
std::string text_task_prompt(TextTask task, PolishTone tone, std::string_view source_language, std::string_view target_language);

std::wstring merge_translation_lines(std::wstring_view text);
std::wstring split_code_identifiers(std::wstring_view text);

std::string normalize_language_code(std::string_view code);
std::string detect_reliable_source_language(std::wstring_view text);

// Per-app short-term memory of recent read-translation source languages, used by
// "Reverse last translation" in Translate & Replace.
class ReverseLanguageMemory {
public:
    static constexpr int64_t default_ttl_seconds = 30 * 60;
    static constexpr size_t max_apps = 16;

    explicit ReverseLanguageMemory(int64_t ttl_seconds = default_ttl_seconds) : ttl_(ttl_seconds) {}

    void record(std::string_view app_key, std::string_view language_code, int64_t now_seconds);
    std::optional<std::string> resolve(std::string_view app_key, std::string_view draft_language_code, int64_t now_seconds);
    void clear() { entries_.clear(); }
    size_t size() const { return entries_.size(); }

private:
    struct Entry {
        std::string code;
        int64_t recorded_at{};
    };
    void prune(int64_t now_seconds);

    int64_t ttl_{default_ttl_seconds};
    std::unordered_map<std::string, Entry> entries_;
};

} // namespace wsnip
