#include "win/signed_translation.hpp"

#include "win/service_json.hpp"

#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <mutex>

namespace wsnip::win {
namespace {
constexpr size_t baidu_bytes_per_request = 6000;
constexpr size_t youdao_units_per_request = 5000;
constexpr size_t response_limit = 2 * 1024 * 1024;
constexpr size_t result_limit = 48000;
constexpr std::wstring_view whitespace = L" \t\r\n";

struct Phrase {
    size_t block, offset;
    std::wstring_view text;
    std::string utf8;
};

std::string utf8(std::wstring_view text, DWORD flags = WC_ERR_INVALID_CHARS) {
    if (text.empty()) return {};
    const auto count = static_cast<int>(text.size());
    const int size = WideCharToMultiByte(CP_UTF8, flags, text.data(), count, nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string result(static_cast<size_t>(size), '\0');
    if (WideCharToMultiByte(CP_UTF8, flags, text.data(), count, result.data(), size, nullptr, nullptr) != size) return {};
    return result;
}

std::string_view language_code(std::wstring_view label, bool baidu) {
    struct Language { std::wstring_view label; std::string_view baidu, youdao; };
    constexpr Language languages[]{
        {L"Simplified Chinese", "zh", "zh-CHS"}, {L"Traditional Chinese", "cht", "zh-CHT"},
        {L"English", "en", "en"}, {L"Japanese", "jp", "ja"}, {L"Korean", "kor", "ko"}, {L"French", "fra", "fr"},
        {L"German", "de", "de"}, {L"Spanish", "spa", "es"}, {L"Russian", "ru", "ru"}, {L"Portuguese", "pt", "pt"},
    };
    for (const auto& language : languages)
        if (label == language.label) return baidu ? language.baidu : language.youdao;
    return {};
}

void form_field(std::string& body, std::string_view key, std::string_view value) {
    if (!body.empty()) body += '&';
    body.append(key).append("=");
    constexpr auto hex = "0123456789ABCDEF";
    for (unsigned char ch : value) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
            ch == '-' || ch == '_' || ch == '.' || ch == '~') body += static_cast<char>(ch);
        else { body += '%'; body += hex[ch >> 4]; body += hex[ch & 15]; }
    }
}

std::string new_salt(bool baidu) {
    if (baidu) {
        uint32_t nonce{};
        if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&nonce), sizeof(nonce), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) return {};
        return std::to_string(nonce & 0x7fff'ffff);
    }
    GUID id{};
    wchar_t guid[39]{};
    if (FAILED(CoCreateGuid(&id)) || StringFromGUID2(id, guid, static_cast<int>(std::size(guid))) != std::size(guid)) return {};
    return {guid + 1, guid + 37};
}

