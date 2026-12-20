#include "core/translation_text.hpp"

#include <cstdio>
#include <stdexcept>

namespace {
using namespace wsnip;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void languages() {
    for (bool chinese : {false, true}) {
        const auto ui = chinese ? L"Simplified Chinese" : L"English";
        for (auto task : {TextTask::Translate, TextTask::Correct, TextTask::Explain, TextTask::Polish}) {
            check(text_task_target(task, false, chinese, L"French") == L"French", "Respect explicit output languages");
            const auto target = text_task_target(task, true, chinese, L"English");
            if (task == TextTask::Polish) check(target == L"the original language", "Do not translate automatic polish");
            else if (task == TextTask::Translate) check(target == L"English", "Preserve automatic translation direction");
            else check(target == ui, "Use interface language for automatic explanations and proofreading notes");
        }
        check(text_task_target(TextTask::Translate, true, chinese, L"Simplified Chinese") == L"Simplified Chinese",
              "The interface language must not override bilingual translation");
    }
}

void instructions() {
    for (auto tone : {PolishTone::Natural, PolishTone::Concise, PolishTone::Professional}) {
        const auto polish = text_task_prompt(TextTask::Polish, tone, "Japanese", "the original language");
        const auto expected = tone == PolishTone::Natural ? "natural phrasing" :
                              tone == PolishTone::Concise ? "concise and direct" : "professional wording";
        check(polish.find(expected) != polish.npos && polish.find("the original language") != polish.npos &&
              polish.find("Japanese") != polish.npos && polish.find("placeholders") != polish.npos &&
              polish.find("URLs") != polish.npos, "Preserve source details and apply the chosen tone");
        for (auto task : {TextTask::Translate, TextTask::Correct, TextTask::Explain}) {
            const auto prompt = text_task_prompt(task, tone, {}, "French");
            check(prompt == text_task_prompt(task, PolishTone::Natural, {}, "French") &&
                  prompt.find("French") != prompt.npos, "Do not leak polishing instructions into another task");
        }
    }
    const auto correct = text_task_prompt(TextTask::Correct, PolishTone::Natural, {}, "English");
    check(correct.find("original language first") != correct.npos && correct.find("summary in English") != correct.npos,
          "Separate the corrected text from the explanation language");
}

void reverse_language_memory() {
    check(normalize_language_code(" ja-JP ") == "ja", "Normalize regional Japanese code");
    check(normalize_language_code("zh_TW") == "zh-Hant", "Normalize Traditional Chinese code");
    check(normalize_language_code("zh-CN") == "zh-Hans", "Normalize Simplified Chinese code");
    check(normalize_language_code("zh") == "zh-Hans", "Normalize bare Chinese code");
    check(normalize_language_code("wyw") == "lzh", "Normalize Classical Chinese alias");
    check(normalize_language_code("yue-HK") == "yue", "Normalize Cantonese code");
    check(normalize_language_code("en-US") == "en", "Normalize regional English code");
    check(normalize_language_code("auto").empty() && normalize_language_code("und").empty(), "Ignore non-concrete language codes");

    check(detect_reliable_source_language(L"こんにちは世界") == "ja", "Detect Japanese text");
    check(detect_reliable_source_language(L"안녕하세요 여러분") == "ko", "Detect Korean text");
    check(detect_reliable_source_language(L"你好，今天下午开会") == "zh-Hans", "Detect Chinese text");
    check(detect_reliable_source_language(L"Привет мир") == "ru", "Detect Cyrillic text");
    check(detect_reliable_source_language(L"Please review this pull request") == "en", "Detect confident English");
    check(detect_reliable_source_language(L"ok").empty() && detect_reliable_source_language(L"PR").empty() &&
          detect_reliable_source_language(L"git").empty(), "Filter short ASCII tokens");
    check(detect_reliable_source_language(L"12345 !@#").empty(), "Ignore punctuation-only text");

    ReverseLanguageMemory memory(1800);
    memory.record("slack.exe", "ja-JP", 100);
    check(memory.resolve("slack.exe", "zh-CN", 200) == std::optional<std::string>("ja"),
          "Reverse Chinese reply to remembered Japanese in the same app");
    check(!memory.resolve("wechat.exe", "zh-CN", 200).has_value(),
          "Isolate reverse memory per application");
    check(!memory.resolve("slack.exe", "ja", 250).has_value(),
          "Fall back when draft already matches the remembered language");
    check(memory.resolve("slack.exe", "", 1990) == std::optional<std::string>("ja"),
          "Refresh entry TTL on active reverse hit");
    check(!memory.resolve("slack.exe", "zh-CN", 1990 + 1801).has_value(),
          "Expire memory after TTL elapses");
    check(memory.size() == 0, "Remove expired entries on lookup");

    for (int i = 0; i < 20; ++i) {
        memory.record("app-" + std::to_string(i), "fr-FR", 1000 + i);
    }
    check(memory.size() == ReverseLanguageMemory::max_apps, "Cap remembered apps at 16");
    check(!memory.resolve("app-0", "zh-CN", 1050).has_value() && !memory.resolve("app-3", "zh-CN", 1050).has_value(),
          "Evict oldest apps beyond capacity");
    check(memory.resolve("app-4", "zh-CN", 1050) == std::optional<std::string>("fr"),
          "Retain most recent 16 apps");
}
} // namespace

int main() {
    try {
        languages();
        instructions();
        reverse_language_memory();
        std::puts("Text task language, tone and reverse-memory tests passed");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
