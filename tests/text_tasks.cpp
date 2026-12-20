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
} // namespace

int main() {
    try {
        languages();
        instructions();
        std::puts("Text task language and tone tests passed");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
