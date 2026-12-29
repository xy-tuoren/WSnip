#include "loopback_http.hpp"

#include "win/formula_service.hpp"
#include "win/screenshot_translation.hpp"
#include "win/service_json.hpp"
#include "win/translation_credentials.hpp"
#include "win/translation_history.hpp"
#include "win/translation_model_cache.hpp"
#include "win/translation_profiles.hpp"
#include "win/vision_service.hpp"

#include <wincrypt.h>

#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>

using namespace wsnip::win;
using namespace std::chrono_literals;

void signed_translation_tests();
void caiyun_translation_tests();
void niutrans_translation_tests();
void webhook_translation_tests();
void web_translation_tests();
void model_list_tests();

namespace {
using wsnip::tests::LoopbackHttp;
using wsnip::tests::check;
using wsnip::tests::write_all;
constexpr auto chat_input = R"json("role":"user","content":"one \"two\"\u000d\u000a三")json";
constexpr auto responses_input = R"json("input":"one \"two\"\u000d\u000a三")json";
constexpr auto gemini_input = R"json("contents":[{"role":"user","parts":[{"text":"one \"two\"\u000d\u000a三"}]}])json";

bool carries_png(std::string_view request, std::string_view prefix, wsnip::Point size) {
    const auto field = request.find(prefix);
    if (field == request.npos) return false;
    auto payload = request.substr(field + prefix.size());
    const auto quote = payload.find('"');
    if (quote == payload.npos || quote < 32) return false;
    // The PNG signature and IHDR, decoded from the first 32 Base64 characters.
    std::array<BYTE, 24> header{};
    DWORD length = static_cast<DWORD>(header.size());
    if (!CryptStringToBinaryA(payload.data(), 32, CRYPT_STRING_BASE64, header.data(), &length, nullptr, nullptr) ||
        length != header.size()) return false;
    const std::array<BYTE, 16> signature{0x89, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
    const auto dimension = [&](size_t at) {
        uint32_t value = 0;
        for (size_t i = at; i < at + 4; ++i) value = (value << 8) | header[i];
        return value;
    };
    return std::equal(signature.begin(), signature.end(), header.begin()) &&
        dimension(16) == static_cast<uint32_t>(size.x) && dimension(20) == static_cast<uint32_t>(size.y);
}

class Server {
public:
    using Handler = LoopbackHttp::Handler;
    using CheckRequest = LoopbackHttp::CheckRequest;
    explicit Server(Handler handler, std::string expected = chat_input,
                    TranslationProtocol protocol = TranslationProtocol::ChatCompletions,
                    std::string expected_prompt = {}, wsnip::Point png_size = {}, CheckRequest verify = {})
        : protocol_(protocol), server_(std::move(handler), make_check(protocol, std::move(expected),
            std::move(expected_prompt), png_size, std::move(verify))) {}

    TranslationProfile profile() const {
        const bool gemini = protocol_ == TranslationProtocol::Gemini;
        const auto http_path = request_path(protocol_, false);
        const auto path = gemini ? L"/proxy/v1/models/" : std::wstring(http_path.begin(), http_path.end());
        return {true, server_.origin() + path, gemini ? L"models/mock-model" : L"mock-model", protocol_};
    }
    bool request_received() const { return server_.request_received(); }
    void join() { server_.join(); }

private:
    static std::string_view request_path(TranslationProtocol protocol, bool image) {
        constexpr std::array paths{"/v1/chat/completions", "/v1/responses", "/v1/messages",
                                   "/proxy/v1/models/mock-model:streamGenerateContent?alt=sse", "/v2/translate", "/translate"};
        static_assert(paths.size() == static_cast<size_t>(TranslationProtocol::Offline));
        return image && protocol == TranslationProtocol::Gemini ? "/proxy/v1/models/mock-model:generateContent" :
            paths[static_cast<size_t>(protocol)];
    }

    static CheckRequest make_check(TranslationProtocol protocol, std::string expected, std::string prompt,
                                   wsnip::Point png_size, CheckRequest custom) {
        if (custom) return custom;
        return [protocol, expected = std::move(expected), prompt = std::move(prompt), png_size](std::string_view request) {
            const bool image = png_size.x > 0;
            const bool gemini = protocol == TranslationProtocol::Gemini;
            const auto path = request_path(protocol, image);
            if (!request.starts_with("POST " + std::string(path) + " HTTP/") ||
                (!gemini && request.find(image ? "\"stream\":false" : "\"stream\":true") == request.npos) ||
                request.find(expected) == request.npos || request.find(prompt) == request.npos) return false;
            if (image && !carries_png(request, expected, png_size)) return false;
            if (protocol == TranslationProtocol::Responses &&
                (request.find("\"store\":false") == request.npos || request.find("\"instructions\":") == request.npos)) return false;
            if (protocol == TranslationProtocol::Anthropic &&
                (request.find("\r\nanthropic-version: 2023-06-01\r\n") == request.npos ||
                 request.find("\"max_tokens\":8192") == request.npos || request.find("\"system\":") == request.npos)) return false;
            if (gemini && (request.find("\"systemInstruction\":{\"parts\":[{\"text\":") == request.npos ||
                           request.find("\r\nAuthorization:") != request.npos)) return false;
            return true;
        };
    }

    TranslationProtocol protocol_;
    LoopbackHttp server_;
};

const auto input = L"one \"two\"\r\n三";
const auto sse_headers = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream; charset=utf-8\r\nConnection: close\r\n\r\n";

void streamed_response() {
    std::atomic<bool> first_update{false}, streamed_before_end{false};
    Server server([&](SOCKET client) {
        write_all(client, sse_headers);
        write_all(client, ": comment\r\n\r\ndata: {\"choices\":[{\"delta\":{\"content\":\"一");
        std::this_thread::sleep_for(15ms);
        write_all(client, "\"},\"finish_reason\":null}]}\r\n\r\n");
        for (int i = 0; i < 100 && !first_update; ++i) std::this_thread::sleep_for(10ms);
        streamed_before_end = first_update.load();
        write_all(client, "data: {\"choices\":[{\"delta\":{\"content\":\"\\n二\"}}]}\n\n");
        write_all(client, "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n");
    });
    std::wstring result;
    int updates = 0;
    const auto status = translate_text(server.profile(), input, {}, L"Simplified Chinese", {}, [&](std::wstring_view text) {
        ++updates;
        result.append(text);
        first_update = true;
    });
    server.join();
    check(server.request_received(), "The loopback server didn't receive the expected JSON request");
    check(status.status == TranslateStatus::Complete && result == L"一\n二" && updates == 2 && streamed_before_end,
        "Fragmented SSE must produce two ordered text updates before the connection closes");
}

void truncated_response() {
    Server server([](SOCKET client) {
        write_all(client, sse_headers);
        write_all(client, "data: {\"choices\":[{\"delta\":{\"content\":\"incomplete\"}}]}\n\n");
    });
    const auto status = translate_text(server.profile(), input, {}, L"English", {}, [](std::wstring_view) {});
    check(status.status == TranslateStatus::InvalidResponse, "A truncated stream must not be marked complete");
}

void ordinary_response() {
    Server server([](SOCKET client) {
        write_all(client, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n");
        write_all(client, "{\"choices\":[{\"message\":{\"content\":\"localized\"},\"finish_reason\":\"stop\"}]}");
    });
    std::wstring result;
    const auto status = translate_text(server.profile(), input, {}, L"English", {}, [&](std::wstring_view text) { result.append(text); });
    check(status.status == TranslateStatus::Complete && result == L"localized", "A non-streaming compatible service must still yield text");
}

void custom_target_fallback() {
    LoopbackHttp model([](SOCKET socket) {
        write_all(socket, "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    }, [](std::string_view request) { return request.find("into Academic English.") != request.npos; });
    LoopbackHttp webhook([](SOCKET socket) {
        write_all(socket, "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nConnection: close\r\n\r\nok");
    }, [](std::string_view request) {
        return request.ends_with(R"({"text":"note","source_lang":"auto","target_lang":"en"})") && request.find("Academic") == request.npos;
    });
    const NamedTranslationProfile primary{L"Model", {true, model.origin() + L"/v1/chat/completions", L"fixture"}};
    const NamedTranslationProfile backup{L"Webhook", {true, webhook.origin(), {}, TranslationProtocol::Webhook}};
    TranslationUpdateBatch result;
    run_translation_requests(std::span{&primary, 1}, L"note", {}, L"English", TextTask::Translate, {},
        [&](size_t, TranslationRequestEvent event) { result.receive(event, false); }, &backup, L"Academic English");
    check(model.request_received(), "The primary model receives the complete style");
    check(webhook.request_received(), "The fallback webhook only receives the inferred language code");
    check(result.result && result.result->status == TranslateStatus::Complete && result.text == L"ok" && result.backup_name == L"Webhook",
          "Show the code-based fallback result after a styled model request fails");
}

void backup_translation() {
    const auto complete = [](SOCKET client) {
        write_all(client, sse_headers);
        write_all(client, "data: {\"choices\":[{\"delta\":{\"content\":\"completed\"}}]}\n\ndata: [DONE]\n\n");
    };
    const auto partial = [](SOCKET client) {
        write_all(client, sse_headers);
        write_all(client, "data: {\"choices\":[{\"delta\":{\"content\":\"discard me\"}}]}\n\n");
    };
    const auto failure = [](SOCKET client) {
        write_all(client, "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    };
    const auto translate = [](std::span<const NamedTranslationProfile> services, const NamedTranslationProfile& backup,
                              std::stop_source* cancel = nullptr) {
        std::array<TranslationUpdateBatch, 2> updates;
        std::mutex mutex;
        run_translation_requests(services, input, L"English", L"French", TextTask::Translate,
            cancel ? cancel->get_token() : std::stop_token{}, [&](size_t index, TranslationRequestEvent event) {
                std::scoped_lock lock(mutex);
                updates[index].receive(event, false);
                if (cancel && !event.text.empty()) cancel->request_stop();
            }, &backup);
        return updates;
    };
    {
        Server first(complete), second(complete);
        const NamedTranslationProfile primary{L"Primary", first.profile()}, backup{L"Backup", second.profile()};
        const auto result = translate(std::span{&primary, 1}, backup).front();
        check(result.result && result.result->status == TranslateStatus::Complete && result.text == L"completed" &&
              result.backup_name.empty() && !result.reset && !second.request_received(), "Only contact the primary on success");
    }
    {
        Server first(partial), second(complete);
        const NamedTranslationProfile primary{L"Primary", first.profile()};
        NamedTranslationProfile backup{L"Backup", second.profile()};
        backup.connection.credential_scope.Data1 = 7;
        const auto result = translate(std::span{&primary, 1}, backup).front();
        check(first.request_received() && second.request_received() && result.result && result.result->status == TranslateStatus::Complete &&
              result.reset && result.text == L"completed" && result.backup_name == L"Backup" && result.backup_id.Data1 == 7,
              "Discard a truncated primary stream and attribute the complete result to the backup");
    }
    {
        Server first(failure), second(partial);
        const NamedTranslationProfile primary{L"Primary", first.profile()}, backup{L"Backup", second.profile()};
        const auto result = translate(std::span{&primary, 1}, backup).front();
        check(second.request_received() && result.result && result.result->status == TranslateStatus::HttpError &&
              result.result->http_status == 503 && result.text.empty() && result.backup_name.empty(),
              "Keep the primary error and clear partial backup output if both services fail");
    }
    {
        Server first(partial), second(complete);
        const NamedTranslationProfile primary{L"Primary", first.profile()}, backup{L"Backup", second.profile()};
        std::stop_source cancel;
        const auto result = translate(std::span{&primary, 1}, backup, &cancel).front();
        check(result.result && result.result->status == TranslateStatus::Canceled && !second.request_received(),
              "Canceling a primary stream stops routing");
    }
    {
        Server first(failure), second(partial);
        const NamedTranslationProfile primary{L"Primary", first.profile()}, backup{L"Backup", second.profile()};
        std::stop_source cancel;
        const auto result = translate(std::span{&primary, 1}, backup, &cancel).front();
        check(second.request_received() && result.result && result.result->status == TranslateStatus::Canceled &&
              result.text.empty() && result.backup_name.empty(), "Canceling the backup discards its partial output");
    }
    {
        Server first(failure), second(complete), unused(complete);
        const std::array services{NamedTranslationProfile{L"Primary", first.profile()}, NamedTranslationProfile{L"Second", second.profile()}};
        const NamedTranslationProfile backup{L"Backup", unused.profile()};
        const auto results = translate(services, backup);
        check(results[0].result && results[0].result->http_status == 503 && results[1].result &&
              results[1].result->status == TranslateStatus::Complete && !unused.request_received(),
              "Compare services independently even when a backup is configured");
    }
}

void other_protocol_streams() {
    Server responses([](SOCKET client) {
        write_all(client, sse_headers);
        write_all(client, "event: response.output_text.delta\r\ndata: {\"type\":\"response.output_text.delta\",\"delta\":\"第一\"}\r\n\r\n");
        write_all(client, "data: {\"type\":\"response.reasoning_text.delta\",\"delta\":\"internal\"}\n\n");
        write_all(client, "data: {\"type\":\"response.output_text.delta\",\"delta\":\"行。\"}\n\n");
        write_all(client, "data: {\"type\":\"response.output_text.done\",\"text\":\"第一行。\"}\n\n");
        write_all(client, "data: {\"type\":\"response.completed\",\"response\":{\"status\":\"completed\"}}\n\n");
    }, responses_input, TranslationProtocol::Responses);
    Server anthropic([](SOCKET client) {
        write_all(client, sse_headers);
        write_all(client, "data: {\"type\":\"content_block_delta\",\"delta\":{\"type\":\"thinking_delta\",\"thinking\":\"internal\"}}\n\n");
        write_all(client, "data: {\"type\":\"content_block_start\",\"content_block\":{\"type\":\"text\",\"text\":\"第一\"}}\n\n");
        write_all(client, "data: {\"type\":\"content_block_delta\",\"delta\":{\"type\":\"text_delta\",\"text\":\"行。\"}}\n\n");
        write_all(client, "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"}}\n\n");
        write_all(client, "event: message_stop\ndata: {\"type\":\"message_stop\"}\n\n");
    }, chat_input, TranslationProtocol::Anthropic);
    for (const auto* server : {&responses, &anthropic}) {
        std::wstring text;
        const auto result = translate_text(server->profile(), input, {}, L"Chinese", {}, [&](std::wstring_view part) { text += part; });
        check(server->request_received() && result.status == TranslateStatus::Complete && text == L"第一行。",
              "Each protocol must stream assistant text exactly once without thinking events");
    }
}

void other_protocol_json() {
    constexpr auto json_headers = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n";
    Server responses([](SOCKET client) {
        write_all(client, json_headers);
        write_all(client, R"json({"status":"completed","output":[{"type":"reasoning"},{"type":"message","role":"assistant","content":[{"type":"output_text","text":"{\"1\":\"second\",\"0\":\"first\"}"}]}]})json");
    }, R"json("input":"{\"0\":\"one\",\"1\":\"two\"}")json", TranslationProtocol::Responses);
    const std::vector<std::wstring> blocks{L"one", L"two"};
    const auto result = translate_blocks(responses.profile(), blocks, L"English", {});
    check(result.result.status == TranslateStatus::Complete && result.blocks == std::vector<std::wstring>{L"first", L"second"},
          "Responses JSON must map translations back to the original screenshot blocks");

    Server anthropic([](SOCKET client) {
        write_all(client, json_headers);
        write_all(client, R"json({"type":"message","stop_reason":"end_turn","content":[{"type":"thinking","thinking":"hidden"},{"type":"text","text":"译文"}]})json");
    }, chat_input, TranslationProtocol::Anthropic);
    std::wstring text;
    const auto translated = translate_text(anthropic.profile(), input, {}, L"Chinese", {}, [&](std::wstring_view part) { text += part; });
    check(translated.status == TranslateStatus::Complete && text == L"译文", "Anthropic JSON should expose only its text blocks");
}

void image_recognition() {
    constexpr auto json_headers = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n";
    constexpr auto chat_image = R"json("type":"image_url","image_url":{"url":"data:image/png;base64,)json";
    const wsnip::Image image(3200, 240, 0xff123456u);
    constexpr wsnip::Point size{2400, 180};
    struct Fixture { TranslationProtocol protocol; const char* image_field; const char* response; };
    constexpr Fixture fixtures[]{
        {TranslationProtocol::ChatCompletions, chat_image,
            R"json({"choices":[{"message":{"content":"中英\n123"},"finish_reason":"stop"}]})json"},
        {TranslationProtocol::Responses, R"json("type":"input_image","detail":"auto","image_url":"data:image/png;base64,)json",
            R"json({"status":"completed","output":[{"type":"message","role":"assistant","content":[{"type":"output_text","text":"中英\n123"}]}]})json"},
        {TranslationProtocol::Anthropic, R"json("type":"image","source":{"type":"base64","media_type":"image/png","data":")json",
            R"json({"type":"message","stop_reason":"end_turn","content":[{"type":"thinking","thinking":"hidden"},{"type":"text","text":"中英\n123"}]})json"},
        {TranslationProtocol::Gemini, R"json("inlineData":{"mimeType":"image/png","data":")json",
            R"json({"candidates":[{"finishReason":"STOP","content":{"parts":[{"text":"hidden","thought":true},{"text":"中英\n123"}]}}]})json"},
    };
    for (const auto& fixture : fixtures) {
        Server server([&](SOCKET client) {
            write_all(client, json_headers);
            write_all(client, fixture.response);
        }, fixture.image_field, fixture.protocol, "Transcribe the visible text", size);
        auto profile = server.profile();
        profile.enabled = false;
        check(recognize_with_model(profile, image, OcrMode::Text, {}).request.status == TranslateStatus::Disabled &&
              !server.request_received(), "A disabled profile cannot send pictures");
        const auto result = recognize_with_model(server.profile(), image, OcrMode::Text, {});
        check(server.request_received() && result.request.status == TranslateStatus::Complete && result.text == L"中英\r\n123",
              "All four model protocols must send a correctly resized PNG and return normalized transcription");
    }

    Server formula([](SOCKET client) {
        write_all(client, json_headers);
        write_all(client, R"json({"choices":[{"message":{"content":"```latex\n$$\n\\begin{pmatrix}1&2\\\\3&4\\end{pmatrix}\n$$\n```"},"finish_reason":"stop"}]})json");
    }, chat_image, TranslationProtocol::ChatCompletions, "Transcribe the visible mathematical notation", size);
    const auto latex = recognize_with_model(formula.profile(), image, OcrMode::Formula, {});
    check(formula.request_received() && latex.request.status == TranslateStatus::Complete &&
          latex.text == LR"(\begin{pmatrix}1&2\\3&4\end{pmatrix})", "Model formula output is unwrapped without changing its LaTeX");

    Server redirected([](SOCKET client) {
        write_all(client, "HTTP/1.1 307 Temporary Redirect\r\nLocation: https://example.invalid/\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    }, chat_image, TranslationProtocol::ChatCompletions, {}, size);
    const auto failure = recognize_with_model(redirected.profile(), image, OcrMode::Text, {});
    check(failure.request.status == TranslateStatus::HttpError && failure.request.http_status == 307 && failure.text.empty(),
          "The image must not be forwarded to a redirect destination");

    Server waiting([](SOCKET client) {
        write_all(client, json_headers);
        char unused{};
        recv(client, &unused, 1, 0);
    }, chat_image, TranslationProtocol::ChatCompletions, {}, size);
    std::stop_source stop;
    const std::jthread cancel([&] {
        for (int i = 0; i < 200 && !waiting.request_received(); ++i) std::this_thread::sleep_for(5ms);
        stop.request_stop();
    });
    const auto stopped = recognize_with_model(waiting.profile(), image, OcrMode::Text, stop.get_token());
    check(waiting.request_received() && stopped.request.status == TranslateStatus::Canceled && stopped.text.empty(),
          "Cancel an image request with an outstanding response");
}

void formula_services() {
    constexpr auto headers = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n";
    constexpr auto chat = TranslationProtocol::ChatCompletions;
    constexpr auto simpletex = FormulaService::SimpleTex;
    constexpr auto mathpix = FormulaService::Mathpix;
    const wsnip::Image image(56, 35, 0xff416d92u);
    const auto header = [](std::string_view request, std::string_view name) -> std::string_view {
        const auto start = request.find(name);
        const auto boundary = request.find("\r\n\r\n");
        if (start == request.npos || start >= boundary) return {};
        const auto field = request.substr(start + name.size());
        return field.substr(0, field.find("\r\n"));
    };
    const auto simpletex_file = [&](std::string_view request) {
        const auto boundary = header(request, "\r\nContent-Type: multipart/form-data; boundary=");
        return request.starts_with("POST /api/latex_ocr HTTP/") && !boundary.empty() &&
            request.find("\r\n\r\n--" + std::string(boundary) + "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"formula.png\"") != request.npos &&
            request.find("Content-Type: image/png\r\n\r\n\x89PNG\r\n\x1a\n") != request.npos &&
            request.ends_with("\r\n--" + std::string(boundary) + "--\r\n");
    };
    Server uat([](SOCKET client) {
        write_all(client, headers);
        write_all(client, R"json({"status":true,"res":{"latex":"$$\\frac{a}{b}$$"}})json");
    }, {}, chat, {}, {}, [&](std::string_view request) {
        return simpletex_file(request) && header(request, "\r\ntoken: ") == "fixture-uat";
    });
    auto endpoint = parse_service_url(uat.profile().endpoint);
    endpoint.path = L"/api/latex_ocr";
    const auto uat_result = request_formula(simpletex, endpoint, {}, L"fixture-uat", image, {});
    check(uat.request_received() && uat_result.request.status == ServiceStatus::Complete && uat_result.text == LR"(\frac{a}{b})",
          "SimpleTex UAT must upload a PNG file and unwrap the returned formula");

    Server signed_app([](SOCKET client) {
        write_all(client, headers);
        write_all(client, R"json({"status":true,"res":{"latex":"[EMPTY]"}})json");
    }, {}, chat, {}, {}, [&](std::string_view request) {
        if (!simpletex_file(request) || request.find("fixture-secret") != request.npos ||
            header(request, "\r\napp-id: ") != "fixture-app" || !header(request, "\r\ntoken: ").empty()) return false;
        const auto nonce = header(request, "\r\nrandom-str: ");
        const auto time = header(request, "\r\ntimestamp: ");
        if (nonce.size() != 16 || time.empty() || time.find_first_not_of("0123456789") != time.npos) return false;
        const auto fields = "app-id=fixture-app&random-str=" + std::string(nonce) + "&timestamp=" + std::string(time) + "&secret=fixture-secret";
        std::array<BYTE, 16> digest{};
        DWORD length = static_cast<DWORD>(digest.size());
        if (!CryptHashCertificate(0, CALG_MD5, 0, reinterpret_cast<const BYTE*>(fields.data()), static_cast<DWORD>(fields.size()),
            digest.data(), &length) || length != digest.size()) return false;
        std::string hex;
        constexpr auto digits = "0123456789abcdef";
        for (auto byte : digest) { hex += digits[byte >> 4]; hex += digits[byte & 15]; }
        return header(request, "\r\nsign: ") == hex;
    });
    endpoint = parse_service_url(signed_app.profile().endpoint);
    endpoint.path = L"/api/latex_ocr";
    const auto signed_result = request_formula(simpletex, endpoint, L"fixture-app", L"fixture-secret", image, {});
    check(signed_app.request_received() && signed_result.request.status == ServiceStatus::InvalidResponse && signed_result.text.empty(),
          "SimpleTex App authentication signs the documented fields without sending its secret and rejects the no-formula marker");

    Server math([](SOCKET client) {
        write_all(client, headers);
        write_all(client, R"json({"latex_styled":"\\[\\sqrt{x_1}\\]","text":"fallback"})json");
    }, {}, chat, {}, {}, [&](std::string_view request) {
        return request.starts_with("POST /v3/text HTTP/") &&
            header(request, "\r\napp_id: ") == "fixture-id" && header(request, "\r\napp_key: ") == "fixture-key" &&
            carries_png(request, "\"src\":\"data:image/png;base64,", {image.width(), image.height()}) &&
            request.find("\"improve_mathpix\":false") != request.npos;
    });
    endpoint = parse_service_url(math.profile().endpoint);
    endpoint.path = L"/v3/text";
    const auto invalid_key = request_formula(mathpix, endpoint, L"fixture-id", L"injected\r\nheader", image, {});
    check(invalid_key.request.status == ServiceStatus::InvalidProfile && !math.request_received(), "Reject malformed credentials before upload");
    const auto math_result = request_formula(mathpix, endpoint, L"fixture-id", L"fixture-key", image, {});
    check(math.request_received() && math_result.request.status == ServiceStatus::Complete && math_result.text == LR"(\sqrt{x_1})",
          "Mathpix posts only the intended image and reads styled LaTeX when available");
}

void gemini_stream() {
    Server server([](SOCKET client) {
        write_all(client, sse_headers);
        write_all(client, "data: {\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"private thought\",\"thought\":true},");
        write_all(client, "{\"text\":\"第一\"}]}}]}\r\n\r\n");
        write_all(client, "data: {\"candidates\":[{\"index\":0,\"content\":{\"parts\":[{\"text\":\"行\"},{\"text\":\"。\"}]},\"finishReason\":\"STOP\"},"
                          "{\"index\":1,\"content\":{\"parts\":[{\"text\":\"other candidate\"}]}}]}\r\n\r\n");
    }, gemini_input, TranslationProtocol::Gemini, "Explain the meaning, usage or logic");
    std::vector<std::wstring> parts;
    const auto result = translate_text(server.profile(), input, {}, L"Chinese", {},
        [&](std::wstring_view part) { parts.emplace_back(part); }, TextTask::Explain);
    check(server.request_received() && result.status == TranslateStatus::Complete && parts == std::vector<std::wstring>{L"第一", L"行", L"。"},
          "Gemini SSE must stream only the first candidate's visible text and recognize its STOP event");
}

void gemini_failures() {
    constexpr std::pair<const char*, TranslateStatus> cases[]{
        {R"json({"candidates":[{"content":{"parts":[{"text":"incomplete"}]}}]})json", TranslateStatus::InvalidResponse},
        {R"json({"candidates":[{"finishReason":"MAX_TOKENS"}]})json", TranslateStatus::Limit},
        {R"json({"candidates":[{"finishReason":"SAFETY"}]})json", TranslateStatus::InvalidResponse},
        {R"json({"promptFeedback":{"blockReason":"SAFETY"}})json", TranslateStatus::InvalidResponse},
    };
    for (const auto& [payload, expected] : cases) {
        Server server([&](SOCKET client) {
            write_all(client, sse_headers);
            write_all(client, std::string("data: ") + payload + "\r\n\r\n");
        }, gemini_input, TranslationProtocol::Gemini);
        const auto result = translate_text(server.profile(), input, {}, L"English", {}, [](std::wstring_view) {});
        check(server.request_received() && result.status == expected, "A truncated or blocked Gemini response must stay incomplete");
    }
}

void text_tasks() {
    struct Case {
        TextTask task;
        TranslationProtocol protocol;
        const char* source;
        const char* prompt;
        const char* response;
    };
    constexpr Case cases[]{
        {TextTask::Polish, TranslationProtocol::ChatCompletions, chat_input,
         R"json("role":"system","content":"Polish the user's text in French for clarity)json",
         R"json({"choices":[{"message":{"content":"finished"},"finish_reason":"stop"}]})json"},
        {TextTask::Correct, TranslationProtocol::Responses, responses_input,
         R"json("instructions":"Correct grammar and spelling in the user's text. Return the corrected text in the original language first. If there are notable fixes, follow with a brief bulleted summary in French.)json",
         R"json({"status":"completed","output":[{"type":"message","role":"assistant","content":[{"type":"output_text","text":"finished"}]}]})json"},
        {TextTask::Explain, TranslationProtocol::Anthropic, chat_input,
         R"json("system":"Explain the meaning, usage or logic of the user's word, phrase, sentence or code in French.)json",
         R"json({"type":"message","stop_reason":"end_turn","content":[{"type":"text","text":"finished"}]})json"},
    };
    for (const auto& item : cases) {
        Server server([&](SOCKET client) {
            write_all(client, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n");
            write_all(client, item.response);
        }, item.source, item.protocol, item.prompt);
        std::wstring output;
        const auto result = translate_text(server.profile(), input, L"English", L"French", {},
            [&](std::wstring_view piece) { output += piece; }, item.task);
        check(server.request_received() && result.status == TranslateStatus::Complete && output == L"finished",
              "A text task must send its instructions in the system field and preserve the separate user message");
    }
}

void other_protocol_failures() {
    Server responses([](SOCKET client) {
        write_all(client, sse_headers);
        write_all(client, "data: {\"type\":\"response.output_text.delta\",\"delta\":\"Partial\"}\n\n");
        write_all(client, "data: {\"type\":\"response.incomplete\",\"response\":{\"status\":\"incomplete\",\"incomplete_details\":{\"reason\":\"max_output_tokens\"}}}\n\n");
    }, responses_input, TranslationProtocol::Responses);
    check(translate_text(responses.profile(), input, {}, L"Chinese", {}, [](std::wstring_view) {}).status == TranslateStatus::Limit,
          "A token limit on Responses must leave the result incomplete");
    Server anthropic([](SOCKET client) {
        write_all(client, sse_headers);
        write_all(client, "data: {\"type\":\"content_block_delta\",\"delta\":{\"type\":\"text_delta\",\"text\":\"Partial\"}}\n\n");
        write_all(client, "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"}}\n\n");
    }, chat_input, TranslationProtocol::Anthropic);
    check(translate_text(anthropic.profile(), input, {}, L"Chinese", {}, [](std::wstring_view) {}).status == TranslateStatus::InvalidResponse,
          "An Anthropic stream needs its final message_stop event");
}

void transport_error() {
    Server server([](SOCKET client) {
        write_all(client, "HTTP/1.1 302 Found\r\nLocation: https://example.invalid/\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    });
    const auto status = translate_text(server.profile(), input, {}, L"English", {}, [](std::wstring_view) {});
    check(status.status == TranslateStatus::HttpError && status.http_status == 302, "Redirects must be reported and not followed");
}

void canceled_response() {
    for (const auto protocol : {TranslationProtocol::ChatCompletions, TranslationProtocol::Gemini}) {
        Server server([](SOCKET client) {
            write_all(client, sse_headers);
            char discard[1]{};
            recv(client, discard, sizeof(discard), 0);
        }, protocol == TranslationProtocol::Gemini ? gemini_input : chat_input, protocol);
        std::stop_source stop;
        std::jthread cancel([&] {
            for (int i = 0; i < 100 && !server.request_received(); ++i) std::this_thread::sleep_for(5ms);
            std::this_thread::sleep_for(20ms);
            stop.request_stop();
        });
        const auto status = translate_text(server.profile(), input, {}, L"English", stop.get_token(), [](std::wstring_view) {});
        check(server.request_received() && status.status == TranslateStatus::Canceled, "Stop must cancel a request with an outstanding read");
    }
}

void block_response() {
    const std::vector<std::wstring> blocks{L"one", L"two"};
    const auto user_field = R"json("role":"user","content":"{\"0\":\"one\",\"1\":\"two\"}")json";
    constexpr auto headers = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n";
    Server server([&](SOCKET client) {
        write_all(client, headers);
        write_all(client, R"json({"choices":[{"message":{"content":"{\"1\":\"second\",\"0\":\"first\"}"},"finish_reason":"stop"}]})json");
    }, user_field, TranslationProtocol::ChatCompletions, "Translate each value in the user's JSON object into English.");
    const auto result = translate_blocks(server.profile(), blocks, L"English", {});
    check(result.result.status == TranslateStatus::Complete && result.blocks == std::vector<std::wstring>{L"first", L"second"},
        "Screenshot translations must map to the corresponding bounds even when service keys are reordered");
    Server gemini([&](SOCKET client) {
        write_all(client, headers);
        write_all(client, R"json({"candidates":[{"content":{"parts":[{"text":"{\"1\":\"second\",\"0\":\"first\"}"}]},"finishReason":"STOP"}]})json");
    }, R"json("text":"{\"0\":\"one\",\"1\":\"two\"}")json", TranslationProtocol::Gemini,
       "Translate each value in the user's JSON object into English.");
    const auto native = translate_blocks(gemini.profile(), blocks, L"English", {});
    check(gemini.request_received() && native.result.status == TranslateStatus::Complete && native.blocks == result.blocks,
        "Gemini ordinary JSON must map back to the same screenshot blocks");
    Server missing([&](SOCKET client) {
        write_all(client, headers);
        write_all(client, R"json({"choices":[{"message":{"content":"{\"0\":\"first\"}"},"finish_reason":"stop"}]})json");
    }, user_field);
    check(translate_blocks(missing.profile(), blocks, L"English", {}).result.status == TranslateStatus::InvalidResponse,
        "Incomplete mapping must leave the screenshot unchanged");
    check(translate_blocks({}, blocks, L"English", {}).result.status == TranslateStatus::Disabled,
        "Screenshot translation also requires an enabled profile");
}

