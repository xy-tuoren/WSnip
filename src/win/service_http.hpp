#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <stop_token>
#include <string>
#include <string_view>

namespace wsnip::win {

enum class ServiceStatus { Complete, Canceled, Disabled, InvalidProfile, Network, HttpError, InvalidResponse, Limit, OfflineUnavailable, UnsupportedLanguage };
struct ServiceResult {
    ServiceStatus status{ServiceStatus::Network};
    unsigned http_status{};
};

inline constexpr int service_url_limit = 2048;
struct ServiceUrl {
    std::wstring host, path;
    uint16_t port{};
    bool secure{}, local{};
};

ServiceUrl parse_service_url(std::wstring_view url);
void form_field(std::string& body, std::string_view key, std::string_view value);

struct HttpPost {
    ServiceResult result;
    bool streaming{};
};

// Returns false after a final response event or invalid payload to end the read early.
using HttpChunk = std::function<bool(std::string_view bytes, bool event_stream)>;
HttpPost post_service(const ServiceUrl& url, std::wstring_view headers, std::string& body, size_t byte_limit,
                      std::stop_token stop, const HttpChunk& receive, int receive_timeout_ms = 15'000);

struct HttpGet {
    ServiceResult result;
    std::string body;
    std::wstring etag, location;
};

HttpGet get_service(const ServiceUrl& url, std::wstring_view headers, size_t byte_limit, std::stop_token stop);

} // namespace wsnip::win
