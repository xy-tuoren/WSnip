#include <winsock2.h>
#include <ws2tcpip.h>

#include "win/translation_service.hpp"

#include <atomic>
#include <charconv>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace wsnip::win;
using namespace std::chrono_literals;

namespace {
void check(bool success, const char* message) { if (!success) throw std::runtime_error(message); }

struct Socket {
    SOCKET value{INVALID_SOCKET};
    ~Socket() { if (value != INVALID_SOCKET) closesocket(value); }
};

bool write_all(SOCKET client, std::string_view data) {
    while (!data.empty()) {
        const int count = send(client, data.data(), static_cast<int>(data.size()), 0);
        if (count <= 0) return false;
        data.remove_prefix(static_cast<size_t>(count));
    }
    return true;
}

std::string read_request(SOCKET client) {
    std::string request;
    size_t target = 0;
    char buffer[4096];
    while (request.size() < 60000 && (!target || request.size() < target)) {
        const auto count = recv(client, buffer, sizeof(buffer), 0);
        if (count <= 0) break;
        request.append(buffer, count);
        const auto end = request.find("\r\n\r\n");
        if (!target && end != request.npos) {
            const auto header = request.find("Content-Length: ");
            if (header == request.npos || header >= end) break;
            unsigned size{};
            const auto value = request.data() + header + sizeof("Content-Length: ") - 1;
            if (std::from_chars(value, request.data() + end, size).ec != std::errc{}) break;
            target = end + 4 + size;
        }
    }
    return request;
}

class Server {
public:
    using Handler = std::function<void(SOCKET)>;
    explicit Server(Handler handler) {
        listener_.value = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        check(listener_.value != INVALID_SOCKET, "Couldn't create a loopback listener");
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        check(bind(listener_.value, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0 &&
              listen(listener_.value, 1) == 0, "Couldn't open a loopback listener");
        int length = sizeof(addr);
        check(getsockname(listener_.value, reinterpret_cast<sockaddr*>(&addr), &length) == 0, "Couldn't read loopback port");
        endpoint_ = L"http://127.0.0.1:" + std::to_wstring(ntohs(addr.sin_port)) + L"/v1/chat/completions";
        worker_ = std::jthread([this, handler = std::move(handler)](std::stop_token stop) {
            fd_set ready{};
            bool connected = false;
            for (int i = 0; i < 100 && !stop.stop_requested(); ++i) {
                FD_ZERO(&ready);
                FD_SET(listener_.value, &ready);
                timeval timeout{0, 50'000};
                const auto found = select(0, &ready, nullptr, nullptr, &timeout);
                if (found == SOCKET_ERROR) return;
                if (found > 0) { connected = true; break; }
            }
            if (!connected || stop.stop_requested()) return;
            Socket client{accept(listener_.value, nullptr, nullptr)};
            if (client.value == INVALID_SOCKET) return;
            DWORD milliseconds = 1200;
            setsockopt(client.value, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&milliseconds), sizeof(milliseconds));
            const auto request = read_request(client.value);
            if (!request.starts_with("POST /v1/chat/completions HTTP/") ||
                request.find("\"stream\":true") == request.npos ||
                request.find("\"role\":\"user\",\"content\":\"one \\\"two\\\"\\u000d\\u000a三\"") == request.npos) return;
            seen_ = true;
            handler(client.value);
        });
    }
    TranslationProfile profile() const { return {true, endpoint_, L"mock-model"}; }
    bool request_received() const { return seen_; }
    void join() { if (worker_.joinable()) worker_.join(); }

private:
    Socket listener_;
    std::wstring endpoint_;
    std::atomic<bool> seen_{false};
    std::jthread worker_;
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

void transport_error() {
    Server server([](SOCKET client) {
        write_all(client, "HTTP/1.1 302 Found\r\nLocation: https://example.invalid/\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    });
    const auto status = translate_text(server.profile(), input, {}, L"English", {}, [](std::wstring_view) {});
    check(status.status == TranslateStatus::HttpError && status.http_status == 302, "Redirects must be reported and not followed");
}

void canceled_response() {
    Server server([](SOCKET client) {
        write_all(client, sse_headers);
        char discard[1]{};
        recv(client, discard, sizeof(discard), 0);
    });
    std::stop_source stop;
    std::jthread cancel([&] {
        for (int i = 0; i < 100 && !server.request_received(); ++i) std::this_thread::sleep_for(5ms);
        std::this_thread::sleep_for(20ms);
        stop.request_stop();
    });
    const auto status = translate_text(server.profile(), input, {}, L"English", stop.get_token(), [](std::wstring_view) {});
    check(server.request_received() && status.status == TranslateStatus::Canceled, "Stop must cancel a request with an outstanding read");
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
        streamed_response();
        truncated_response();
        ordinary_response();
        transport_error();
        canceled_response();
        std::cout << "Translation opt-in, SSE, JSON, truncation, redirect and cancellation passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
