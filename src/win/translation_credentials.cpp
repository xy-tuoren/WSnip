#include "win/translation_credentials.hpp"
#include "core/llm_presets.hpp"
#include "win/service_fields.hpp"
#include "win/service_json.hpp"
#include "win/signed_translation.hpp"
#include "win/webhook_translation.hpp"

#include <bcrypt.h>
#include <objbase.h>
#include <wincred.h>

#include <algorithm>
#include <array>
#include <cstring>

namespace wsnip::win {
namespace {
constexpr auto legacy_credential_target = L"WSnip/Translation/ChatCompletions";
constexpr DWORD endpoint_digest_bytes = sizeof(wchar_t) * 64;

std::wstring sha256_text(std::wstring_view target) {
    BCRYPT_ALG_HANDLE algorithm{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return {};
    std::array<UCHAR, 32> digest{};
    const auto result = BCryptHash(algorithm, nullptr, 0,
        reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(target.data())), static_cast<ULONG>(target.size() * sizeof(wchar_t)),
        digest.data(), static_cast<ULONG>(digest.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (result < 0) return {};
    constexpr auto hex = L"0123456789abcdef";
    std::wstring name;
    for (const auto byte : digest) { name += hex[byte >> 4]; name += hex[byte & 15]; }
    return name;
}

std::wstring credential_target(const TranslationProfile& profile, std::wstring_view digest) {
    if (digest.empty()) return {};
    constexpr std::array names{L"ChatCompletions", L"Responses", L"Anthropic", L"Gemini", L"DeepL", L"Microsoft",
                               L"", L"Baidu", L"Youdao", L"Tencent", L"Caiyun", L"NiuTrans", L"Webhook", L"", L"DeepLX"};
    static_assert(names.size() == static_cast<size_t>(TranslationProtocol::Count));
    const auto index = static_cast<size_t>(profile.protocol);
    if (index >= names.size() || !*names[index]) return {};
    std::wstring target = L"WSnip/Translation/";
    if (!IsEqualGUID(profile.credential_scope, GUID{})) {
        wchar_t scope[39]{};
        if (!StringFromGUID2(profile.credential_scope, scope, static_cast<int>(std::size(scope)))) return {};
        target += scope;
        target += L'/';
    }
    target += names[index];
    target += L'/';
    target += digest;
    return target;
}

bool uses_legacy_key(const TranslationProfile& profile) {
    return profile.protocol == TranslationProtocol::ChatCompletions && IsEqualGUID(profile.credential_scope, GUID{});
}

enum class KeyRead { Missing, Found, Error };

KeyRead read_key(const wchar_t* target, std::wstring_view expected, TranslationSecret& key, bool shared_slot = false) {
    PCREDENTIALW value{};
    if (!CredReadW(target, CRED_TYPE_GENERIC, 0, &value))
        return GetLastError() == ERROR_NOT_FOUND ? KeyRead::Missing : KeyRead::Error;
    struct ReleaseCredential {
        PCREDENTIALW value;
        ~ReleaseCredential() {
            SecureZeroMemory(value->CredentialBlob, value->CredentialBlobSize);
            CredFree(value);
        }
    } credential{value};
    const DWORD bytes = value->CredentialBlobSize;
    const bool matches = bytes > endpoint_digest_bytes && bytes <= endpoint_digest_bytes + translation_key_limit * sizeof(wchar_t) &&
        bytes % sizeof(wchar_t) == 0 && std::memcmp(value->CredentialBlob, expected.data(), endpoint_digest_bytes) == 0;
    if (matches) {
        key.value.resize((bytes - endpoint_digest_bytes) / sizeof(wchar_t));
        std::memcpy(key.value.data(), value->CredentialBlob + endpoint_digest_bytes, bytes - endpoint_digest_bytes);
    }
    if (matches) return KeyRead::Found;
    // The one shared legacy slot may belong to another endpoint.
    if (shared_slot && bytes > endpoint_digest_bytes &&
        std::memcmp(value->CredentialBlob, expected.data(), endpoint_digest_bytes) != 0) return KeyRead::Missing;
    return KeyRead::Error;
}

// One credential keeps key and headers atomic, including on rollback.
// Old credentials contain only the key. A NUL cannot occur in a valid
// token, so an old build rejects the combined record as an invalid key.
struct ModelAuth {
    std::wstring_view key, json;
    TranslationSecret extra;

    bool has(std::wstring_view name) const {
        const auto& all = extra.value;
        return all.starts_with(name) || all.find(L"\r\n" + std::wstring(name)) != all.npos;
    }

    bool read(std::wstring_view value) {
        if (value.size() > translation_key_limit) return false;
        const auto separator = value.find(L'\0');
        key = value.substr(0, separator);
        if (!valid_translation_key(key)) return false;
        if (separator == value.npos) return true;
        json = value.substr(separator + 1);
        if (json.empty() || json.find(L'\0') != json.npos) return false;
        const JsonApartment apartment;
        if (!apartment.available()) return false;
        const auto factory = service_json_factory();
        if (!factory || !append_json_service_headers(*factory.Get(), json, extra.value, {})) return false;
        if (extra.value.empty()) json = {};
        return !has(L"content-type:") && !has(L"accept:") &&
               (key.empty() || (!has(L"authorization:") && !has(L"x-api-key:") && !has(L"x-goog-api-key:")));
    }
};

std::wstring verification_for_headers(const TranslationProfile& profile, std::wstring_view headers) {
    if (!translation_uses_model(profile.protocol) || profile.model.empty()) return {};
    wchar_t scope[39]{};
    if (!StringFromGUID2(profile.credential_scope, scope, static_cast<int>(std::size(scope)))) return {};
    std::wstring text = translation_endpoint_digest(profile);
    if (text.empty()) return {};
    text.append(L"\n").append(scope).append(L"\n").append(std::to_wstring(static_cast<unsigned>(profile.protocol)));
    text.append(L"\n").append(profile.model);
    if (!headers.empty()) {
        const auto digest = sha256_text(headers);
        if (digest.empty()) return {};
        text.append(L"\n").append(digest);
    }
    return sha256_text(text);
}

ModelAccess access_with_key(const TranslationProfile& profile, std::wstring_view value, ModelAuth& auth) {
    if (!auth.read(value)) return ModelAccess::CredentialsUnavailable;
    if (!auth.key.empty()) return ModelAccess::Ready;
    const auto endpoint = effective_translation_endpoint(profile);
    const auto url = parse_service_url(endpoint);
    if (url.host.empty()) return ModelAccess::CredentialsUnavailable;
    if (url.local) return ModelAccess::Ready;
    if (const auto* preset = match_llm_preset(endpoint); preset && preset->group != LlmPresetGroup::Local)
        return ModelAccess::RequiresKey;
    if (!profile.keyless_check.empty() && profile.keyless_check == verification_for_headers(profile, auth.json))
        return ModelAccess::Ready;
    return ModelAccess::NeedsTest;
}

} // namespace

std::wstring translation_endpoint_digest(const TranslationProfile& profile) {
    const auto endpoint = effective_translation_endpoint(profile);
    if (parse_service_url(endpoint).host.empty()) return {};
    // Keep digests for existing protocols stable. Signed services also bind the key to the account ID.
    std::wstring target(endpoint);
    if (translation_uses_app_id(profile.protocol)) target.append(L"\n").append(profile.app_id);
    return sha256_text(target);
}

bool compose_model_credential(const TranslationProfile& profile, std::wstring_view key, std::wstring_view headers,
                              TranslationSecret& output) {
    if (!translation_uses_model(profile.protocol) || !valid_translation_key(key) ||
        headers.find(L'\0') != headers.npos || !output.value.empty()) return false;
    if (key.empty() && headers.empty()) return true;
    TranslationSecret saved;
    ModelAuth current;
    if (key.empty() || headers.empty()) {
        if (!load_translation_key(profile, saved) || !current.read(saved.value)) return false;
        if (key.empty()) key = current.key;
        if (headers.empty()) headers = current.json;
    }
    if (headers == L"{}" && !key.empty()) headers = {};
    const auto size = key.size() + (headers.empty() ? 0 : headers.size() + 1);
    if (size > translation_key_limit) return false;
    TranslationSecret candidate;
    candidate.value.reserve(size);
    candidate.value.assign(key);
    if (!headers.empty()) {
        candidate.value.push_back(L'\0');
        candidate.value.append(headers);
    }
    if (!ModelAuth{}.read(candidate.value)) return false;
    output.value.swap(candidate.value);
    return true;
}

std::wstring keyless_model_check(const TranslationProfile& profile, std::wstring_view unsaved_key) {
    if (!translation_uses_model(profile.protocol)) return {};
    TranslationSecret saved;
    if (unsaved_key.empty() && !load_translation_key(profile, saved)) return {};
    ModelAuth auth;
    if (!auth.read(unsaved_key.empty() ? std::wstring_view(saved.value) : unsaved_key) || !auth.key.empty()) return {};
    return verification_for_headers(profile, auth.json);
}

bool load_translation_key(const TranslationProfile& profile, TranslationSecret& key) {
    SecureZeroMemory(key.value.data(), key.value.size() * sizeof(wchar_t));
    key.value.clear();
    const auto digest = translation_endpoint_digest(profile);
    const auto target = credential_target(profile, digest);
    if (target.empty()) return false;
    auto result = read_key(target.c_str(), digest, key);
    if (result == KeyRead::Missing && uses_legacy_key(profile))
        result = read_key(legacy_credential_target, digest, key, true);
    return result != KeyRead::Error;
}

ModelAccess model_access(const TranslationProfile& profile, std::wstring_view unsaved_key) {
    if (!translation_uses_model(profile.protocol)) return ModelAccess::Ready;
    TranslationSecret saved;
    if (unsaved_key.empty() && !load_translation_key(profile, saved)) return ModelAccess::CredentialsUnavailable;
    ModelAuth auth;
    return access_with_key(profile, unsaved_key.empty() ? std::wstring_view(saved.value) : unsaved_key, auth);
}

bool valid_translation_key(std::wstring_view key) {
    return key.empty() || service_token(key, translation_key_limit);
}

bool save_translation_key(const TranslationProfile& profile, std::wstring_view value) {
    if (value.empty()) return false;
    if (translation_uses_model(profile.protocol)) {
        ModelAuth auth;
        if (!auth.read(value)) return false;
        if (auth.key.empty() && auth.json.empty()) return clear_translation_key(profile);
    } else if (!(profile.protocol == TranslationProtocol::Webhook ? valid_webhook_credential(value) : valid_translation_key(value)))
        return false;
    if (translation_uses_app_id(profile.protocol) && !valid_translation_app_id(profile.app_id)) return false;
    TranslationSecret blob{translation_endpoint_digest(profile)};
    auto name = credential_target(profile, blob.value);
    if (name.empty()) return false;
    blob.value += value;
    CREDENTIALW credential{};
    credential.Type = CRED_TYPE_GENERIC;
    credential.TargetName = name.data();
    credential.CredentialBlobSize = static_cast<DWORD>(blob.value.size() * sizeof(wchar_t));
    credential.CredentialBlob = reinterpret_cast<LPBYTE>(blob.value.data());
    credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
    credential.UserName = const_cast<wchar_t*>(L"WSnip");
    return CredWriteW(&credential, 0) != FALSE;
}

bool clear_translation_key(const TranslationProfile& profile) {
    const auto digest = translation_endpoint_digest(profile);
    const auto name = credential_target(profile, digest);
    if (name.empty()) return false;
    const auto remove = [](const wchar_t* target) {
        return CredDeleteW(target, CRED_TYPE_GENERIC, 0) || GetLastError() == ERROR_NOT_FOUND;
    };
    TranslationSecret legacy;
    if (uses_legacy_key(profile) && read_key(legacy_credential_target, digest, legacy) == KeyRead::Found &&
        !remove(legacy_credential_target)) return false;
    return remove(name.c_str());
}

bool add_model_auth_headers(const TranslationProfile& profile, std::wstring_view unsaved_key, TranslationSecret& headers,
                            ModelRequest request) {
    TranslationSecret saved_key;
    if (unsaved_key.empty() && !load_translation_key(profile, saved_key)) return false;
    ModelAuth auth;
    const auto access = access_with_key(profile, unsaved_key.empty() ? std::wstring_view(saved_key.value) : unsaved_key, auth);
    if (access != ModelAccess::Ready && !(request == ModelRequest::ListModels && access == ModelAccess::NeedsTest))
        return false;
    headers.value.reserve(headers.value.size() + auth.key.size() + auth.extra.value.size() + 70);
    const bool anthropic = profile.protocol == TranslationProtocol::Anthropic;
    if (anthropic && !auth.has(L"anthropic-version:")) headers.value += L"anthropic-version: 2023-06-01\r\n";
    headers.value += auth.extra.value;
    if (auth.key.empty()) return true;
    if (profile.protocol == TranslationProtocol::Gemini) headers.value += L"x-goog-api-key: ";
    else headers.value += anthropic ? L"x-api-key: " : L"Authorization: Bearer ";
    headers.value.append(auth.key).append(L"\r\n");
    return true;
}

} // namespace wsnip::win
