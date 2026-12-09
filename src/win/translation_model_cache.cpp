#include "win/translation_model_cache.hpp"
#include "win/translation_credentials.hpp"

#include <objbase.h>
#include <algorithm>
#include <array>

namespace wsnip::win {
namespace {
constexpr auto path = L"Software\\WSnip\\TranslationModelLists";
constexpr std::wstring_view format = L"1";
constexpr size_t max_cached_characters = 76 + translation_model_count_limit * (translation_model_limit + 1);

std::array<wchar_t, 39> cache_name(const GUID& scope) {
    std::array<wchar_t, 39> name{};
    StringFromGUID2(scope, name.data(), static_cast<int>(name.size()));
    return name;
}

std::wstring_view take_string(std::wstring_view& remaining) {
    const auto end = remaining.find(L'\0');
    if (end == remaining.npos) return {};
    const auto field = remaining.substr(0, end);
    remaining.remove_prefix(end + 1);
    return field;
}
} // namespace

std::vector<std::wstring> read_cached_translation_models(const TranslationProfile& profile) {
    if (!translation_uses_model(profile.protocol)) return {};
    const auto name = cache_name(profile.credential_scope);
    DWORD bytes{};
    if (RegGetValueW(HKEY_CURRENT_USER, path, name.data(), RRF_RT_REG_MULTI_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS ||
        !bytes || bytes % sizeof(wchar_t) || bytes > max_cached_characters * sizeof(wchar_t)) return {};
    std::wstring buffer(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, path, name.data(), RRF_RT_REG_MULTI_SZ, nullptr, buffer.data(), &bytes) != ERROR_SUCCESS ||
        bytes % sizeof(wchar_t)) return {};
    std::wstring_view remaining(buffer.data(), bytes / sizeof(wchar_t));
    if (take_string(remaining) != format ||
        take_string(remaining) != std::to_wstring(static_cast<int>(profile.protocol))) return {};
    const auto digest = translation_endpoint_digest(profile);
    if (digest.empty() || take_string(remaining) != digest) return {};
    std::vector<std::wstring> models;
    while (remaining != std::wstring_view(L"\0", 1)) {
        const auto model = take_string(remaining);
        if (!valid_translation_model(profile.protocol, model) || models.size() == translation_model_count_limit) return {};
        models.emplace_back(model);
    }
    return models;
}

bool store_cached_translation_models(const TranslationProfile& profile, std::span<const std::wstring> models) {
    if (!translation_uses_model(profile.protocol) || models.empty() || models.size() > translation_model_count_limit ||
        !std::ranges::all_of(models, [&](const auto& name) { return valid_translation_model(profile.protocol, name); })) return false;
    const auto digest = translation_endpoint_digest(profile);
    if (digest.empty()) return false;
    std::wstring data;
    const auto append = [&](std::wstring_view field) { data.append(field).push_back(L'\0'); };
    append(format);
    append(std::to_wstring(static_cast<int>(profile.protocol)));
    append(digest);
    for (const auto& model : models) append(model);
    data.push_back(L'\0');

    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, path, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    const auto name = cache_name(profile.credential_scope);
    const auto result = RegSetValueExW(key, name.data(), 0, REG_MULTI_SZ, reinterpret_cast<const BYTE*>(data.data()),
        static_cast<DWORD>(data.size() * sizeof(wchar_t)));
    RegCloseKey(key);
    return result == ERROR_SUCCESS;
}

void clear_cached_translation_models(const GUID& scope) {
    const auto name = cache_name(scope);
    RegDeleteKeyValueW(HKEY_CURRENT_USER, path, name.data());
}

} // namespace wsnip::win
