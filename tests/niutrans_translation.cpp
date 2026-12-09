#include "loopback_http.hpp"

#include "win/translation_credentials.hpp"

#include <objbase.h>
#include <array>

using namespace wsnip::win;
using namespace wsnip::tests;

namespace {
constexpr auto path = L"/NiuTransServer/translationArray";
constexpr auto api_key = L"fixture-niu\\\"key";
constexpr auto explicit_body = R"json({"from":"en","to":"cht","src_text":["Hello \"friend\"!"],"apikey":"fixture-niu\\\"key"})json";
constexpr auto auto_body = R"json({"from":"auto","to":"en","src_text":["你好","谢谢"],"apikey":"fixture-niu\\\"key"})json";

struct Credential {
    TranslationProfile profile{true, {}, {}, TranslationProtocol::NiuTrans};
    explicit Credential(std::wstring url = {}) {
        profile.endpoint = std::move(url);
        check(SUCCEEDED(CoCreateGuid(&profile.credential_scope)), "Create an isolated NiuTrans credential scope");
        check(save_translation_key(profile, api_key), "Save the NiuTrans fixture key");
    }
    ~Credential() { clear_translation_key(profile); }
};

LoopbackHttp::Exchange exchange(std::string body, std::string json) {
    return {
        [json = std::move(json)](SOCKET client) {
            write_all(client, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n");
            write_all(client, json);
        },
        [body = std::move(body)](std::string_view request) {
            const auto boundary = request.find("\r\n\r\n");
            if (!request.starts_with("POST /NiuTransServer/translationArray HTTP/") || boundary == request.npos ||
                request.substr(boundary + 4) != body) return false;
            const auto headers = request.substr(0, boundary + 2);
            return headers.find("\r\nContent-Type: application/json") != headers.npos &&
                headers.find("Authorization:") == headers.npos && headers.find("fixture-niu") == headers.npos;
        },
    };
}

void default_credentials() {
    const Credential official;
    auto equivalent = official.profile;
    equivalent.endpoint = niutrans_translation_endpoint;
    TranslationSecret matching, changed_endpoint, changed_protocol, changed_service;
    load_translation_key(equivalent, matching);
    auto changed = equivalent;
    changed.endpoint += L"/other";
    load_translation_key(changed, changed_endpoint);
    changed = equivalent;
    changed.protocol = TranslationProtocol::Caiyun;
    load_translation_key(changed, changed_protocol);
    changed = equivalent;
    check(SUCCEEDED(CoCreateGuid(&changed.credential_scope)), "Isolate a second NiuTrans profile");
    load_translation_key(changed, changed_service);
    check(valid_translation_profile(official.profile) && matching.value == api_key && changed_endpoint.value.empty() &&
        changed_protocol.value.empty() && changed_service.value.empty(), "NiuTrans binds its key to the resolved endpoint, protocol and service");
}

void text_and_blocks() {
    LoopbackHttp server(std::vector<LoopbackHttp::Exchange>{
        exchange(explicit_body, R"({"result_code":"200","tgt_list":[{"from":"en","to":"cht","tgt_text":"你好，朋友！"}]})"),
        exchange(auto_body, R"({"result_code":"200","tgt_list":[{"from":"zh","to":"en","tgt_text":"Hello"},{"from":"zh","to":"en","tgt_text":"Thanks"}]})"),
    });
    const Credential scope(server.origin() + path);
    std::wstring result;
    const auto single = translate_text(scope.profile, L"Hello \"friend\"!", L"English", L"Traditional Chinese", {},
        [&](std::wstring_view value) { result.append(value); });
    check(single.status == TranslateStatus::Complete && result == L"你好，朋友！", "NiuTrans supports the cht code and JSON-escaped credentials");

    const std::array<std::wstring, 2> blocks{L"你好", L"谢谢"};
    const auto batch = translate_blocks(scope.profile, blocks, L"English", {});
    server.join();
    check(server.request_count() == 2 && batch.result.status == TranslateStatus::Complete &&
          batch.blocks == std::vector<std::wstring>{L"Hello", L"Thanks"}, "NiuTrans preserves the order of auto-detected screenshot blocks");
}

void rejects_partial_and_unauthorized() {
    const std::array<std::wstring, 2> blocks{L"你好", L"谢谢"};
    for (const auto json : {R"({"result_code":"500","tgt_list":[{"to":"en","tgt_text":"Hello"},{"error_code":"10000"}]})",
                            R"({"result_code":"200","tgt_list":[{"to":"en","tgt_text":"Hello"}]})",
                            R"({"result_code":"200","tgt_list":[{"to":"en","tgt_text":"Hello"},{"to":"ja","tgt_text":"Wrong"}]})",
                            R"({"result_code":"200","tgt_list":[{"to":"en","tgt_text":"Hello"},{"to":"en","tgt_text":"Unexpected","error_code":"10000"}]})",
                            R"({"error_code":"13001","apikey":"echoed credential"})"}) {
        LoopbackHttp server(std::vector{exchange(auto_body, json)});
        const Credential scope(server.origin() + path);
        const auto result = translate_blocks(scope.profile, blocks, L"English", {});
        server.join();
        check(server.request_received() && result.result.status == TranslateStatus::InvalidResponse && result.blocks.empty(),
              "NiuTrans rejects partial batches, mismatched targets and authentication errors");
    }
    LoopbackHttp idle([](SOCKET) {}, {});
    const Credential scope(idle.origin() + path);
    auto no_key = scope.profile;
    no_key.endpoint += L"/other";
    auto disabled = scope.profile;
    disabled.enabled = false;
    check(translate_blocks(no_key, blocks, L"English", {}).result.status == TranslateStatus::InvalidProfile &&
          translate_blocks(disabled, blocks, L"English", {}).result.status == TranslateStatus::Disabled &&
          !idle.request_received(), "NiuTrans never sends data without the enabled profile's own key");
}
} // namespace

void niutrans_translation_tests() {
    default_credentials();
    text_and_blocks();
    rejects_partial_and_unauthorized();
}