std::string signature(bool baidu, std::string_view app, std::string_view query, std::string_view salt,
                      std::string_view time, std::wstring_view secret) {
    struct SignatureInput {
        std::string value;
        ~SignatureInput() { SecureZeroMemory(value.data(), value.size()); }
    } input;
    input.value.reserve(app.size() + query.size() + salt.size() + time.size() + secret.size());
    input.value.append(app).append(query).append(salt).append(time);
    input.value.append(secret.begin(), secret.end());
    BCRYPT_ALG_HANDLE algorithm{};
    if (BCryptOpenAlgorithmProvider(&algorithm, baidu ? BCRYPT_MD5_ALGORITHM : BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return {};
    std::array<UCHAR, 32> digest{};
    const ULONG length = baidu ? 16 : 32;
    const auto status = BCryptHash(algorithm, nullptr, 0, reinterpret_cast<PUCHAR>(input.value.data()),
        static_cast<ULONG>(input.value.size()), digest.data(), length);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status < 0) return {};
    constexpr auto hex = "0123456789abcdef";
    std::string result;
    for (const auto byte : std::span(digest).first(length)) { result += hex[byte >> 4]; result += hex[byte & 15]; }
    return result;
}

std::string signed_form(bool baidu, std::span<const Phrase> phrases, std::string_view from, std::string_view to,
                        std::wstring_view id, std::wstring_view secret) {
    const auto salt = new_salt(baidu);
    if (salt.empty()) return {};
    const std::string app(id.begin(), id.end());
    const auto time = baidu ? std::string{} : std::to_string(std::time(nullptr));
    std::string query, body, input;
    if (baidu) {
        for (const auto& phrase : phrases) {
            if (!query.empty()) query += '\n';
            query += phrase.utf8;
        }
        form_field(body, "q", query);
        input = std::move(query);
    } else {
        std::wstring joined;
        for (const auto& phrase : phrases) {
            joined.append(phrase.text);
            form_field(body, "q", phrase.utf8);
        }
        // The provider's Java and C# examples count UTF-16 code units.
        if (joined.size() <= 20) input = utf8(joined);
        else input = utf8(std::wstring_view(joined).substr(0, 10), 0) + std::to_string(joined.size()) +
            utf8(std::wstring_view(joined).substr(joined.size() - 10), 0);
        form_field(body, "signType", "v3");
        form_field(body, "curtime", time);
    }
    const auto sign = signature(baidu, app, input, salt, time, secret);
    if (sign.empty()) return {};
    form_field(body, baidu ? "appid" : "appKey", app);
    form_field(body, "from", from);
    form_field(body, "to", to);
    form_field(body, "salt", salt);
    form_field(body, "sign", sign);
    return body;
}

bool is_error(json::IJsonObject& reply, bool baidu) {
    if (baidu) {
        ComPtr<json::IJsonValue> error;
        return SUCCEEDED(reply.GetNamedValue(HString(L"error_code").value, &error));
    }
    if (const auto invalid = json_array(reply, L"errorIndex")) {
        UINT32 count{};
        if (!array_size(invalid, count) || count) return true;
    }
    if (json_string(reply, L"errorCode") == L"0") return false;
    double number{};
    return FAILED(reply.GetNamedNumber(HString(L"errorCode").value, &number)) || number != 0;
}

bool wait_for_baidu(std::chrono::steady_clock::time_point deadline, std::stop_token stop) {
    if (std::chrono::steady_clock::now() < deadline) {
        std::mutex mutex;
        std::unique_lock lock(mutex);
        std::condition_variable_any timer;
        timer.wait_until(lock, stop, deadline, [] { return false; });
    }
    return !stop.stop_requested();
}
} // namespace

std::wstring_view signed_translation_endpoint(const TranslationProfile& profile) {
    if (!profile.endpoint.empty()) return profile.endpoint;
    return profile.protocol == TranslationProtocol::Baidu ? L"https://fanyi-api.baidu.com/api/trans/vip/translate" :
        L"https://openapi.youdao.com/v2/api";
}

