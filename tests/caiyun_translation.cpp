#include "loopback_http.hpp"

#include "win/translation_credentials.hpp"

#include <objbase.h>

#include <array>
#include <chrono>

using namespace wsnip::win;
using namespace wsnip::tests;
using namespace std::chrono_literals;

namespace {
constexpr std::string_view reply_headers = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n";
constexpr auto route = L"/v1/translator";
constexpr auto token = L"wsnip-fixture-caiyun";
constexpr auto auto_body = R"json({"trans_type":"auto2en","detect":true,"media":"text","source":["你好"]})json";

struct ScopedProfile {
    TranslationProfile value{true, {}, {}, TranslationProtocol::Caiyun};
    explicit ScopedProfile(std::wstring endpoint = {}) {
        value.endpoint = std::move(endpoint);
        check(SUCCEEDED(CoCreateGuid(&value.credential_scope)), "Create an isolated Caiyun credential scope");
        check(save_translation_key(value, token), "Save the Caiyun test token");
    }
    ~ScopedProfile() { clear_translation_key(value); }
};

LoopbackHttp::CheckRequest matches(std::string body) {
    return [body = std::move(body)](std::string_view request) {
        const auto boundary = request.find("\r\n\r\n");
        if (!request.starts_with("POST /v1/translator HTTP/") || boundary == request.npos ||
            request.substr(boundary + 4) != body) return false;
        const auto headers = request.substr(0, boundary + 2);
        return headers.find("\r\nX-Authorization: token wsnip-fixture-caiyun\r\n") != headers.npos &&
            headers.find("\r\nAuthorization:") == headers.npos && headers.find("\r\nContent-Type: application/json") != headers.npos;
    };
}

LoopbackHttp::Handler reply(std::string body) {
    return [body = std::move(body)](SOCKET client) {
        write_all(client, reply_headers);
        write_all(client, body);
    };
}

void credential_scope() {
    const ScopedProfile official;
    auto explicit_endpoint = official.value;
    explicit_endpoint.endpoint = caiyun_translation_endpoint;
    TranslationSecret stored;
    load_translation_key(explicit_endpoint, stored);
    check(valid_translation_profile(official.value) && stored.value == token,
          "An empty Caiyun endpoint uses the official URL and its scoped token");

    auto changed = official.value;
    changed.endpoint = L"https://example.invalid/v1/translator";
    TranslationSecret different_endpoint, different_protocol, different_profile;
    load_translation_key(changed, different_endpoint);
    changed = explicit_endpoint;
    changed.protocol = TranslationProtocol::DeepL;
    load_translation_key(changed, different_protocol);
    changed = explicit_endpoint;
    check(SUCCEEDED(CoCreateGuid(&changed.credential_scope)), "Create a second Caiyun credential scope");
    load_translation_key(changed, different_profile);
    check(different_endpoint.value.empty() && different_protocol.value.empty() && different_profile.value.empty(),
          "A different endpoint, protocol or profile must not inherit a Caiyun token");
}

void text_and_blocks() {
    constexpr auto explicit_body = R"json({"trans_type":"en2zh-Hant","detect":false,"media":"text","source":["One \"line\"\u000aTwo 🐕"]})json";
    constexpr auto block_body = R"json({"trans_type":"auto2en","detect":true,"media":"text","source":["你好","谢谢"]})json";
    LoopbackHttp server(std::vector<LoopbackHttp::Exchange>{
        {reply(R"({"rc":0,"target":["第一行\n第二行 🐕"]})"), matches(explicit_body)},
        {reply(R"({"rc":0,"target":["Hello","Thank you"]})"), matches(block_body)},
    });
    const ScopedProfile service(server.origin() + route);
    std::vector<std::wstring> updates;
    const auto translated = translate_text(service.value, L"One \"line\"\nTwo 🐕", L"English", L"Traditional Chinese", {},
        [&](std::wstring_view text) { updates.emplace_back(text); });
    check(translated.status == TranslateStatus::Complete && updates == std::vector<std::wstring>{L"第一行\n第二行 🐕"},
          "Caiyun sends explicit language codes and decodes the complete result once");

    const std::array<std::wstring, 2> blocks{L"你好", L"谢谢"};
    const auto batch = translate_blocks(service.value, blocks, L"English", {});
    server.join();
    check(server.request_count() == 2 && batch.result.status == TranslateStatus::Complete &&
          batch.blocks == std::vector<std::wstring>{L"Hello", L"Thank you"},
          "Caiyun detects the source and keeps screenshot translations in input order");
}

