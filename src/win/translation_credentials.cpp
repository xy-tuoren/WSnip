#include "win/translation_credentials.hpp"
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

} // namespace

std::wstring translation_endpoint_digest(const TranslationProfile& profile) {
    const auto endpoint = effective_translation_endpoint(profile);
    if (parse_service_url(endpoint).host.empty()) return {};
    // Keep digests for existing protocols stable. Signed services also bind the key to the account ID.
    std::wstring target(endpoint);
    if (translation_uses_app_id(profile.protocol)) target.append(L"\n").append(profile.app_id);
    BCRYPT_ALG_HANDLE algorithm{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return {};
    std::array<UCHAR, 32> digest{};
    const auto result = BCryptHash(algorithm, nullptr, 0,
        reinterpret_cast<PUCHAR>(target.data()), static_cast<ULONG>(target.size() * sizeof(wchar_t)),
        digest.data(), static_cast<ULONG>(digest.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (result < 0) return {};
    constexpr auto hex = L"0123456789abcdef";
    std::wstring name;
    for (const auto byte : digest) { name += hex[byte >> 4]; name += hex[byte & 15]; }
    return name;
}

namespace {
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

bool read_key(const wchar_t* target, std::wstring_view expected, TranslationSecret& key) {
    PCREDENTIALW value{};
    if (!CredReadW(target, CRED_TYPE_GENERIC, 0, &value)) return false;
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
    return matches;
}

} // namespace

void load_translation_key(const TranslationProfile& profile, TranslationSecret& key) {
    const auto digest = translation_endpoint_digest(profile);
    const auto target = credential_target(profile, digest);
    if (target.empty()) return;
    if (!read_key(target.c_str(), digest, key) && uses_legacy_key(profile))
        read_key(legacy_credential_target, digest, key);
}

bool valid_translation_key(std::wstring_view key) {
    return key.size() <= translation_key_limit && std::ranges::all_of(key, [](wchar_t ch) { return ch >= 0x21 && ch <= 0x7e; });
}

bool save_translation_key(const TranslationProfile& profile, std::wstring_view value) {
    if (value.empty() || !(profile.protocol == TranslationProtocol::Webhook ? valid_webhook_credential(value) : valid_translation_key(value)))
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
    if (uses_legacy_key(profile) && read_key(legacy_credential_target, digest, legacy) &&
        !remove(legacy_credential_target)) return false;
    return remove(name.c_str());
}

bool add_model_auth_headers(const TranslationProfile& profile, std::wstring_view unsaved_key, TranslationSecret& headers) {
    TranslationSecret saved_key;
    if (unsaved_key.empty()) load_translation_key(profile, saved_key);
    const auto key = unsaved_key.empty() ? std::wstring_view(saved_key.value) : unsaved_key;
    if (!valid_translation_key(key)) return false;
    headers.value.reserve(headers.value.size() + key.size() + 70);
    const bool anthropic = profile.protocol == TranslationProtocol::Anthropic;
    if (anthropic) headers.value += L"anthropic-version: 2023-06-01\r\n";
    if (key.empty()) return true;
    if (profile.protocol == TranslationProtocol::Gemini) headers.value += L"x-goog-api-key: ";
    else headers.value += anthropic ? L"x-api-key: " : L"Authorization: Bearer ";
    headers.value.append(key).append(L"\r\n");
    return true;
}

} // namespace wsnip::win