bool valid_translation_app_id(std::wstring_view id) {
    return !id.empty() && id.size() <= translation_app_id_limit && std::ranges::all_of(id, [](wchar_t ch) {
        return (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') || (ch >= L'0' && ch <= L'9') || ch == L'-' || ch == L'_';
    });
}

BlockTranslation request_signed_translation(const TranslationProfile& profile, const ServiceUrl& endpoint,
                                             std::wstring_view secret, std::span<const std::wstring> blocks,
                                             std::wstring_view from, std::wstring_view to, std::stop_token stop) {
    using Clock = std::chrono::steady_clock;
    const bool baidu = profile.protocol == TranslationProtocol::Baidu;
    const auto source = from.empty() ? std::string_view("auto") : language_code(from, baidu);
    const auto target = language_code(to, baidu);
    if (source.empty() || target.empty()) return {{TranslateStatus::UnsupportedLanguage}, {}};
    const auto limit = baidu ? baidu_bytes_per_request : youdao_units_per_request;
    const auto size = [baidu](const Phrase& phrase) { return baidu ? phrase.utf8.size() : phrase.text.size(); };
    std::vector<Phrase> phrases;
    size_t read{};
    for (size_t block = 0; block < blocks.size(); ++block) {
        const std::wstring_view original = blocks[block];
        if (original.size() > translation_text_limit - read) return {{TranslateStatus::Limit}, {}};
        if (original.find(L'\0') != original.npos) return {{TranslateStatus::InvalidResponse}, {}};
        read += original.size();
        for (size_t start = 0; start < original.size();) {
            const auto count = original.substr(start).find_first_of(L"\r\n");
            const auto line = original.substr(start, count);
            const auto first = line.find_first_not_of(whitespace);
            if (first != line.npos) {
                const auto text = line.substr(first, line.find_last_not_of(whitespace) - first + 1);
                Phrase phrase{block, start + first, text, utf8(text)};
                if (phrase.utf8.empty()) return {{TranslateStatus::InvalidResponse}, {}};
                if (size(phrase) > limit) return {{TranslateStatus::Limit}, {}};
                phrases.push_back(std::move(phrase));
            }
            start += line.size() + 1;
        }
    }

    if (FAILED(RoInitialize(RO_INIT_MULTITHREADED))) return {};
    struct Apartment { ~Apartment() { RoUninitialize(); } } apartment;
    const auto factory = service_json_factory();
    if (!factory) return {{TranslateStatus::InvalidResponse}, {}};
    std::vector<std::wstring> output(blocks.size());
    std::vector<size_t> offsets(blocks.size());
    Clock::time_point next_request{};
    size_t written{};
    for (size_t start = 0; start < phrases.size();) {
        size_t end = start, weight{};
        while (end < phrases.size() && end - start < translation_block_limit) {
            const auto added = size(phrases[end]) + (baidu && end != start ? 1u : 0u);
            if (added > limit - weight) break;
            weight += added;
            ++end;
        }
        const std::span<const Phrase> batch(phrases.data() + start, end - start);
        auto body = signed_form(baidu, batch, source, target, profile.app_id, secret);
        if (body.empty()) return {{TranslateStatus::Network}, {}};
        if (!wait_for_baidu(next_request, stop)) return {{TranslateStatus::Canceled}, {}};
        if (baidu && !endpoint.local) next_request = Clock::now() + std::chrono::seconds(1);
        std::string response;
        const auto received = post_service(endpoint, L"Content-Type: application/x-www-form-urlencoded; charset=utf-8\r\nAccept: application/json\r\n",
            body, response_limit, stop, [&](std::string_view part, bool stream) { if (!stream) response.append(part); return !stream; });
        if (received.result.status != TranslateStatus::Complete) return {received.result, {}};
        if (received.streaming) return {{TranslateStatus::InvalidResponse}, {}};
        const auto reply = parse_json_object(*factory.Get(), wide(response));
        if (!reply || is_error(*reply.Get(), baidu)) return {{TranslateStatus::InvalidResponse}, {}};
        const auto results = json_array(*reply.Get(), baidu ? L"trans_result" : L"translateResults");
        UINT32 count{};
        if (!array_size(results, count) || count != batch.size()) return {{TranslateStatus::InvalidResponse}, {}};
        for (UINT32 i = 0; i < count; ++i) {
            ComPtr<json::IJsonObject> item;
            const auto& phrase = batch[i];
            if (FAILED(results->GetObjectAt(i, &item)) || !item || json_string(*item.Get(), baidu ? L"src" : L"query") != phrase.text)
                return {{TranslateStatus::InvalidResponse}, {}};
            auto text = json_string(*item.Get(), baidu ? L"dst" : L"translation");
            if (text.find(L'\0') != text.npos || text.find_first_not_of(whitespace) == text.npos)
                return {{TranslateStatus::InvalidResponse}, {}};
            auto& cursor = offsets[phrase.block];
            const auto formatting = phrase.offset - cursor;
            if (formatting + text.size() > result_limit - written) return {{TranslateStatus::Limit}, {}};
            output[phrase.block].append(blocks[phrase.block], cursor, formatting).append(text);
            written += formatting + text.size();
            cursor = phrase.offset + phrase.text.size();
        }
        start = end;
    }
    if (stop.stop_requested()) return {{TranslateStatus::Canceled}, {}};
    for (size_t i = 0; i < blocks.size(); ++i) {
        const auto remainder = blocks[i].size() - offsets[i];
        if (remainder > result_limit - written) return {{TranslateStatus::Limit}, {}};
        output[i].append(blocks[i], offsets[i], remainder);
        written += remainder;
    }
    return {{TranslateStatus::Complete}, std::move(output)};
}

} // namespace wsnip::win