void streamed_block_progress() {
    const std::vector<std::wstring> blocks{L"one", L"two"};
    const auto delta = [](SOCKET client, std::string_view text) {
        write_all(client, "data: {\"choices\":[{\"delta\":{\"content\":" + quote_json_utf8(text) + "}}]}\n\n");
    };
    std::atomic<bool> first_received{};
    bool first_before_end = false;
    Server server([&](SOCKET client) {
        write_all(client, sse_headers);
        delta(client, R"json( {"1":"second, } \)json");
        delta(client, R"json("quoted\"", "0":"fir)json");
        for (int i = 0; i < 100 && !first_received; ++i) std::this_thread::sleep_for(10ms);
        first_before_end = first_received;
        delta(client, "st\"}");
        write_all(client, "data: [DONE]\n\n");
    }, "");
    std::vector<std::pair<size_t, std::wstring>> preview;
    const auto update = [&](size_t index, std::wstring_view text) {
        preview.emplace_back(index, text);
        first_received = true;
    };
    const auto complete = translate_blocks(server.profile(), blocks, L"English", {}, update);
    server.join();
    const std::wstring quoted = L"second, } \"quoted\"";
    check(server.request_received() && first_before_end &&
          preview == std::vector<std::pair<size_t, std::wstring>>{{1, quoted}, {0, L"first"}},
          "Stream previews contain only complete JSON strings and preserve their indexes and escapes");
    check(complete.result.status == TranslateStatus::Complete && complete.blocks == std::vector<std::wstring>{L"first", quoted},
          "The completed stream still validates and restores source order");
    preview.clear();
    Server missing([&](SOCKET client) {
        write_all(client, sse_headers);
        delta(client, R"json({"0":"first"})json");
        write_all(client, "data: [DONE]\n\n");
    }, "");
    const auto incomplete = translate_blocks(missing.profile(), blocks, L"English", {}, update);
    check(preview == std::vector<std::pair<size_t, std::wstring>>{{0, L"first"}} &&
          incomplete.result.status == TranslateStatus::InvalidResponse && incomplete.blocks.empty(),
          "An available preview cannot make an incomplete mapping exportable");
}

