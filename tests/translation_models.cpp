#include "loopback_http.hpp"

#include "win/translation_models.hpp"

using namespace wsnip::win;
using wsnip::tests::check;
using wsnip::tests::LoopbackHttp;
using wsnip::tests::write_all;

namespace {
LoopbackHttp::Exchange model_page(std::string expected_path, std::string header, std::string body,
                                  std::string required_version = {}) {
    return {
        [body = std::move(body)](SOCKET client) {
            write_all(client, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n");
            write_all(client, body);
        },
        [path = std::move(expected_path), header = std::move(header), version = std::move(required_version)](std::string_view request) {
            return request.starts_with("GET " + path + " HTTP/") && request.ends_with("\r\n\r\n") &&
                request.find("\r\n" + header + "\r\n") != request.npos &&
                (version.empty() || request.find("\r\n" + version + "\r\n") != request.npos);
        }
    };
}

void openai_model_lists() {
    for (const auto protocol : {TranslationProtocol::ChatCompletions, TranslationProtocol::Responses}) {
        const auto path = protocol == TranslationProtocol::ChatCompletions ? L"/gw/v2/chat/completions/?branch=one" : L"/gw/v2/responses";
        const auto list_path = protocol == TranslationProtocol::ChatCompletions ? "/gw/v2/models?branch=one" : "/gw/v2/models";
        LoopbackHttp server({model_page(list_path, "Authorization: Bearer draft-key",
            R"({"data":[{"id":"z"},{"id":"a/text"},{"id":"a/text"},{"id":"x\u0000y"},{"id":"x y"},null]})")});
        const TranslationProfile profile{false, server.origin() + path, {}, protocol};
        const auto catalog = fetch_translation_models(profile, L"draft-key", {});
        check(server.request_received() && catalog.result.status == ServiceStatus::Complete &&
              catalog.models == std::vector<std::wstring>{L"a/text", L"z"},
              "Discover distinct OpenAI models with a draft key and no model or enabled profile");
    }
}

void anthropic_model_lists() {
    LoopbackHttp server({
        model_page("/prefix/v1/models", "x-api-key: draft-key", R"({"data":[{"id":"claude-a"}],"has_more":true,"last_id":"claude+a"})",
                   "anthropic-version: 2023-06-01"),
        model_page("/prefix/v1/models?after_id=claude%2Ba", "x-api-key: draft-key",
                   R"({"data":[{"id":"claude-a"},{"id":"claude-b"}],"has_more":false,"last_id":"claude-b"})",
                   "anthropic-version: 2023-06-01"),
    });
    const TranslationProfile profile{false, server.origin() + L"/prefix/v1/messages", {}, TranslationProtocol::Anthropic};
    const auto catalog = fetch_translation_models(profile, L"draft-key", {});
    check(server.request_count() == 2 && catalog.result.status == ServiceStatus::Complete &&
          catalog.models == std::vector<std::wstring>{L"claude-a", L"claude-b"},
          "Anthropic discovery reuses auth and follows the encoded cursor without duplicates");
}

void gemini_model_lists() {
    LoopbackHttp server({
        model_page("/proxy/v1beta/models", "x-goog-api-key: draft-key",
                   R"({"models":[{"name":"models/model-b","supportedGenerationMethods":["generateContent"]},{"name":"models/embedding","supportedGenerationMethods":["embedContent"]}],"nextPageToken":"a&b="})"),
        model_page("/proxy/v1beta/models?pageToken=a%26b%3D", "x-goog-api-key: draft-key",
                   R"({"models":[{"name":"models/model-a"},{"name":"models/model-b"},{"name":"models/model?bad"}]})"),
    });
    const TranslationProfile profile{false, server.origin() + L"/proxy/models/", {}, TranslationProtocol::Gemini};
    const auto catalog = fetch_translation_models(profile, L"draft-key", {});
    check(server.request_count() == 2 && catalog.result.status == ServiceStatus::Complete &&
          catalog.models == std::vector<std::wstring>{L"model-a", L"model-b"},
          "Gemini discovery keeps the gateway prefix, encodes the cursor and filters incompatible models");
}

void model_list_errors() {
    LoopbackHttp empty({model_page("/v1/models", "Authorization: Bearer draft-key", R"({"data":[]})")});
    const TranslationProfile profile{false, empty.origin(), {}};
    check(fetch_translation_models(profile, L"draft-key\r\nX-Invalid: true", {}).result.status == ServiceStatus::InvalidProfile &&
          !empty.request_received(), "Reject invalid authentication header content before connecting");
    check(fetch_translation_models(profile, L"draft-key", {}).result.status == ServiceStatus::InvalidResponse && empty.request_received(),
          "An empty catalog leaves manual model entry available");
    LoopbackHttp redirect([](SOCKET socket) {
        write_all(socket, "HTTP/1.1 302 Found\r\nLocation: http://localhost:1/models\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    }, [](std::string_view request) { return request.starts_with("GET /v1/models HTTP/"); });
    auto invalid = profile;
    invalid.endpoint = redirect.origin();
    const auto blocked = fetch_translation_models(invalid, L"draft-key", {});
    check(blocked.result.status == ServiceStatus::HttpError && blocked.result.http_status == 302 && blocked.models.empty(),
          "Do not send model discovery credentials to a redirect destination");
    std::stop_source canceled;
    canceled.request_stop();
    check(fetch_translation_models(invalid, L"draft-key", canceled.get_token()).result.status == ServiceStatus::Canceled,
          "A canceled discovery skips subsequent work");
}
} // namespace

void model_list_tests() {
    openai_model_lists();
    anthropic_model_lists();
    gemini_model_lists();
    model_list_errors();
}
