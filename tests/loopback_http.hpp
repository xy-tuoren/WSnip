#pragma once

#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <charconv>
#include <chrono>
#include <functional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace wsnip::tests {

inline void check(bool success, const char* message) {
    if (!success) throw std::runtime_error(message);
}

struct Socket {
    SOCKET value{INVALID_SOCKET};
    ~Socket() { if (value != INVALID_SOCKET) closesocket(value); }
};

inline bool write_all(SOCKET client, std::string_view data) {
    while (!data.empty()) {
        const int count = send(client, data.data(), static_cast<int>(data.size()), 0);
        if (count <= 0) return false;
        data.remove_prefix(static_cast<size_t>(count));
    }
    return true;
}

inline std::string read_request(SOCKET client) {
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

class LoopbackHttp {
public:
    using Handler = std::function<void(SOCKET)>;
    using CheckRequest = std::function<bool(std::string_view)>;
    struct Exchange {
        Handler handle;
        CheckRequest verify;
        std::chrono::seconds accept_timeout{5};
    };

    LoopbackHttp(Handler handler, CheckRequest verify)
        : LoopbackHttp(std::vector<Exchange>{{std::move(handler), std::move(verify)}}) {}

    explicit LoopbackHttp(std::vector<Exchange> exchanges) {
        listener_.value = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        check(listener_.value != INVALID_SOCKET, "Couldn't create a loopback listener");
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        check(bind(listener_.value, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0 &&
              listen(listener_.value, 1) == 0, "Couldn't open a loopback listener");
        int length = sizeof(addr);
        check(getsockname(listener_.value, reinterpret_cast<sockaddr*>(&addr), &length) == 0, "Couldn't read loopback port");
        origin_ = L"http://127.0.0.1:" + std::to_wstring(ntohs(addr.sin_port));
        worker_ = std::jthread([this, exchanges = std::move(exchanges)](std::stop_token stop) {
            for (const auto& exchange : exchanges) {
                Socket client{accept_client(stop, exchange.accept_timeout)};
                if (client.value == INVALID_SOCKET) return;
                DWORD milliseconds = 1200;
                setsockopt(client.value, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&milliseconds), sizeof(milliseconds));
                const auto request = read_request(client.value);
                if (exchange.verify && !exchange.verify(request)) return;
                ++seen_;
                exchange.handle(client.value);
            }
        });
    }

    const std::wstring& origin() const { return origin_; }
    size_t request_count() const { return seen_; }
    bool request_received() const { return request_count() != 0; }
    void join() { if (worker_.joinable()) worker_.join(); }

private:
    SOCKET accept_client(std::stop_token stop, std::chrono::seconds accept_timeout) const {
        constexpr auto poll = std::chrono::milliseconds{50};
        for (auto remaining = accept_timeout / poll; remaining > 0 && !stop.stop_requested(); --remaining) {
            fd_set ready{};
            FD_SET(listener_.value, &ready);
            timeval timeout{0, static_cast<long>(poll.count() * 1000)};
            const auto found = select(0, &ready, nullptr, nullptr, &timeout);
            if (found == SOCKET_ERROR) break;
            if (found > 0 && !stop.stop_requested()) return accept(listener_.value, nullptr, nullptr);
        }
        return INVALID_SOCKET;
    }

    Socket listener_;
    std::wstring origin_;
    std::atomic<size_t> seen_{};
    std::jthread worker_;
};

} // namespace wsnip::tests
