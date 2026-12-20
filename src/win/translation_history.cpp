#include "win/translation_history.hpp"

#include "win/translation_profiles.hpp"
#include "win/translation_direction.hpp"

#include <algorithm>

namespace wsnip::win {
namespace {
size_t text_size(const HistoryTranslation& result) {
    return result.name.size() + result.text.size();
}

size_t text_size(const TranslationHistoryEntry& entry) {
    size_t used = entry.source.size() + entry.style.size();
    for (const auto& result : entry.results) used += text_size(result);
    return used;
}
} // namespace

void TranslationHistory::record(TranslationHistoryEntry entry) {
    if (entry.source.size() > translation_text_limit || entry.source.find_first_not_of(L" \r\n\t") == entry.source.npos ||
        entry.from < 0 || entry.from > automatic_translation_target || entry.to < 0 || entry.to > automatic_translation_target ||
        (!entry.style.empty() && (entry.to == automatic_translation_target || !valid_translation_style(entry.style)))) return;
    std::erase_if(entry.results, [](const auto& result) { return result.text.find_first_not_of(L" \r\n\t") == result.text.npos; });
    if (entry.results.empty() || entry.results.size() > translation_service_limit) return;
    size_t used = text_size(entry);
    if (used > text_limit) return;

    if (entry.task != TextTask::Polish) entry.tone = PolishTone::Natural;
    const auto existing = std::ranges::find_if(entries_, [&](const auto& stored) {
        return stored.task == entry.task && stored.tone == entry.tone && stored.from == entry.from &&
               stored.to == entry.to && stored.style == entry.style && stored.source == entry.source;
    });
    if (existing != entries_.end()) {
        for (auto& old : existing->results) {
            if (entry.results.size() == translation_service_limit) break;
            const size_t cost = text_size(old);
            if (cost > text_limit - used) continue;
            const auto matches = [&](const auto& current) { return IsEqualGUID(current.profile, old.profile); };
            if (std::ranges::any_of(entry.results, matches)) continue;
            entry.results.push_back(std::move(old));
            used += cost;
        }
        entries_.erase(existing);
    }

    entries_.insert(entries_.begin(), std::move(entry));
    size_t keep = 1;
    for (; keep < std::min(entries_.size(), count_limit); ++keep) {
        const auto cost = text_size(entries_[keep]);
        if (cost > text_limit - used) break;
        used += cost;
    }
    entries_.resize(keep);
}

void TranslationHistory::clear() {
    std::vector<TranslationHistoryEntry>{}.swap(entries_);
}

} // namespace wsnip::win
