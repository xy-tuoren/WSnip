#include "loopback_http.hpp"

#include "win/translation_credentials.hpp"
#include "win/webhook_translation.hpp"

#include <objbase.h>

#include <array>
#include <chrono>

using namespace wsnip::win;
using namespace std::chrono_literals;

namespace {
using wsnip::tests::LoopbackHttp;
using wsnip::tests::check;
using wsnip::tests::write_all;
constexpr auto batch_body = LR"({"payload":{{texts}},"from":"{{from}}","to":"{{to}}"})";
constexpr auto batch_request = R"({"payload":["一 \"二\"\u000d\u000a三 {{from}}","four\\five"],"from":"auto","to":"en"})";
constexpr auto credential = LR"({"Authorization":"Bearer fixture-webhook-ui","X-Client-Key":"fixture-custom","Accept":"application/json"})";
const std::array<std::wstring, 2> segments{L"一 \"二\"\r\n三 {{from}}", L"four\\five"};

struct Connection {
    TranslationProfile profile;
    explicit Connection(const LoopbackHttp& server) : profile{true, server.origin() + L"/api/translate?model=1", {}, TranslationProtocol::Webhook} {
        check(SUCCEEDED(CoCreateGuid(&profile.credential_scope)), "Create an isolated Webhook credential scope");
    }
    ~Connection() { clear_translation_key(profile); }
};

LoopbackHttp::Exchange exchange(std::string body, std::string response, std::string auth = {}, std::string content_type = "application/json") {
    return {
        [response = std::move(response), content_type = std::move(content_type)](SOCKET client) {
            write_all(client, "HTTP/1.1 200 OK\r\nContent-Type: " + content_type + "\r\nConnection: close\r\n\r\n");
            write_all(client, response);
        },
        [body = std::move(body), auth = std::move(auth)](std::string_view request) {
            const auto split = request.find("\r\n\r\n");
            if (split == request.npos || !request.starts_with("POST /api/translate?model=1 HTTP/") || request.substr(split + 4) != body) return false;
            if (auth.empty()) return request.find("fixture-webhook-ui") == request.npos && request.find("fixture-custom") == request.npos;
            std::string headers(request.substr(0, split + 2));
            for (auto& ch : headers) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
            if (headers.find("\r\nauthorization: bearer fixture-webhook-ui\r\n") == headers.npos) return false;
            return auth == "bearer" || (headers.find("\r\nx-client-key: fixture-custom\r\n") != headers.npos &&
                headers.find("\r\naccept: application/json\r\n") != headers.npos);
        },
    };
}

void ordered_blocks_and_scoped_headers() {
    LoopbackHttp server(std::vector<LoopbackHttp::Exchange>{
        exchange(batch_request, R"({"data":[{"t":"First\ncontinued"},{"t":"Second"}]})", "custom"),
        exchange(batch_request, R"({"data":[{"t":"First"},{"t":"Second"}]})"),
        exchange(batch_request, R"({"data":[{"t":"First"},{"t":"Second"}]})"),
    });
    Connection scope(server);
    auto& profile = scope.profile;
    profile.webhook_body = batch_body;
    profile.webhook_path = L"  data.*.t  ";
    check(valid_translation_profile(profile) && valid_webhook_template(profile), "Validate the Webhook JSON template and extraction path");
    check(save_translation_key(profile, credential), "Store JSON request headers in Credential Manager");
    const auto ordered = translate_blocks(profile, segments, L"English", {});
    check(server.request_received(), "Send the expected JSON body and request headers");
    check(ordered.result.status == TranslateStatus::Complete && ordered.blocks == std::vector<std::wstring>{L"First\ncontinued", L"Second"},
          "Expand source JSON once, preserve block ordering and keep multiline results intact");

    auto other_profile = profile;
    check(SUCCEEDED(CoCreateGuid(&other_profile.credential_scope)), "Isolate the second Webhook profile");
    const auto separate = translate_blocks(other_profile, segments, L"English", {});
    check(separate.result.status == TranslateStatus::Complete, "Never send headers for another service with the same URL");

    auto changed = profile;
    changed.endpoint += L"&changed=1";
    TranslationSecret original, endpoint, protocol;
    load_translation_key(profile, original);
    load_translation_key(changed, endpoint);
    changed = profile;
    changed.protocol = TranslationProtocol::DeepL;
    load_translation_key(changed, protocol);
    check(original.value == credential && endpoint.value.empty() && protocol.value.empty(), "Bind custom headers to the full endpoint and protocol");
    check(clear_translation_key(profile), "Remove scoped custom headers");
    check(translate_blocks(profile, segments, L"English", {}).result.status == TranslateStatus::Complete, "Run without auth after clearing headers");
    server.join();
    check(server.request_count() == 3, "Observe the expected Webhook requests");
}