void deepl_translation() {
    constexpr auto headers = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n";
    const auto response = [](std::string body) {
        return [body = std::move(body)](SOCKET client) {
            write_all(client, headers);
            write_all(client, body);
        };
    };
    const auto matching = [](std::string body, bool authenticated = false) {
        return [body = std::move(body), authenticated](std::string_view request) {
            const auto end = request.find("\r\n\r\n");
            if (!request.starts_with("POST /v2/translate HTTP/") || end == request.npos || request.substr(end + 4) != body) return false;
            const auto request_headers = request.substr(0, end + 2);
            return authenticated ? request_headers.find("\r\nAuthorization: DeepL-Auth-Key fixture-key\r\n") != request.npos
                                 : request_headers.find("\r\nAuthorization:") == request.npos;
        };
    };
    const auto profile_for = [](const LoopbackHttp& server) {
        return TranslationProfile{true, server.origin() + L"/v2/translate", {}, TranslationProtocol::DeepL};
    };
    constexpr auto auto_input = R"json({"target_lang":"EN-US","preserve_formatting":true,"text":["你好"]})json";
    constexpr auto explicit_input = R"json({"target_lang":"ZH-HANT","source_lang":"EN","preserve_formatting":true,"text":["one \"two\"\u000d\u000a三"]})json";
    constexpr auto result_json = R"json({"translations":[{"detected_source_language":"EN","text":"測試"}]})json";
    LoopbackHttp direct(response(result_json), matching(explicit_input));
    auto profile = profile_for(direct);
    const auto update = [&](std::wstring_view piece) { check(piece == L"測試", "DeepL must decode UTF-8 text"); };
    check(valid_translation_profile(profile) && translate_text(profile, input, L"English", L"Traditional Chinese", {}, update).status ==
              TranslateStatus::Complete && direct.request_received(), "DeepL must accept a model-free profile and send explicit language codes");

    const auto too_early = [](std::wstring_view) { check(false, "DeepL emitted unexpected partial text"); };
    LoopbackHttp api_error([](SOCKET client) {
        write_all(client, "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    }, matching(auto_input));
    profile = profile_for(api_error);
    for (const auto task : {TextTask::Polish, TextTask::Correct, TextTask::Explain}) {
        check(!supports_text_task(profile.protocol, task) &&
              translate_text(profile, L"你好", {}, L"English", {}, too_early, task).status == TranslateStatus::InvalidProfile,
              "DeepL must not handle model-only tasks");
    }
    check(recognize_with_model(profile, wsnip::Image(1, 1, 0xffffffff), OcrMode::Text, {}).request.status == TranslateStatus::InvalidProfile &&
          !api_error.request_received(), "DeepL must not upload pixel data");
    const auto error = translate_text(profile, L"你好", {}, L"English", {}, too_early);
    check(error.status == TranslateStatus::HttpError && error.http_status == 403 && api_error.request_received(),
          "DeepL must omit source_lang for auto detection and retain the HTTP error code");

    std::vector<LoopbackHttp::Exchange> exchanges;
    std::vector<std::wstring> blocks, expected;
    for (const auto [first, end] : {std::pair{0, 50}, std::pair{50, 52}}) {
        std::string body = R"({"target_lang":"ZH-HANS","preserve_formatting":true,"text":[)";
        std::string result = R"({"translations":[)";
        for (int i = first; i < end; ++i) {
            if (i != first) { body += ','; result += ','; }
            body += "\"block " + std::to_string(i) + '"';
            result += "{\"text\":\"译文 " + std::to_string(i) + "\"}";
            blocks.push_back(L"block " + std::to_wstring(i));
            expected.push_back(L"译文 " + std::to_wstring(i));
        }
        exchanges.push_back({response(result + "]}"), matching(body + "]}")});
    }
    LoopbackHttp batched(exchanges);
    const auto complete = translate_blocks(profile_for(batched), blocks, L"Simplified Chinese", {});
    check(complete.result.status == TranslateStatus::Complete && complete.blocks == expected && batched.request_count() == 2,
          "Two DeepL batches must preserve every screenshot paragraph's order");
    exchanges.back().handle = response(result_json);
    LoopbackHttp missing(std::move(exchanges));
    const auto incomplete = translate_blocks(profile_for(missing), blocks, L"Simplified Chinese", {});
    check(incomplete.result.status == TranslateStatus::InvalidResponse && incomplete.blocks.empty() && missing.request_count() == 2,
          "A mismatched batch must discard previous screenshot results");

    LoopbackHttp malformed(response(R"({"translations":[{"text":42}]})"), matching(auto_input));
    check(translate_text(profile_for(malformed), L"你好", {}, L"English", {}, too_early).status == TranslateStatus::InvalidResponse,
          "DeepL must reject a non-string translation");
    LoopbackHttp waiting([](SOCKET client) {
        write_all(client, headers);
        char unused{};
        recv(client, &unused, 1, 0);
    }, matching(auto_input));
    std::stop_source stop;
    std::jthread cancel([&] {
        for (int i = 0; i < 200 && !waiting.request_received(); ++i) std::this_thread::sleep_for(5ms);
        stop.request_stop();
    });
    check(translate_text(profile_for(waiting), L"你好", {}, L"English", stop.get_token(), too_early).status == TranslateStatus::Canceled &&
          waiting.request_received(), "Cancel a DeepL request during the JSON response");

    if (!GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0)) return;
    LoopbackHttp signed_request(response(result_json), matching(explicit_input, true));
    LoopbackHttp changed_endpoint(response(result_json), matching(explicit_input));
    profile = profile_for(signed_request);
    check(SUCCEEDED(CoCreateGuid(&profile.credential_scope)), "Create a unique DeepL credential scope");
    struct TemporaryKey { TranslationProfile profile; ~TemporaryKey() { clear_translation_key(profile); } } cleanup{profile};
    auto previous_protocol = profile;
    previous_protocol.protocol = TranslationProtocol::ChatCompletions;
    TemporaryKey cleanup_previous{previous_protocol};
    check(save_translation_key(previous_protocol, L"different-provider") && save_translation_key(profile, L"fixture-key"),
          "Store test keys separately by service protocol");
    check(translate_text(profile, input, L"English", L"Traditional Chinese", {}, update).status == TranslateStatus::Complete &&
          signed_request.request_received(), "Send only the DeepL key in its Authorization header");
    profile.endpoint = profile_for(changed_endpoint).endpoint;
    check(translate_text(profile, input, L"English", L"Traditional Chinese", {}, update).status == TranslateStatus::Complete &&
          changed_endpoint.request_received(), "Changing the endpoint must not forward a previously saved key");
}

void microsoft_translation() {
    constexpr auto headers = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n";
    LoopbackHttp batch([](SOCKET client) {
        write_all(client, headers);
        write_all(client, R"([{ "detectedLanguage":{"language":"en","score":1},"translations":[{"text":"第一段","to":"zh-HANS"}]},
                             { "translations":[{"text":"第二段","to":"zh-Hans"}]}])");
    }, [](std::string_view request) {
        return request.starts_with("POST /translate?api-version=3.0&to=zh-Hans HTTP/") &&
            request.ends_with(R"([{"Text":"first"},{"Text":"second"}])") &&
            request.find("\r\nOcp-Apim-Subscription-Key:") == request.npos &&
            request.find("\r\nOcp-Apim-Subscription-Region:") == request.npos;
    });
    auto profile = TranslationProfile{true, batch.origin(), {}, TranslationProtocol::Microsoft};
    const std::array paragraphs{std::wstring(L"first"), std::wstring(L"second")};
    const auto translated = translate_blocks(profile, paragraphs, L"Simplified Chinese", {});
    check(batch.request_received() && translated.result.status == TranslateStatus::Complete &&
          translated.blocks == std::vector<std::wstring>{L"第一段", L"第二段"},
          "Azure automatic language detection and screenshot block order");
    profile.endpoint += L"/translate?api-version=2.0";
    check(!valid_translation_profile(profile), "Azure endpoint must leave query parameters to the request builder");
    profile.endpoint = batch.origin();
    profile.region = L"bad\r\nextra";
    check(!valid_translation_profile(profile), "Reject an invalid Azure region before forming request headers");

    const bool desktop = GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0) != 0;
    const auto request_matches = [desktop](std::string_view request) {
        if (!request.starts_with("POST /translator/text/v3.0/translate?api-version=3.0&to=en&from=zh-Hant HTTP/") ||
            !request.ends_with(R"([{"Text":"你好"}])") || request.find("\r\nOcp-Apim-Subscription-Region: eastus\r\n") == request.npos) return false;
        return desktop ? request.find("\r\nOcp-Apim-Subscription-Key: azure-fixture-key\r\n") != request.npos
                       : request.find("\r\nOcp-Apim-Subscription-Key:") == request.npos;
    };
    LoopbackHttp direct([](SOCKET client) {
        write_all(client, headers);
        write_all(client, R"([{"translations":[{"text":"Hello","to":"en"}]}])");
    }, request_matches);
    profile.endpoint = direct.origin() + L"/translator/text/v3.0/translate";
    profile.region = L"eastus";
    check(SUCCEEDED(CoCreateGuid(&profile.credential_scope)), "Create a unique Azure credential scope");
    struct TemporaryKey { TranslationProfile profile; bool active; ~TemporaryKey() { if (active) clear_translation_key(profile); } } key{profile, desktop};
    if (desktop) check(save_translation_key(profile, L"azure-fixture-key"), "Store an isolated Azure subscription key");
    std::wstring text;
    const auto result = translate_text(profile, L"你好", L"Traditional Chinese", L"English", {}, [&](std::wstring_view part) { text += part; });
    check(direct.request_received() && result.status == TranslateStatus::Complete && text == L"Hello",
          "Azure custom endpoint, explicit source, key, and region headers");

    LoopbackHttp dialect([](SOCKET client) {
        write_all(client, headers);
        write_all(client, R"([{"translations":[{"text":"你好呀","to":"yue"}]}])");
    }, [](std::string_view request) { return request.starts_with("POST /translate?api-version=3.0&to=yue&from=lzh HTTP/"); });
    profile.endpoint = dialect.origin();
    text.clear();
    check(translate_text(profile, L"安好", L"Classical Chinese", L"Cantonese", {}, [&](std::wstring_view part) { text += part; }).status ==
          TranslateStatus::Complete && dialect.request_received() && text == L"你好呀", "Azure preserves both explicit Chinese varieties");
    LoopbackHttp wrong_language([](SOCKET client) {
        write_all(client, headers);
        write_all(client, R"([{"translations":[{"text":"Bonjour","to":"fr"}]}])");
    }, [](std::string_view request) { return request.starts_with("POST /translate?api-version=3.0&to=en HTTP/"); });
    profile.endpoint = wrong_language.origin();
    const auto unexpected = translate_text(profile, L"你好", {}, L"English", {}, [](std::wstring_view) {
        check(false, "An invalid Azure result must never be emitted");
    });
    check(unexpected.status == TranslateStatus::InvalidResponse && wrong_language.request_received(), "Reject a translation in an unexpected language");
}