void rejects_incomplete_results() {
    for (const auto response : {R"({"target":[]})", R"({"target":["ok","extra"]})", R"({"target":[123]})",
                                R"({"target":["   "]})", R"({"target":["a\u0000b"]})", R"({"rc":4,"target":["ignored"]})",
                                R"({"message":"service error"})", R"({"target":[)"}) {
        LoopbackHttp server(reply(response), matches(auto_body));
        const ScopedProfile service(server.origin() + route);
        bool emitted = false;
        const auto result = translate_text(service.value, L"你好", {}, L"English", {}, [&](std::wstring_view) { emitted = true; });
        server.join();
        check(server.request_received() && result.status == TranslateStatus::InvalidResponse && !emitted,
              "Caiyun must not emit incomplete or invalid translations");
    }
}

void gates_and_cancellation() {
    LoopbackHttp idle(reply("{}"), {});
    const ScopedProfile service(idle.origin() + route);
    auto disabled = service.value;
    disabled.enabled = false;
    auto missing_key = service.value;
    missing_key.endpoint += L"/other";
    const auto ignore = [](std::wstring_view) {};
    check(translate_text(disabled, L"你好", {}, L"English", {}, ignore).status == TranslateStatus::Disabled &&
          translate_text(missing_key, L"你好", {}, L"English", {}, ignore).status == TranslateStatus::InvalidProfile &&
          translate_text(service.value, L"你好", {}, L"English", {}, ignore, TextTask::Polish).status == TranslateStatus::InvalidProfile &&
          translate_text(service.value, L"你好", {}, L"French", {}, ignore).status == TranslateStatus::UnsupportedLanguage &&
          translate_text(service.value, L"Hello", L"English", L"Japanese", {}, ignore).status == TranslateStatus::UnsupportedLanguage &&
          translate_text(service.value, L"مرحبا", L"Arabic", L"Simplified Chinese", {}, ignore).status == TranslateStatus::UnsupportedLanguage &&
          translate_text(service.value, L"hello", L"English", L"Classical Chinese", {}, ignore).status == TranslateStatus::UnsupportedLanguage &&
          !idle.request_received(), "Caiyun checks opt-in, credentials, task type and supported languages before sending text");

    LoopbackHttp denied([](SOCKET client) { write_all(client, "HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\n\r\n"); }, matches(auto_body));
    const ScopedProfile rejected(denied.origin() + route);
    const auto result = translate_text(rejected.value, L"你好", {}, L"English", {}, ignore);
    denied.join();
    check(denied.request_received() && result.status == TranslateStatus::HttpError && result.http_status == 401,
          "Caiyun surfaces an authentication failure without attempting a new request");

    LoopbackHttp pending([](SOCKET client) {
        write_all(client, reply_headers);
        write_all(client, R"({"target":[)");
        std::this_thread::sleep_for(400ms);
    }, matches(auto_body));
    const ScopedProfile canceled(pending.origin() + route);
    std::stop_source cancel;
    std::jthread canceller([&](std::stop_token stop) {
        const auto deadline = std::chrono::steady_clock::now() + 1500ms;
        while (!stop.stop_requested() && !pending.request_received() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(5ms);
        cancel.request_stop();
    });
    bool emitted = false;
    const auto stopped = translate_text(canceled.value, L"你好", {}, L"English", cancel.get_token(),
        [&](std::wstring_view) { emitted = true; });
    pending.join();
    check(pending.request_received() && stopped.status == TranslateStatus::Canceled && !emitted,
          "Cancel the pending Caiyun response without displaying its partial body");
}
} // namespace

void caiyun_translation_tests() {
    credential_scope();
    text_and_blocks();
    rejects_incomplete_results();
    gates_and_cancellation();
}
