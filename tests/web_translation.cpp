#include "loopback_http.hpp"

#include "win/translation_service.hpp"

#include <objbase.h>

#include <array>

using namespace wsnip::win;

namespace {
using wsnip::tests::LoopbackHttp;
using wsnip::tests::check;
using wsnip::tests::write_all;
constexpr auto path = L"/translate";
constexpr auto google_batch_request = "q=Hello.%20Thanks.%0A%23%20%E4%B8%AD%E6%96%87%20%26%20%2B&sl=auto&tl=en&dt=t&dj=1&ie=UTF-8&client=gtx";
const std::array<std::wstring, 2> google_source{L"Hello. Thanks.", L"# 中文 & +"};
constexpr auto dlx_batch_request = R"({"text":["Hi","Thanks"],"source_lang":"auto","target_lang":"ZH"})";
const std::array<std::wstring, 2> dlx_source{L"Hi", L"Thanks"};

struct Connection {
    TranslationProfile profile;
    explicit Connection(const LoopbackHttp& server, TranslationProtocol protocol) : profile{true, server.origin() + path, {}, protocol} {
        check(SUCCEEDED(CoCreateGuid(&profile.credential_scope)), "Create an isolated translation profile");
    }
    ~Connection() { if (profile.protocol == TranslationProtocol::DeepLX) clear_translation_key(profile); }
};

LoopbackHttp::Exchange exchange(std::string body, std::string response, bool bearer = false, int status = 200) {
    return {
        [response = std::move(response), status](SOCKET client) {
            write_all(client, "HTTP/1.1 " + std::to_string(status) + " Result\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n");
            write_all(client, response);
        },
        [body = std::move(body), bearer](std::string_view request) {
            const auto boundary = request.find("\r\n\r\n");
            if (boundary == request.npos || !request.starts_with("POST /translate HTTP/") || request.substr(boundary + 4) != body) return false;
            const auto auth = request.substr(0, boundary + 2);
            return bearer ? auth.find("\r\nAuthorization: Bearer fixture-dlx\r\n") != auth.npos
                          : auth.find("\r\nAuthorization:") == auth.npos;
        },
    };
}

void google_text_and_blocks() {
    const TranslationProfile official{true, {}, {}, TranslationProtocol::GoogleDirect};
    check(valid_translation_profile(official) && effective_translation_endpoint(official) == google_direct_endpoint &&
          !save_translation_key(official, L"fixture-google"), "Google web translation requires no credential");
    LoopbackHttp server(std::vector<LoopbackHttp::Exchange>{
        exchange("q=Hello&sl=en&tl=zh-TW&dt=t&dj=1&ie=UTF-8&client=gtx", R"({"sentences":[{"trans":"你好","orig":"Hello"}]})"),
        exchange(google_batch_request, R"({"sentences":[{"trans":"Hello. ","orig":"Hello. "},{"orig":"Thanks.\n","trans":"Thank you.\n"},{"orig":"# 中文 & +","trans":"# Chinese & +"}]})"),
    });
    const Connection scope(server, TranslationProtocol::GoogleDirect);
    std::wstring result;
    check(translate_text(scope.profile, L"Hello", L"English", L"Traditional Chinese", {}, [&](std::wstring_view text) {
        result.append(text);
    }).status == TranslateStatus::Complete && result == L"你好", "Use Google language codes without a model or key");
    const auto batch = translate_blocks(scope.profile, google_source, L"English", {});
    server.join();
    check(server.request_count() == 2 && batch.result.status == TranslateStatus::Complete &&
          batch.blocks == std::vector<std::wstring>{L"Hello. Thank you.", L"# Chinese & +"},
          "Encode Google UTF-8 form fields and match sentences back to their screenshot paragraphs");
}

void google_rejects_unaligned() {
    for (const auto json : {R"({"sentences":[{"trans":"Hello. Thank you.","orig":"Hello. Thanks."}]})",
                            R"({"sentences":[{"trans":"Joined","orig":"Hello. Thanks.\n# 中文 & +"}]})",
                            R"({"sentences":[{"orig":"# 中文 & +","trans":"Second"},{"orig":"Hello. Thanks.","trans":"First"}]})",
                            R"({"sentences":[{"orig":"Hello. Thanks.","trans":6},{"orig":"# 中文 & +","trans":"Second"}]})"}) {
        LoopbackHttp server(std::vector{exchange(google_batch_request, json)});
        const Connection scope(server, TranslationProtocol::GoogleDirect);
        const auto batch = translate_blocks(scope.profile, google_source, L"English", {});
        server.join();
        check(server.request_received() && batch.result.status == TranslateStatus::InvalidResponse && batch.blocks.empty(),
              "Refuse Google results with omitted, merged, reordered or malformed paragraphs");
    }
}

void dlx_text_and_blocks() {
    check(!valid_translation_profile({true, {}, {}, TranslationProtocol::DeepLX}), "DLX uses an explicit self-hosted endpoint");
    LoopbackHttp server(std::vector<LoopbackHttp::Exchange>{
        exchange(R"({"text":"Hi \"friend\"","source_lang":"EN","target_lang":"ZH"})", R"({"code":200,"data":"朋友你好"})", true),
        exchange(dlx_batch_request, R"({"code":200,"data":["你好","谢谢"]})", true),
        exchange(dlx_batch_request, R"({"code":200,"data":["你好","谢谢"]})"),
    });
    const Connection scope(server, TranslationProtocol::DeepLX);
    check(save_translation_key(scope.profile, L"fixture-dlx"), "Save the optional DLX Bearer token for the chosen endpoint");
    std::wstring result;
    check(translate_text(scope.profile, L"Hi \"friend\"", L"English", L"Simplified Chinese", {}, [&](std::wstring_view text) {
        result.append(text);
    }).status == TranslateStatus::Complete && result == L"朋友你好", "Use a single string for DLX text translation");
    const auto batch = translate_blocks(scope.profile, dlx_source, L"Simplified Chinese", {});
    check(batch.result.status == TranslateStatus::Complete && batch.blocks == std::vector<std::wstring>{L"你好", L"谢谢"},
          "Use a JSON array to keep DLX screenshot paragraphs ordered");
    const Connection second_service(server, TranslationProtocol::DeepLX);
    check(translate_blocks(second_service.profile, dlx_source, L"Simplified Chinese", {}).result.status == TranslateStatus::Complete,
          "Allow unauthenticated DLX without sending a different profile's token");
    server.join();
    check(server.request_count() == 3, "Verify the DLX credential was included only in the expected requests");
}

void dlx_compatibility_and_limit() {
    LoopbackHttp legacy(std::vector<LoopbackHttp::Exchange>{
        exchange(dlx_batch_request, R"({"code":400,"message":"Invalid request payload"})", false, 400),
        exchange(R"({"text":"Hi\u000aThanks","source_lang":"auto","target_lang":"ZH"})", R"({"code":200,"data":"你好\r\n谢谢\r\n"})"),
    });
    const Connection scope(legacy, TranslationProtocol::DeepLX);
    const auto split = translate_blocks(scope.profile, dlx_source, L"Simplified Chinese", {});
    legacy.join();
    check(legacy.request_count() == 2 && split.result.status == TranslateStatus::Complete &&
          split.blocks == std::vector<std::wstring>{L"你好", L"谢谢"}, "Support legacy DLX after it rejects an array request");

    const std::array<std::wstring, 2> big{std::wstring(1499, L'a'), L"😂"};
    LoopbackHttp batch_limit(std::vector<LoopbackHttp::Exchange>{
        exchange("{\"text\":\"" + std::string(1499, 'a') + "\",\"source_lang\":\"auto\",\"target_lang\":\"EN\"}", R"({"code":200,"data":"First"})"),
        exchange(R"({"text":"😂","source_lang":"auto","target_lang":"EN"})", R"({"code":200,"data":"Second"})"),
    });
    const Connection batch_profile(batch_limit, TranslationProtocol::DeepLX);
    const auto translated = translate_blocks(batch_profile.profile, big, L"English", {});
    batch_limit.join();
    check(batch_limit.request_count() == 2 && translated.result.status == TranslateStatus::Complete &&
          translated.blocks == std::vector<std::wstring>{L"First", L"Second"}, "Count UTF-16 code units for the DLX batch size");

    for (const auto json : {R"({"code":200,"data":["First"]})", R"({"code":500,"data":["First","Second"]})",
                            R"({"code":200,"data":["First",null]})"}) {
        LoopbackHttp invalid(std::vector{exchange(dlx_batch_request, json)});
        const Connection incorrect(invalid, TranslationProtocol::DeepLX);
        const auto rejected = translate_blocks(incorrect.profile, dlx_source, L"Simplified Chinese", {});
        invalid.join();
        check(invalid.request_received() && rejected.result.status == TranslateStatus::InvalidResponse && rejected.blocks.empty(),
              "Publish no partial translations when DLX returns incomplete segments or an API error");
    }
}
} // namespace

void web_translation_tests() {
    google_text_and_blocks();
    google_rejects_unaligned();
    dlx_text_and_blocks();
    dlx_compatibility_and_limit();
}