void patch_rendering() {
    using namespace wsnip;
    const std::vector<OcrLine> lines{
        {{25, 19, 114, 37}, L"First line"}, {{26, 44, 102, 62}, L"second line"},
        {{244, 44, 296, 62}, L"Different column"}, {{28, 132, 130, 152}, L"Dark card"},
    };
    Image source(320, 230, 0xfff6efe3);
    for (int y = 110; y < source.height(); ++y) std::fill_n(source.row(y), source.width(), 0xff242832);
    for (int y = 0; y < 110; ++y) std::fill_n(source.row(y) + 156, 13, 0xff1e5777); // A non-text divider.
    const auto blocks = screenshot_text_blocks(lines, source.bounds());
    check(blocks.size() == 3 && blocks.front().bounds == Rect{25, 19, 114, 62} &&
          blocks.front().text == L"First line second line", "Paragraph grouping crossed a column or missed adjacent lines");
    check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)), "Couldn't initialize the test rendering apartment");
    struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
    const std::vector<std::wstring> output{L"A translated paragraph on two lines", L"Done", L"New dark text"};
    const auto patches = render_translation_patches(source, blocks, output);
    check(patches.size() == blocks.size() && patches.front().bounds.right <= 156,
        "A translation patch must stay in its own column and clear the colored divider");
    for (size_t i = 0; i < patches.size(); ++i) {
        const auto& patch = patches[i];
        check(intersect(source.bounds(), patch.bounds) == patch.bounds && intersect(patch.bounds, blocks[i].bounds) == blocks[i].bounds,
            "Every patch must cover the original glyphs and stay inside the screenshot");
        const auto bg = i == 2 ? 0xff242832u : 0xfff6efe3u;
        check(patch.pixels.row(0)[0] == bg && std::ranges::all_of(patch.pixels.pixels(), [](auto px) { return (px >> 24) == 255; }) &&
              std::ranges::any_of(patch.pixels.pixels(), [bg](auto px) { return px != bg; }),
              "A patch needs an opaque, sampled background and visible translated text");
    }
    auto rendered = source;
    apply_translation_patches(rendered, patches);
    for (int y = 0; y < source.height(); ++y) for (int x = 0; x < source.width(); ++x) {
        if (std::ranges::none_of(patches, [=](const auto& patch) { return patch.bounds.contains({x, y}); }))
            check(rendered.row(y)[x] == source.row(y)[x], "Export changed pixels beyond a translated patch");
    }
}

