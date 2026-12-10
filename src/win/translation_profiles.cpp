#include "win/translation_profiles.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <thread>

namespace wsnip::win {
namespace {
constexpr auto path = L"Software\\WSnip";
constexpr auto value_name = L"TranslationProfiles";
constexpr DWORD version = 4;
constexpr DWORD max_bytes = 128 * 1024;

class Reader {
public:
    explicit Reader(std::span<const BYTE> data) : data_(data) {}

    template<class T> bool read(T& value) { return copy(&value, sizeof(value)); }

    bool read(std::wstring& text, size_t limit) {
        DWORD length{};
        if (!read(length) || length > limit || length * sizeof(wchar_t) > data_.size()) return false;
        text.resize(length);
        return copy(text.data(), length * sizeof(wchar_t)) && text.find(L'\0') == text.npos;
    }

    bool empty() const { return data_.empty(); }

private:
    bool copy(void* target, size_t length) {
        if (length > data_.size()) return false;
        if (length) std::memcpy(target, data_.data(), length);
        data_ = data_.subspan(length);
        return true;
    }
    std::span<const BYTE> data_;
};

void append(std::vector<BYTE>& data, const void* value, size_t bytes) {
    const auto* begin = static_cast<const BYTE*>(value);
    data.insert(data.end(), begin, begin + bytes);
}

void append(std::vector<BYTE>& data, DWORD value) { append(data, &value, sizeof(value)); }

void append(std::vector<BYTE>& data, std::wstring_view text) {
    append(data, static_cast<DWORD>(text.size()));
    append(data, text.data(), text.size() * sizeof(wchar_t));
}

bool valid_entry(const NamedTranslationProfile& entry) {
    const auto& profile = entry.connection;
    return entry.name.size() <= translation_name_limit && profile.endpoint.size() <= translation_endpoint_limit &&
        profile.model.size() <= translation_model_limit && profile.region.size() <= translation_region_limit &&
        profile.app_id.size() <= translation_app_id_limit &&
        profile.webhook_body.size() <= webhook_body_limit && profile.webhook_path.size() <= webhook_path_limit &&
        profile.protocol < TranslationProtocol::Count &&
        entry.name.find_first_of(L"\r\n") == entry.name.npos &&
        (entry.name.empty() || entry.name.find_first_not_of(L" \t") != entry.name.npos) &&
        (!profile.enabled || valid_translation_profile(profile));
}
} // namespace

std::optional<TranslationProfiles> load_translation_profiles() {
    DWORD bytes{};
    const auto read = RegGetValueW(HKEY_CURRENT_USER, path, value_name, RRF_RT_REG_BINARY, nullptr, nullptr, &bytes);
    if (read == ERROR_FILE_NOT_FOUND || read == ERROR_PATH_NOT_FOUND) return std::nullopt;
    if (read != ERROR_SUCCESS || !bytes || bytes > max_bytes) return TranslationProfiles{};
    std::vector<BYTE> data(bytes);
    if (RegGetValueW(HKEY_CURRENT_USER, path, value_name, RRF_RT_REG_BINARY, nullptr, data.data(), &bytes) != ERROR_SUCCESS)
        return TranslationProfiles{};

    Reader input{std::span(data).first(bytes)};
    DWORD format{}, count{}, primary{};
    if (!input.read(format) || format < 1 || format > version || !input.read(count) || count == 0 || count > translation_service_limit ||
        !input.read(primary) || primary >= count) return TranslationProfiles{};
    TranslationProfiles profiles;
    profiles.entries.clear();
    profiles.entries.reserve(count);
    profiles.primary = primary;
    for (DWORD i = 0; i < count; ++i) {
        NamedTranslationProfile entry;
        auto& profile = entry.connection;
        DWORD enabled{}, protocol{};
        if (!input.read(enabled) || enabled > 1 || !input.read(protocol) || protocol >= static_cast<DWORD>(TranslationProtocol::Count) ||
            !input.read(profile.credential_scope) || !input.read(entry.name, translation_name_limit) ||
            !input.read(profile.endpoint, translation_endpoint_limit) || !input.read(profile.model, translation_model_limit) ||
            (format >= 2 && !input.read(profile.region, translation_region_limit)) ||
            (format >= 3 && !input.read(profile.app_id, translation_app_id_limit)) ||
            (format >= 4 && (!input.read(profile.webhook_body, webhook_body_limit) || !input.read(profile.webhook_path, webhook_path_limit))))
            return TranslationProfiles{};
        if (std::ranges::any_of(profiles.entries, [&](const auto& saved) {
                return IsEqualGUID(saved.connection.credential_scope, profile.credential_scope);
            })) return TranslationProfiles{};
        profile.enabled = enabled != 0;
        profile.protocol = static_cast<TranslationProtocol>(protocol);
        if (!valid_entry(entry)) return TranslationProfiles{};
        profiles.entries.push_back(std::move(entry));
    }
    if (!input.empty()) return TranslationProfiles{};
    return profiles;
}

bool save_translation_profiles(const TranslationProfiles& profiles) {
    if (profiles.entries.empty() || profiles.entries.size() > translation_service_limit || profiles.primary >= profiles.entries.size())
        return false;
    std::vector<BYTE> data;
    append(data, version);
    append(data, static_cast<DWORD>(profiles.entries.size()));
    append(data, static_cast<DWORD>(profiles.primary));
    for (const auto& entry : profiles.entries) {
        if (!valid_entry(entry)) return false;
        const auto& profile = entry.connection;
        append(data, profile.enabled ? DWORD{1} : DWORD{0});
        append(data, static_cast<DWORD>(profile.protocol));
        append(data, &profile.credential_scope, sizeof(profile.credential_scope));
        append(data, entry.name);
        append(data, profile.endpoint);
        append(data, profile.model);
        append(data, profile.region);
        append(data, profile.app_id);
        append(data, profile.webhook_body);
        append(data, profile.webhook_path);
    }

    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, path, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) return false;
    const bool saved = RegSetValueExW(key, value_name, 0, REG_BINARY, data.data(), static_cast<DWORD>(data.size())) == ERROR_SUCCESS;
    RegCloseKey(key);
    return saved;
}

void run_translation_requests(std::span<const NamedTranslationProfile> services, std::wstring_view text,
    std::wstring_view from, std::wstring_view to, TextTask task, std::stop_token stop, const TranslationRequestUpdate& update) {
    const auto translate = [&](size_t index) {
        TranslateResult result;
        try {
            result = translate_text(services[index].connection, text, from, to, stop,
                [&](std::wstring_view piece) { update(index, piece, std::nullopt); }, task);
        } catch (...) {}
        update(index, {}, result);
    };
    if (services.size() == 1) { translate(0); return; }
    std::array<std::jthread, translation_service_limit> requests;
    for (size_t i = 0; i < std::min(services.size(), requests.size()); ++i) {
        try { requests[i] = std::jthread([&, i] { translate(i); }); }
        catch (...) { update(i, {}, TranslateResult{}); }
    }
}

} // namespace wsnip::win
