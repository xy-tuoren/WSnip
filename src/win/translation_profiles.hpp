#pragma once

#include "win/translation_service.hpp"

#include <optional>
#include <span>

namespace wsnip::win {

inline constexpr size_t translation_service_limit = 24;
inline constexpr size_t translation_name_limit = 60;

struct NamedTranslationProfile {
    std::wstring name;
    TranslationProfile connection;
    const wchar_t* display_name(bool chinese) const {
        if (!name.empty()) return name.c_str();
        return chinese ? L"现有服务" : L"Existing service";
    }
};

struct TranslationProfiles {
    std::vector<NamedTranslationProfile> entries{{}};
    size_t primary{};
    std::optional<GUID> backup{};
    const NamedTranslationProfile& default_service() const { return entries[primary]; }
    const NamedTranslationProfile* backup_for(const NamedTranslationProfile& service, TextTask task = TextTask::Translate) const;
};

struct RoutedTranslation {
    TranslateResult result;
    bool used_backup{};
};

// Discard partial output when changing services or when the backup cannot complete.
RoutedTranslation translate_with_backup(const NamedTranslationProfile& primary, const NamedTranslationProfile* backup,
    std::stop_token stop, const std::function<TranslateResult(const TranslationProfile&)>& attempt,
    const std::function<void()>& reset);

struct TranslationRequestEvent {
    std::wstring_view text{};
    std::optional<TranslateResult> result{};
    const NamedTranslationProfile* completed_backup{};
    bool reset{};
};

struct TranslationUpdateBatch {
    std::wstring text;
    std::optional<TranslateResult> result;
    std::wstring backup_name;
    GUID backup_id{};
    bool reset{};
    void receive(TranslationRequestEvent event, bool chinese);
};

using TranslationRequestUpdate = std::function<void(size_t, TranslationRequestEvent)>;
// Only an explicitly selected single service can use the configured backup.
void run_translation_requests(std::span<const NamedTranslationProfile> services, std::wstring_view text,
    std::wstring_view from, std::wstring_view to, TextTask task, std::stop_token stop, const TranslationRequestUpdate& update,
    const NamedTranslationProfile* backup = nullptr, std::wstring_view style = {}, PolishTone tone = PolishTone::Natural);

// A missing value is the only case that should fall back to the old single-service settings.
std::optional<TranslationProfiles> load_translation_profiles();
bool save_translation_profiles(const TranslationProfiles& profiles);
std::optional<std::wstring> unready_default_service_reason(const TranslationProfiles& profiles, bool chinese,
                                                           TextTask task = TextTask::Translate);

} // namespace wsnip::win