void translation_history() {
    TranslationHistory history;
    constexpr GUID service_a{1, 0, 0, {}};
    constexpr GUID service_b{2, 0, 0, {}};
    const std::wstring source = L"多引擎 & history";
    history.record({source, TextTask::Polish, 2, 0, {{service_a, L"A", L"Old"}, {service_b, L"B", L"Second"}}});
    history.record({source, TextTask::Explain, 2, 0, {{service_a, L"A", L"Explanation"}}});
    history.record({source, TextTask::Polish, 2, 1, {{service_a, L"A", L"English revision"}}});
    history.record({source, TextTask::Polish, 2, 0, {{service_a, L"Updated A", L"First"}, {{}, L"Empty", L" \r\n"}}});
    {
        const auto entries = history.entries();
        check(entries.size() == 3 && entries[0].source == source && entries[0].results.size() == 2 &&
              entries[0].results[0].name == L"Updated A" && entries[0].results[0].text == L"First" &&
              IsEqualGUID(entries[0].results[1].profile, service_b) && entries[0].results[1].text == L"Second" &&
              entries[1].to == 1 && entries[2].task == TextTask::Explain,
              "History should move a repeated task to the front and merge results by service");
    }
    history.record({L"Invalid language", TextTask::Translate, 0, -1, {{service_a, L"A", L"Result"}}});
    history.record({L"Empty result", TextTask::Translate, 0, 1, {{service_a, L"A", L"\t"}}});
    history.record({L"\r\n", TextTask::Translate, 0, 1, {{service_a, L"A", L"Result"}}});
    check(history.entries().size() == 3, "Ineligible sources and results must not enter history");
    history.record({source, TextTask::Polish, 2, 0, {{service_a, L"A", L"Brief"}}, {}, PolishTone::Concise});
    history.record({source, TextTask::Polish, 2, 0, {{service_b, L"B", L"Formal"}}, {}, PolishTone::Professional});
    history.record({source, TextTask::Polish, 2, 0, {{service_b, L"B", L"Short"}}, {}, PolishTone::Concise});
    check(history.entries().size() == 5 && history.entries()[0].tone == PolishTone::Concise &&
          history.entries()[0].results.size() == 2 && history.entries()[0].results[1].text == L"Brief" &&
          history.entries()[1].tone == PolishTone::Professional && history.entries()[1].results.size() == 1 &&
          history.entries()[2].tone == PolishTone::Natural, "Merge results across services only within a single polish tone");
    history.record({source, TextTask::Explain, 2, 0, {{service_a, L"A", L"Again"}}, {}, PolishTone::Concise});
    check(history.entries().size() == 5 && history.entries()[0].task == TextTask::Explain,
          "A previously selected tone has no effect outside polishing");

    history.clear();
    for (size_t i = 0; i <= TranslationHistory::count_limit; ++i) {
        history.record({std::to_wstring(i), TextTask::Translate, 0, 1, {{service_a, L"A", L"Result"}}});
    }
    check(history.entries().size() == TranslationHistory::count_limit && history.entries().back().source == L"1" &&
          history.entries().front().source == std::to_wstring(TranslationHistory::count_limit),
          "History should remove the oldest entry when the count limit is reached");

    history.clear();
    const std::wstring big_result(TranslationHistory::text_limit / 2, L'字');
    history.record({L"First", TextTask::Translate, 0, 1, {{service_a, L"A", big_result}}});
    history.record({L"Second", TextTask::Translate, 0, 1, {{service_a, L"A", big_result}}});
    history.record({L"Second", TextTask::Translate, 0, 1, {{service_b, L"B", big_result}}});
    history.record({L"Oversized", TextTask::Translate, 0, 1, {{service_a, L"A", std::wstring(TranslationHistory::text_limit, L'字')}}});
    check(history.entries().size() == 1 && history.entries().front().source == L"Second" &&
          history.entries().front().results.size() == 1 && IsEqualGUID(history.entries().front().results[0].profile, service_b),
          "The history text budget must bound merged results and evict older entries");
    history.clear();
    check(history.entries().empty(), "Cleared history must be empty");
}

