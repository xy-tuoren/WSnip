#include "loopback_http.hpp"

#include "win/signed_translation.hpp"

#include <bcrypt.h>
#include <objbase.h>
#include <array>
#include <chrono>

using namespace wsnip::win;
using namespace wsnip::tests;

namespace {
constexpr std::string_view app = "fixture-app", secret = "fixture-secret";
constexpr std::wstring_view wide_secret = L"fixture-secret";
constexpr std::string_view headers = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n";
constexpr auto baidu_reply = R"({"from":"auto","to":"en","trans_result":[{"src":"你好 & 世界","dst":"Hello & world"},{"src":"谢谢","dst":"Thank you"}]})";
constexpr auto youdao_reply = R"({"errorCode":"0","translateResults":[{"query":"The quick brown fox","translation":"敏捷的狐狸"},{"query":"老狗+🐕","translation":"老狗"}]})";

std::string_view form_value(std::string_view request, std::string_view field) {
    const auto start = request.find(field);
    if (start == request.npos) return {};
    auto value = request.substr(start + field.size());
    return value.substr(0, value.find('&'));
}

bool has_signature(std::string_view request, bool baidu, std::string_view input) {
    const auto salt = form_value(request, "&salt=");
    if (request.find(secret) != request.npos) return false;
    if (baidu ? (salt.empty() || salt.find_first_not_of("0123456789") != salt.npos) : salt.size() != 36) return false;
    const auto timestamp = baidu ? std::string_view{} : form_value(request, "&curtime=");
    if (!baidu && (timestamp.empty() || timestamp.find_first_not_of("0123456789") != timestamp.npos)) return false;
    const auto message = std::string(app).append(input).append(salt).append(timestamp).append(secret);
    BCRYPT_ALG_HANDLE algorithm{};
    if (BCryptOpenAlgorithmProvider(&algorithm, baidu ? BCRYPT_MD5_ALGORITHM : BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return false;
    std::array<UCHAR, 32> digest{};
    const ULONG length = baidu ? 16 : 32;
    const auto hashed = BCryptHash(algorithm, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(message.data())),
        static_cast<ULONG>(message.size()), digest.data(), length);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    constexpr auto digits = "0123456789abcdef";
    std::string expected;
    for (ULONG i = 0; i < length; ++i) { expected += digits[digest[i] >> 4]; expected += digits[digest[i] & 15]; }
    return hashed == 0 && form_value(request, "&sign=") == expected;
}

LoopbackHttp::Handler reply(std::string_view body) {
    return [body](SOCKET client) { write_all(client, headers); write_all(client, body); };
}
} // namespace

void signed_translation_tests() {
    const std::array paragraphs{std::wstring(L"\t你好 & 世界\r\n\r\n谢谢 \t")};
    TranslationProfile baidu{true, {}, {}, TranslationProtocol::Baidu, {}, {}, L"fixture-app"};
    check(valid_translation_profile(baidu) && supports_text_task(baidu.protocol, TextTask::Translate) &&
          !supports_text_task(baidu.protocol, TextTask::Polish), "Baidu uses its default endpoint and a model-free profile");
    LoopbackHttp server(reply(baidu_reply), [](std::string_view request) {
        return request.starts_with("POST /baidu HTTP/") && request.find("Content-Type: application/x-www-form-urlencoded") != request.npos &&
            request.find("\r\n\r\nq=%E4%BD%A0%E5%A5%BD%20%26%20%E4%B8%96%E7%95%8C%0A%E8%B0%A2%E8%B0%A2&appid=fixture-app&from=auto&to=en&") != request.npos &&
            has_signature(request, true, "你好 & 世界\n谢谢");
    });
    baidu.endpoint = server.origin() + L"/baidu";
    const auto translated = request_signed_translation(baidu, parse_service_url(baidu.endpoint), wide_secret, paragraphs, {}, L"English", {});
    check(server.request_received() && translated.result.status == TranslateStatus::Complete &&
          translated.blocks == std::vector<std::wstring>{L"\tHello & world\r\n\r\nThank you \t"},
          "Baidu verifies the MD5 form and preserves whitespace and CRLF across translated lines");

    const std::array youdao_paragraphs{std::wstring(L"The quick brown fox"), std::wstring(L"老狗+🐕")};
    TranslationProfile youdao{true, {}, {}, TranslationProtocol::Youdao, {}, {}, L"fixture-app"};
    LoopbackHttp batch(reply(youdao_reply), [](std::string_view request) {
        return request.starts_with("POST /v2/api HTTP/") &&
            request.find("\r\n\r\nq=The%20quick%20brown%20fox&q=%E8%80%81%E7%8B%97%2B%F0%9F%90%95&signType=v3&") != request.npos &&
            request.find("&appKey=fixture-app&from=en&to=zh-CHS&") != request.npos &&
            has_signature(request, false, "The quick 24n fox老狗+🐕");
    });
    youdao.endpoint = batch.origin() + L"/v2/api";
    const auto result = request_signed_translation(youdao, parse_service_url(youdao.endpoint), wide_secret, youdao_paragraphs,
        L"English", L"Simplified Chinese", {});
    check(batch.request_received() && result.result.status == TranslateStatus::Complete &&
          result.blocks == std::vector<std::wstring>{L"敏捷的狐狸", L"老狗"}, "Youdao signs repeated q fields and preserves batch order");

    LoopbackHttp partial(reply(R"({"errorCode":"0","errorIndex":[1],"translateResults":[{"query":"The quick brown fox","translation":"敏捷的狐狸"}]})"), {});
    const auto rejected = request_signed_translation(youdao, parse_service_url(partial.origin()), wide_secret, youdao_paragraphs, {}, L"English", {});
    check(rejected.result.status == TranslateStatus::InvalidResponse && rejected.blocks.empty(), "Reject partially translated batches");
    const std::array oversized{std::wstring(5001, L'x')};
    check(request_signed_translation(youdao, parse_service_url(partial.origin()), wide_secret, oversized, {}, L"English", {}).result.status ==
          TranslateStatus::Limit, "Reject overlong vendor inputs before posting");

    if (!GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0)) return;
    LoopbackHttp desktop(reply(baidu_reply), {});
    baidu.endpoint = desktop.origin();
    check(SUCCEEDED(CoCreateGuid(&baidu.credential_scope)), "Create unique signed key test scope");
    struct RemoveKey { const TranslationProfile& profile; ~RemoveKey() { clear_translation_key(profile); } } remove{baidu};
    check(save_translation_key(baidu, wide_secret), "Store credential in the signed profile's application scope");
    auto other = baidu;
    other.app_id = L"other-app";
    const auto discard = [](std::wstring_view) {};
    check(translate_text(other, paragraphs.front(), {}, L"English", {}, discard).status == TranslateStatus::InvalidProfile &&
          !desktop.request_received(), "Never send a signature using the secret from a different app ID");
    check(translate_text(baidu, paragraphs.front(), {}, L"English", {}, discard).status == TranslateStatus::Complete &&
          desktop.request_received(), "Use the signed service through the usual translation entry point");
}