void bearer_and_single_reply() {
    LoopbackHttp server(std::vector<LoopbackHttp::Exchange>{
        exchange(R"({"text":"Hello \"friend\"\\","source_lang":"en","target_lang":"ja"})", "こんにちは", "bearer", "text/plain"),
        exchange(R"({"text":"Hello","source_lang":"auto","target_lang":"ja"})", "\xef\xbb\xbf" R"({"wrapped":[{"value":"こんにちは"}]})", "bearer"),
    });
    Connection scope(server);
    check(save_translation_key(scope.profile, L"fixture-webhook-ui"), "Store a Webhook Bearer token");
    std::wstring result;
    const auto update = [&](std::wstring_view text) { result.append(text); };
    check(translate_text(scope.profile, L"Hello \"friend\"\\", L"English", L"Japanese", {}, update).status == TranslateStatus::Complete &&
          result == L"こんにちは", "Send the default template with a Bearer token and accept plain text");
    result.clear();
    scope.profile.webhook_path = L"wrapped.0.value";
    check(translate_text(scope.profile, L"Hello", L"", L"Japanese", {}, update).status == TranslateStatus::Complete &&
          result == L"こんにちは", "Visit a numbered JSON array element and decode UTF-8 BOM responses");
    server.join();
    check(server.request_count() == 2, "Observe both single-block requests");
}

void rejects_partial_response() {
    for (const auto response : {R"({"data":[{"t":"First"}]})", R"({"data":[{"t":"First"},{"error":42}]})",
                                R"({"data":[{"t":"First"},{"t":42}]})", R"({"data":[{"t":"First"},{"t":"  "}]})",
                                R"({"data":[{"t":"First"},{"t":"Second"},{"t":"Third"}]})", R"({"data":[{"t":"First"})"}) {
        LoopbackHttp server(std::vector{exchange(batch_request, response)});
        Connection scope(server);
        scope.profile.webhook_body = batch_body;
        scope.profile.webhook_path = L"data.*.t";
        const auto translated = translate_blocks(scope.profile, segments, L"English", {});
        server.join();
        check(server.request_received() && translated.result.status == TranslateStatus::InvalidResponse && translated.blocks.empty(),
              "Reject malformed and unequal block counts instead of applying shifted screenshot translations");
    }
    const std::array<std::wstring, 2> two_lines{L"你好", L"谢谢"};
    LoopbackHttp server(std::vector{exchange(R"({"text":"你好\u000a谢谢","source_lang":"auto","target_lang":"en"})",
                                            R"({"result":"Hello\r\nThanks"})")});
    Connection scope(server);
    scope.profile.webhook_path = L"result";
    const auto aligned = translate_blocks(scope.profile, two_lines, L"English", {});
    server.join();
    check(aligned.result.status == TranslateStatus::Complete && aligned.blocks == std::vector<std::wstring>{L"Hello", L"Thanks"},
          "Support MSnip's joined-text template when line counts match");
}

void rejects_invalid_configuration() {
    LoopbackHttp unused([](SOCKET) {}, {});
    Connection scope(unused);
    for (const auto invalid : {LR"({"HOST":"other.test"})", LR"({"X-Token":"one\r\nX-Unwanted: two"})", LR"({"X-Token":123})",
                               LR"({"X-Token":"one","x-token":"two"})", LR"({"Content-Length":"0"})", LR"({"X-Token":"missing" )"}) {
        check(!save_translation_key(scope.profile, invalid), "Reject invalid header fields before storing them");
    }
    auto invalid = scope.profile;
    invalid.webhook_body = LR"({"input":"{{text}}")";
    check(!valid_webhook_template(invalid) && translate_blocks(invalid, segments, L"English", {}).result.status == TranslateStatus::InvalidProfile,
          "Reject an invalid request template before sending source text");
    invalid = scope.profile;
    invalid.webhook_path = L"items..text";
    check(!valid_translation_profile(invalid), "Reject invalid JSON path syntax");
    invalid = scope.profile;
    invalid.webhook_body = L"{\"input\":\"";
    for (int i = 0; i < 100; ++i) invalid.webhook_body += L"{{text}}";
    invalid.webhook_body += L"\"}";
    const std::array<std::wstring, 1> limit{std::wstring(2048, L'字')};
    check(translate_blocks(invalid, limit, L"English", {}).result.status == TranslateStatus::Limit && !unused.request_received(),
          "Bound template expansion before any network request");
}

void cancels_in_flight() {
    const auto request = exchange(batch_request, R"(["one","two"])");
    std::stop_source stop;
    LoopbackHttp server([&](SOCKET client) {
        stop.request_stop();
        request.handle(client);
    }, request.verify);
    Connection scope(server);
    scope.profile.webhook_body = batch_body;
    const auto canceled = translate_blocks(scope.profile, segments, L"English", stop.get_token());
    server.join();
    check(server.request_received() && canceled.result.status == TranslateStatus::Canceled && canceled.blocks.empty(),
          "Cancellation after transmission never publishes partial results");
}
} // namespace

void webhook_translation_tests() {
    ordered_blocks_and_scoped_headers();
    bearer_and_single_reply();
    rejects_partial_response();
    rejects_invalid_configuration();
    cancels_in_flight();
}