void model_activation() {
    for (const auto protocol : {TranslationProtocol::ChatCompletions, TranslationProtocol::Responses,
                                TranslationProtocol::Anthropic, TranslationProtocol::Gemini}) {
        TranslationProfile custom{true, L"https://relay.invalid:11434/api.openai.com/v1", L"model", protocol};
        check(SUCCEEDED(CoCreateGuid(&custom.credential_scope)), "Create an isolated model service");
        const auto combined = [](std::wstring token, std::wstring_view json) {
            token.push_back(L'\0');
            return token.append(json);
        };
        const auto credential = combined(L"sample-key", LR"({"X-Project":"sample-header","X-Meta":"a:\"b:c\""})");
        for (const auto request : {ModelRequest::ListModels, ModelRequest::Content}) {
            TranslationSecret actual;
            check(add_model_auth_headers(custom, credential, actual, request) &&
                  actual.value.find(L"sample-key\r\n") != std::wstring::npos &&
                  actual.value.find(L"x-project: sample-header\r\n") != std::wstring::npos &&
                  actual.value.find(L"x-meta: a:\"b:c\"\r\n") != std::wstring::npos,
                  "Combine a per-service header with the protocol key for model lists and content");
        }
        for (const auto json : {LR"({"X-Project":1})", LR"({"X-Test":"one\r\ntwo"})",
                                LR"({"Host":"other.invalid"})", LR"({"X":"first","x":"second"})",
                                LR"({"x":"first","x":"second"})", LR"({"x":"first","\u0078":"second"})",
                                LR"({"Content-Type":"text/plain"})", LR"({"Authorization":"extra"})"}) {
            TranslationSecret invalid;
            check(!add_model_auth_headers(custom, combined(L"sample-key", json), invalid) && invalid.value.empty(),
                  "Reject unsafe or conflicting model headers without leaving partial authentication");
        }
        TranslationSecret relay;
        check(compose_model_credential(custom, {}, LR"({"X-Project":"a"})", relay) &&
              model_access(custom, relay.value) == ModelAccess::NeedsTest,
              "A custom field alone cannot activate a public relay");
        auto approved = custom;
        approved.keyless_check = keyless_model_check(custom, relay.value);
        check(model_access(approved, relay.value) == ModelAccess::Ready &&
              model_access(approved, combined({}, LR"({"X-Project":"b"})")) == ModelAccess::NeedsTest &&
              model_access(approved) == ModelAccess::NeedsTest,
              "A keyless check covers only the tested headers, including when they are removed");
        TranslationSecret oversized;
        check(!compose_model_credential(custom, L"fixture", std::wstring(translation_key_limit, L' '), oversized),
              "Reject an oversized credential before storage");
        TranslationSecret headers;
        check(model_access(custom) == ModelAccess::NeedsTest && !add_model_auth_headers(custom, {}, headers) &&
              headers.value.empty(), "Refuse user content on a new keyless relay before building a request");
        check(add_model_auth_headers(custom, {}, headers, ModelRequest::ListModels) &&
              model_access(custom) == ModelAccess::NeedsTest, "Listing models cannot activate a service");
        TranslationProfiles services;
        services.entries.push_back({L"Pending", custom});
        services.backup = custom.credential_scope;
        check(!services.backup_for(services.default_service()), "Exclude unverified backup services");
        services.primary = 1;
        for (bool chinese : {false, true}) {
            const auto reason = unready_default_service_reason(services, chinese);
            check(reason && reason->find(chinese ? L"测试并启用" : L"Test and enable") != reason->npos,
                  "An unverified default offers the activation action");
        }
        custom.keyless_check = keyless_model_check(custom);
        TranslationSecret verified;
        check(custom.keyless_check.size() == 64 && model_access(custom) == ModelAccess::Ready &&
              add_model_auth_headers(custom, {}, verified) &&
              verified.value == (protocol == TranslationProtocol::Anthropic ? L"anthropic-version: 2023-06-01\r\n" : L""),
              "Use only protocol headers on a verified keyless connection");
        for (int edit = 0; edit < 4; ++edit) {
            auto changed = custom;
            if (!edit) changed.endpoint += L"/other";
            if (edit == 1) changed.model += L"-new";
            if (edit == 2) changed.protocol = protocol == TranslationProtocol::Responses ?
                TranslationProtocol::ChatCompletions : TranslationProtocol::Responses;
            if (edit == 3) check(SUCCEEDED(CoCreateGuid(&changed.credential_scope)), "Change the service identity");
            TranslationSecret rejected;
            check(model_access(changed) == ModelAccess::NeedsTest && !add_model_auth_headers(changed, {}, rejected),
                  "A keyless approval cannot migrate to another model, protocol, endpoint or account");
        }
        custom.endpoint = L"https://api.openai.com/v1";
        custom.keyless_check = keyless_model_check(custom);
        check(model_access(custom) == ModelAccess::RequiresKey && model_access(custom, relay.value) == ModelAccess::RequiresKey &&
              model_access(custom, L"fixture") == ModelAccess::Ready &&
              !add_model_auth_headers(custom, {}, headers), "Official services require a credential even with a matching check");
        custom.keyless_check.clear();
        for (const auto url : {L"http://127.0.0.1:11434/v1", L"http://192.168.2.1/v1", L"https://server.lan/v1"}) {
            custom.endpoint = url;
            check(model_access(custom) == ModelAccess::Ready, "Local model services need no prior sample");
        }
    }
}

