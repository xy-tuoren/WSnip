#pragma once

#include "win/translation_service.hpp"

namespace wsnip::win {

struct HistoryTranslation {
    GUID profile{};
    std::wstring name, text;
};

struct TranslationHistoryEntry {
    std::wstring source;
    TextTask task{TextTask::Translate};
    int from{}, to{};
    std::vector<HistoryTranslation> results;
    std::wstring style{};
    PolishTone tone{PolishTone::Natural};
};

class TranslationHistory {
public:
    static constexpr size_t count_limit = 30;
    static constexpr size_t text_limit = (4 * 1024 * 1024) / sizeof(wchar_t);

    std::span<const TranslationHistoryEntry> entries() const { return entries_; }
    void record(TranslationHistoryEntry entry);
    void clear();

private:
    std::vector<TranslationHistoryEntry> entries_;
};

} // namespace wsnip::win