void stored_profiles() {
    struct IsolatedRegistry {
        std::wstring path;
        HKEY key{};
        bool redirected{};
        ~IsolatedRegistry() {
            if (redirected) RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
            if (key) { RegCloseKey(key); RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str()); }
        }
    } isolated;
    GUID test_id{};
    wchar_t guid[39]{};
    check(SUCCEEDED(CoCreateGuid(&test_id)) && StringFromGUID2(test_id, guid, static_cast<int>(std::size(guid))),
          "Couldn't create a unique preference fixture");
    isolated.path = std::wstring(L"Software\\WSnip-tests-") + guid;
    check(RegCreateKeyExW(HKEY_CURRENT_USER, isolated.path.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr,
                         &isolated.key, nullptr) == ERROR_SUCCESS,
          "Couldn't open the isolated preference fixture");
    isolated.redirected = RegOverridePredefKey(HKEY_CURRENT_USER, isolated.key) == ERROR_SUCCESS;
    check(isolated.redirected, "Couldn't isolate translation settings from the user's registry");
    check(!load_translation_profiles(), "Missing settings should allow legacy migration");

    HKEY settings{};
    check(RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\WSnip", 0, nullptr, 0, KEY_SET_VALUE, nullptr, &settings, nullptr) == ERROR_SUCCESS,
          "Couldn't open the fixture settings key");
    std::vector<BYTE> old;
    const auto old_bytes = [&](const void* value, size_t size) {
        const auto* bytes = static_cast<const BYTE*>(value);
        old.insert(old.end(), bytes, bytes + size);
    };
    const auto old_text = [&](std::wstring_view text) {
        const auto length = static_cast<DWORD>(text.size());
        old_bytes(&length, sizeof(length));
        old_bytes(text.data(), length * sizeof(wchar_t));
    };
    constexpr DWORD previous_header[] = {1, 1, 0, 1, static_cast<DWORD>(TranslationProtocol::ChatCompletions)};
    old_bytes(previous_header, sizeof(previous_header));
    old_bytes(&test_id, sizeof(test_id));
    old_text(L"Version 1");
    old_text(L"https://example.invalid/v1/chat/completions");
    old_text(L"model-id");
    const auto previous_saved = RegSetValueExW(settings, L"TranslationProfiles", 0, REG_BINARY, old.data(), static_cast<DWORD>(old.size()));
    RegCloseKey(settings);
    check(previous_saved == ERROR_SUCCESS, "Couldn't write the old profile fixture");
    const auto previous = load_translation_profiles();
    check(previous && previous->default_service().name == L"Version 1" && previous->default_service().connection.enabled &&
          previous->default_service().connection.model == L"model-id" && previous->default_service().connection.region.empty() &&
          IsEqualGUID(previous->default_service().connection.credential_scope, test_id), "Read existing version 1 profiles and keep their credentials scoped");

    old.clear();
    constexpr DWORD regional_header[] = {2, 1, 0, 1, static_cast<DWORD>(TranslationProtocol::Microsoft)};
    old_bytes(regional_header, sizeof(regional_header));
    old_bytes(&test_id, sizeof(test_id));
    old_text(L"Version 2");
    old_text(L"https://api.cognitive.microsofttranslator.com/translate");
    old_text(L"");
    old_text(L"eastus");
    check(RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\WSnip", 0, KEY_SET_VALUE, &settings) == ERROR_SUCCESS,
          "Open old profile fixture");
    const auto regional_saved = RegSetValueExW(settings, L"TranslationProfiles", 0, REG_BINARY, old.data(), static_cast<DWORD>(old.size()));
    RegCloseKey(settings);
    check(regional_saved == ERROR_SUCCESS, "Write version 2 profile fixture");
    const auto regional = load_translation_profiles();
    check(regional && regional->default_service().connection.region == L"eastus" &&
          regional->default_service().connection.app_id.empty(), "Read version 2 Azure region with no app ID");

    old.clear();
    constexpr DWORD signed_header[] = {3, 1, 0, 1, static_cast<DWORD>(TranslationProtocol::Tencent)};
    old_bytes(signed_header, sizeof(signed_header));
    old_bytes(&test_id, sizeof(test_id));
    old_text(L"Version 3");
    old_text(L"");
    old_text(L"");
    old_text(L"ap-guangzhou");
    old_text(L"AKID-example");
    check(RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\WSnip", 0, KEY_SET_VALUE, &settings) == ERROR_SUCCESS,
          "Open the version 3 profile fixture");
    const auto signed_saved = RegSetValueExW(settings, L"TranslationProfiles", 0, REG_BINARY, old.data(), static_cast<DWORD>(old.size()));
    RegCloseKey(settings);
    check(signed_saved == ERROR_SUCCESS, "Write the version 3 profile fixture");
    const auto signed_profile = load_translation_profiles();
    check(signed_profile && signed_profile->default_service().connection.app_id == L"AKID-example" &&
          signed_profile->default_service().connection.webhook_body.empty() && signed_profile->default_service().connection.webhook_path.empty(),
          "Read version 3 settings with empty Webhook options");

    TranslationProfile webhook{true, L"https://example.invalid/translate", {}, TranslationProtocol::Webhook, test_id};
    webhook.webhook_body = LR"({"terms":{{texts}}})";
    webhook.webhook_path = L"translation.*.text";
    old.clear();
    constexpr DWORD webhook_header[] = {4, 1, 0, 1, static_cast<DWORD>(TranslationProtocol::Webhook)};
    old_bytes(webhook_header, sizeof(webhook_header));
    old_bytes(&test_id, sizeof(test_id));
    for (std::wstring_view text : {L"Custom HTTP", webhook.endpoint.c_str(), L"", L"", L"",
                                   webhook.webhook_body.c_str(), webhook.webhook_path.c_str()}) old_text(text);
    check(RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\WSnip", 0, KEY_SET_VALUE, &settings) == ERROR_SUCCESS,
          "Open the version 4 profile fixture");
    const auto webhook_saved = RegSetValueExW(settings, L"TranslationProfiles", 0, REG_BINARY, old.data(), static_cast<DWORD>(old.size()));
    RegCloseKey(settings);
    check(webhook_saved == ERROR_SUCCESS, "Write the version 4 profile fixture");
    const auto reloaded = load_translation_profiles();
    check(reloaded && !reloaded->backup && reloaded->default_service().connection.protocol == TranslationProtocol::Webhook &&
          reloaded->default_service().connection.webhook_body == webhook.webhook_body &&
          reloaded->default_service().connection.webhook_path == webhook.webhook_path &&
          IsEqualGUID(reloaded->default_service().connection.credential_scope, webhook.credential_scope), "Reload Webhook options and keep the credential scope");

    TranslationProfiles profiles;
    profiles.entries[0] = {L"Legacy", {true, L"https://example.invalid/v1/chat/completions", L"first"}};
    profiles.entries.push_back({L"第二个账户", {false, L"https://example.invalid/v1/chat/completions", L"second",
                                                       TranslationProtocol::ChatCompletions, test_id}});
    GUID gemini_id{};
    check(SUCCEEDED(CoCreateGuid(&gemini_id)), "Create a Gemini fixture identity");
    profiles.entries.push_back({L"Gemini", {true, L"https://example.invalid/v1beta", L"models/mock-model", TranslationProtocol::Gemini, gemini_id}});
    GUID deepl_id{};
    check(SUCCEEDED(CoCreateGuid(&deepl_id)), "Create a DeepL fixture identity");
    profiles.entries.push_back({L"DeepL Free", {true, L"https://api-free.deepl.com/v2/translate", {}, TranslationProtocol::DeepL, deepl_id}});
    GUID azure_id{};
    check(SUCCEEDED(CoCreateGuid(&azure_id)), "Create an Azure fixture identity");
    profiles.entries.push_back({L"Azure Translator", {true, L"https://api.cognitive.microsofttranslator.com/translate", {},
                                                      TranslationProtocol::Microsoft, azure_id, L"eastus"}});
    GUID signed_id{};
    check(SUCCEEDED(CoCreateGuid(&signed_id)), "Create a unique signed translation profile");
    profiles.entries.push_back({L"Baidu", {true, {}, {}, TranslationProtocol::Baidu, signed_id, {}, L"fixture-app"}});
    GUID caiyun_id{};
    check(SUCCEEDED(CoCreateGuid(&caiyun_id)), "Create a Caiyun fixture identity");
    profiles.entries.push_back({L"彩云小译", {true, {}, {}, TranslationProtocol::Caiyun, caiyun_id}});
    GUID niutrans_id{};
    check(SUCCEEDED(CoCreateGuid(&niutrans_id)), "Create a NiuTrans fixture identity");
    profiles.entries.push_back({L"小牛翻译", {true, {}, {}, TranslationProtocol::NiuTrans, niutrans_id}});
    profiles.primary = 1;
    profiles.backup = deepl_id;
    check(save_translation_profiles(profiles), "Couldn't save the translation profile fixture");
    const auto loaded = load_translation_profiles();
    check(loaded && loaded->backup && IsEqualGUID(*loaded->backup, deepl_id) &&
          loaded->backup_for(loaded->default_service()) == &loaded->entries[3] &&
          !loaded->backup_for(loaded->entries[3]) && !loaded->backup_for(loaded->default_service(), TextTask::Polish),
          "Persist the backup by identity and restrict it to compatible, distinct services");
    auto reordered = *loaded;
    std::swap(reordered.entries[2], reordered.entries[3]);
    check(reordered.backup_for(reordered.default_service()) == &reordered.entries[2], "Keep the backup across profile reordering");
    reordered.entries[2].connection.enabled = false;
    check(!reordered.backup_for(reordered.default_service()), "Skip a disabled backup");
    reordered.entries.erase(reordered.entries.begin() + 2);
    check(!reordered.backup_for(reordered.default_service()), "Skip a removed backup");
    check(loaded && loaded->entries.size() == 8 && loaded->primary == 1 && loaded->entries[0].connection.enabled &&
          !loaded->default_service().connection.enabled && loaded->default_service().name == L"第二个账户" &&
          loaded->default_service().connection.model == L"second" &&
          IsEqualGUID(loaded->default_service().connection.credential_scope, test_id) &&
          loaded->entries[2].connection.protocol == TranslationProtocol::Gemini && loaded->entries[2].connection.enabled &&
          loaded->entries[3].connection.protocol == TranslationProtocol::DeepL && loaded->entries[3].connection.enabled &&
          loaded->entries[3].connection.model.empty() && IsEqualGUID(loaded->entries[3].connection.credential_scope, deepl_id) &&
          loaded->entries[4].connection.protocol == TranslationProtocol::Microsoft && loaded->entries[4].connection.region == L"eastus" &&
          loaded->entries[4].connection.model.empty() && IsEqualGUID(loaded->entries[4].connection.credential_scope, azure_id) &&
          loaded->entries[5].connection.protocol == TranslationProtocol::Baidu && loaded->entries[5].connection.app_id == L"fixture-app" &&
          loaded->entries[5].connection.endpoint.empty() && IsEqualGUID(loaded->entries[5].connection.credential_scope, signed_id) &&
          loaded->entries[6].connection.enabled && loaded->entries[6].connection.protocol == TranslationProtocol::Caiyun &&
          loaded->entries[6].connection.endpoint.empty() && IsEqualGUID(loaded->entries[6].connection.credential_scope, caiyun_id) &&
          loaded->entries[7].connection.enabled && loaded->entries[7].connection.protocol == TranslationProtocol::NiuTrans &&
          loaded->entries[7].connection.endpoint.empty() && IsEqualGUID(loaded->entries[7].connection.credential_scope, niutrans_id),
          "Profiles must retain each service's identity, endpoint, options and default selection");

    const auto& model_profile = loaded->entries[0].connection;
    const std::vector<std::wstring> choices{L"fixture-one", L"fixture-two"};
    check(store_cached_translation_models(model_profile, choices) && read_cached_translation_models(model_profile) == choices,
          "Model lists persist in the matching service scope");
    auto other = model_profile;
    other.credential_scope = test_id;
    check(read_cached_translation_models(other).empty(), "Profiles sharing an endpoint and protocol cannot share cached models");
    other = model_profile;
    other.endpoint += L"?fixture=other-endpoint";
    check(read_cached_translation_models(other).empty(), "Changing the full endpoint hides the cached model list");
    other = model_profile;
    other.protocol = TranslationProtocol::Responses;
    check(read_cached_translation_models(other).empty(), "Changing the protocol hides the cached model list");
    check(!store_cached_translation_models(model_profile, std::vector<std::wstring>{L"invalid model"}) &&
          read_cached_translation_models(model_profile) == choices, "A failed or invalid refresh preserves the last usable list");
    clear_cached_translation_models(model_profile.credential_scope);
    check(read_cached_translation_models(model_profile).empty(), "Removing a service clears its model list");

    auto& verified = profiles.entries[1];
    verified.connection.enabled = true;
    verified.connection.keyless_check = keyless_model_check(verified.connection);
    verified.name = L"Renamed";
    check(save_translation_profiles(profiles), "Save a tested keyless model");
    const auto saved = load_translation_profiles();
    check(saved && saved->entries.size() == profiles.entries.size() && saved->default_service().name == verified.name &&
          saved->default_service().connection.keyless_check == verified.connection.keyless_check &&
          saved->entries[2].connection.keyless_check.empty() &&
          model_access(saved->default_service().connection) == ModelAccess::Ready, "Keep approval on rename and reload");
    check(RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\WSnip", 0, KEY_SET_VALUE, &settings) == ERROR_SUCCESS,
          "Couldn't open the fixture settings key");
    constexpr DWORD truncated_header = 1;
    const auto corrupted = RegSetValueExW(settings, L"TranslationProfiles", 0, REG_BINARY,
                                          reinterpret_cast<const BYTE*>(&truncated_header), sizeof(truncated_header));
    RegCloseKey(settings);
    check(corrupted == ERROR_SUCCESS, "Couldn't seed truncated settings");
    const auto disabled = load_translation_profiles();
    check(disabled && disabled->entries.size() == 1 && !disabled->default_service().connection.enabled,
          "Corrupt new settings must not reactivate a stale legacy service");
}

void offline_translation() {
    const TranslationProfile offline{true, {}, {}, TranslationProtocol::Offline};
    const auto discard = [](std::wstring_view) {};
    check(valid_translation_profile(offline) && !translation_uses_model(offline.protocol) &&
          supports_text_task(offline.protocol, TextTask::Translate) && !supports_text_task(offline.protocol, TextTask::Correct),
          "Offline profile is available only for translation");
    auto invalid = offline;
    invalid.endpoint = L"https://example.invalid/translate";
    check(!valid_translation_profile(invalid) && !save_translation_key(invalid, L"fixture-key"),
          "Offline profiles reject endpoints and credentials");
    check(translate_text(offline, input, {}, L"French", {}, discard).status == TranslateStatus::UnsupportedLanguage &&
          translate_text(offline, input, L"English", L"English", {}, discard).status == TranslateStatus::UnsupportedLanguage &&
          translate_text(offline, L"This is a book.", {}, L"English", {}, discard).status == TranslateStatus::UnsupportedLanguage,
          "Reject unsupported and same-language offline pairs");
    if (!GetEnvironmentVariableW(L"WSNIP_OFFLINE_TESTS", nullptr, 0)) return;

    const auto before = GetTickCount64();
    std::wstring message;
    const auto reply = translate_text(offline, L"  Hello, world!\r\n\r\nThank you.\t", L"English", L"Simplified Chinese", {},
                                      [&](std::wstring_view part) { message.append(part); });
    check(reply.status == TranslateStatus::Complete && message.starts_with(L"  ") && message.ends_with(L'\t') &&
          message.find(L"\r\n\r\n") != message.npos && message.find(L"谢谢") != message.npos,
          "Translate English offline and preserve whitespace and line endings");
    const auto en_zh_ms = GetTickCount64() - before;
    const std::array paragraphs{std::wstring(L"你好，欢迎来到北京。"), std::wstring(L"谢谢你的帮助。")};
    const auto blocks = translate_blocks(offline, paragraphs, L"English", {});
    check(blocks.result.status == TranslateStatus::Complete && blocks.blocks.size() == paragraphs.size() &&
          blocks.blocks[0].find(L"Beijing") != message.npos && blocks.blocks[1].find(L"your help") != message.npos &&
          !blocks.blocks[0].starts_with(L' ') && !blocks.blocks[1].starts_with(L' ') && message.find(L'\u2581') == message.npos &&
          blocks.blocks[0].find(L'\u2581') == message.npos && blocks.blocks[1].find(L'\u2581') == message.npos,
          "Translate Chinese screenshot paragraphs offline in source order");
    const auto zh_en_ms = GetTickCount64() - before - en_zh_ms;

    const auto long_text = std::vector<std::wstring>(128, L"今天天气很好。下午要不要去公园散步？");
    std::stop_source source;
    std::jthread cancel([&] { std::this_thread::sleep_for(75ms); source.request_stop(); });
    const auto stopped = translate_blocks(offline, long_text, L"English", source.get_token());
    check(stopped.result.status == TranslateStatus::Canceled && stopped.blocks.empty(), "Cancel a worker without returning partial text");
    std::cout << "Offline models in both directions, whitespace, paragraph order and cancellation passed ("
              << en_zh_ms << '/' << zh_en_ms << " ms cold)\n";

    if (!GetEnvironmentVariableW(L"WSNIP_OFFLINE_MULTILINGUAL_TESTS", nullptr, 0)) return;
    const auto expect_translation = [&](std::wstring_view original, std::wstring_view from, std::wstring_view to,
                                        std::wstring_view expected, const char* description) {
        std::wstring result;
        const auto status = translate_text(offline, original, from, to, {}, [&](std::wstring_view part) { result.append(part); });
        check(status.status == TranslateStatus::Complete && result.find(expected) != result.npos &&
              result.find(L'\u2581') == result.npos, description);
    };
    expect_translation(L"This is a book.", L"English", L"Japanese", L"本です", "Translate English to Japanese offline");
    expect_translation(L"これは本です。", {}, L"English", L"book", "Detect Japanese and translate it to English offline");
    expect_translation(L"This is a book.", L"English", L"Korean", L"책", "Translate English to Korean offline");
    expect_translation(L"이것은 책입니다.", {}, L"English", L"book", "Detect Korean and translate it to English offline");

    const std::array japanese{std::wstring(L"ありがとうございます。"), std::wstring(L"これは本です。")};
    const auto pivot = translate_blocks(offline, japanese, L"Korean", {});
    check(pivot.result.status == TranslateStatus::Complete && pivot.blocks.size() == japanese.size() &&
          pivot.blocks[0].find(L"감사") != message.npos && pivot.blocks[1].find(L"책") != message.npos,
          "Translate Japanese screenshot paragraphs to Korean via English in source order");
    std::cout << "Japanese and Korean offline models and two-pass block translation passed\n";
}
} // namespace

int main() {
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data)) return 2;
    struct Network { ~Network() { WSACleanup(); } } network;
    try {
        check(!valid_translation_profile({true, L"http://example.invalid/v1/chat/completions", L"model"}) &&
              !valid_translation_profile({true, L"https://user:secret@example.invalid/v1/chat/completions", L"model"}) &&
              valid_translation_profile({true, L"https://example.invalid/v1/chat/completions", L"model"}), "Endpoint validation failed");
        check(translate_text({}, input, {}, L"English", {}, [](std::wstring_view) {}).status == TranslateStatus::Disabled,
            "The default profile must keep network translation disabled");
        const auto valid_gemini = [](std::wstring_view url, std::wstring_view model) {
            return valid_translation_profile({true, std::wstring(url), std::wstring(model), TranslationProtocol::Gemini});
        };
        check(valid_gemini(L"https://example.invalid", L"models/mock-model") &&
              valid_gemini(L"https://example.invalid/v1beta/", L"mock-model") &&
              !valid_gemini(L"https://example.invalid/v1beta?key=fixture", L"mock-model") &&
              !valid_gemini(L"https://example.invalid/v1beta", L"models/../mock-model") &&
              !valid_gemini(L"https://example.invalid/v1beta", L"mock-model?key=fixture"),
              "Gemini uses an API base URL and a single model ID, with credentials in the request header");
        streamed_response();
        truncated_response();
        ordinary_response();
        backup_translation();
        custom_target_fallback();
        other_protocol_streams();
        other_protocol_json();
        image_recognition();
        formula_services();
        gemini_stream();
        gemini_failures();
        text_tasks();
        other_protocol_failures();
        transport_error();
        canceled_response();
        block_response();
        streamed_block_progress();
        deepl_translation();
        microsoft_translation();
        signed_translation_tests();
        caiyun_translation_tests();
        niutrans_translation_tests();
        webhook_translation_tests();
        web_translation_tests();
        model_list_tests();
        offline_translation();
        patch_rendering();
        model_activation();
        stored_profiles();
        translation_history();
        std::cout << "Translation, vision recognition, formula services, screenshot rendering, profile storage and in-memory history passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
