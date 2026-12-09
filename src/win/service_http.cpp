#include "win/service_http.hpp"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <limits>
#include <span>
#include <utility>

namespace wsnip::win {

ServiceUrl parse_service_url(std::wstring_view value) {
    if (value.empty() || value.size() > service_url_limit ||
        std::ranges::any_of(value, [](wchar_t ch) { return ch <= 0x20 || ch == 0x7f || ch == L'#' || ch == L'\\'; })) return {};
    URL_COMPONENTSW info{};
    info.dwStructSize = sizeof(info);
    info.dwHostNameLength = info.dwUrlPathLength = info.dwExtraInfoLength = info.dwUserNameLength = info.dwPasswordLength = DWORD(-1);
    if (!WinHttpCrackUrl(value.data(), static_cast<DWORD>(value.size()), 0, &info) || !info.dwHostNameLength ||
        info.dwUserNameLength || info.dwPasswordLength) return {};
    std::wstring host(info.lpszHostName, info.dwHostNameLength);
    const bool local = _wcsicmp(host.c_str(), L"localhost") == 0 || host == L"127.0.0.1" || host == L"[::1]" || host == L"::1";
    const bool secure = info.nScheme == INTERNET_SCHEME_HTTPS;
    if (!secure && (!local || info.nScheme != INTERNET_SCHEME_HTTP)) return {};
    std::wstring path = info.dwUrlPathLength ? std::wstring(info.lpszUrlPath, info.dwUrlPathLength) : L"/";
    if (info.dwExtraInfoLength) path.append(info.lpszExtraInfo, info.dwExtraInfoLength);
    return {std::move(host), std::move(path), info.nPort, secure, local};
}

void form_field(std::string& body, std::string_view key, std::string_view value) {
    if (!body.empty()) body += '&';
    body.append(key).append("=");
    constexpr auto hex = "0123456789ABCDEF";
    for (unsigned char ch : value) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
            ch == '-' || ch == '_' || ch == '.' || ch == '~') body += static_cast<char>(ch);
        else { body += '%'; body += hex[ch >> 4]; body += hex[ch & 15]; }
    }
}

namespace {
struct HttpHandle {
    HINTERNET value{};
    ~HttpHandle() { if (value) WinHttpCloseHandle(value); }
};

struct Event {
    HANDLE value{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    ~Event() { if (value) CloseHandle(value); }
};

// One WinHTTP operation is in flight at a time. The callback owns no UI state,
// and the worker keeps the request buffer alive until HANDLE_CLOSING arrives.
class HttpRequest {
public:
    explicit HttpRequest(HINTERNET handle) : handle_(handle) {}
    ~HttpRequest() {
        if (handle_) WinHttpCloseHandle(handle_);
        if (listening_) WaitForSingleObject(closed_.value, INFINITE);
    }

    bool begin() {
        if (!handle_ || !done_.value || !closed_.value || !canceled_.value) return false;
        DWORD_PTR context = reinterpret_cast<DWORD_PTR>(this);
        if (!WinHttpSetOption(handle_, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context))) return false;
        listening_ = WinHttpSetStatusCallback(handle_, notify, WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES,
                                               0) != WINHTTP_INVALID_STATUS_CALLBACK;
        return listening_;
    }

    HANDLE cancel_event() const { return canceled_.value; }
    bool send(std::wstring_view headers, std::string& body) {
        ResetEvent(done_.value);
        return WinHttpSendRequest(handle_, headers.data(), static_cast<DWORD>(headers.size()), body.data(),
            static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), reinterpret_cast<DWORD_PTR>(this)) &&
            wait(WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE);
    }
    bool receive() {
        ResetEvent(done_.value);
        return WinHttpReceiveResponse(handle_, nullptr) && wait(WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE);
    }
    unsigned status() const {
        DWORD code{}, size = sizeof(code);
        WinHttpQueryHeaders(handle_, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &size, nullptr);
        return code;
    }
    template<size_t Limit>
    std::wstring header(DWORD query) const {
        std::array<wchar_t, Limit> value{};
        DWORD size = sizeof(value);
        if (!WinHttpQueryHeaders(handle_, query, nullptr, value.data(), &size, nullptr)) return {};
        return {value.data(), size / sizeof(wchar_t)};
    }
    bool streaming() const {
        std::array<wchar_t, 128> content_type{};
        DWORD size = sizeof(content_type);
        if (!WinHttpQueryHeaders(handle_, WINHTTP_QUERY_CONTENT_TYPE, nullptr, content_type.data(), &size, nullptr)) return false;
        const std::wstring_view type(content_type.data());
        const auto media_type = type.substr(0, type.find_first_of(L"; \t"));
        constexpr std::wstring_view event_stream = L"text/event-stream";
        return CompareStringOrdinal(media_type.data(), static_cast<int>(media_type.size()), event_stream.data(),
                                    static_cast<int>(event_stream.size()), TRUE) == CSTR_EQUAL;
    }
    bool read(std::span<char> buffer, DWORD& count) {
        ResetEvent(done_.value);
        if (!WinHttpQueryDataAvailable(handle_, nullptr) || !wait(WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE)) return false;
        const auto available = received_.load(std::memory_order_relaxed);
        if (available == 0) { count = 0; return true; }
        const auto amount = std::min(available, static_cast<DWORD>(buffer.size()));
        ResetEvent(done_.value);
        if (!WinHttpReadData(handle_, buffer.data(), amount, nullptr) || !wait(WINHTTP_CALLBACK_STATUS_READ_COMPLETE)) return false;
        count = received_.load(std::memory_order_relaxed);
        return true;
    }

private:
    bool wait(DWORD expected) {
        const HANDLE events[] = {canceled_.value, done_.value};
        const auto now = GetTickCount64();
        if (now >= deadline_) return false;
        if (WaitForMultipleObjects(2, events, FALSE, static_cast<DWORD>(deadline_ - now)) != WAIT_OBJECT_0 + 1) return false;
        return status_.load(std::memory_order_acquire) == expected;
    }

    static void CALLBACK notify(HINTERNET, DWORD_PTR context, DWORD status, LPVOID information, DWORD length) {
        if (!context) return;
        auto& self = *reinterpret_cast<HttpRequest*>(context);
        if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
            SetEvent(self.closed_.value);
        } else if (status != WINHTTP_CALLBACK_STATUS_HANDLE_CREATED) {
            const DWORD bytes = status == WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE && information && length == sizeof(DWORD)
                ? *static_cast<const DWORD*>(information) : length;
            self.received_.store(bytes, std::memory_order_relaxed);
            self.status_.store(status, std::memory_order_release);
            SetEvent(self.done_.value);
        }
    }

    HINTERNET handle_{};
    Event done_, closed_, canceled_;
    ULONGLONG deadline_{GetTickCount64() + 60000};
    std::atomic<DWORD> status_{}, received_{};
    bool listening_{};
};

HttpPost request_service(const wchar_t* method, const wchar_t* agent, const ServiceUrl& url,
                         std::wstring_view headers, std::string& body, size_t byte_limit,
                         std::stop_token stop, const HttpChunk& receive, int receive_timeout_ms,
                         HttpGet* headers_out = nullptr) {
    if (stop.stop_requested()) return {{ServiceStatus::Canceled}};
    if (url.host.empty() || body.size() > std::numeric_limits<DWORD>::max()) return {{ServiceStatus::InvalidProfile}};
    HttpHandle session{WinHttpOpen(agent, url.local ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC)};
    if (!session.value || !WinHttpSetTimeouts(session.value, 5000, 5000, 5000, receive_timeout_ms)) return {};
    HttpHandle server{WinHttpConnect(session.value, url.host.c_str(), url.port, 0)};
    if (!server.value) return {};
    HttpHandle native{WinHttpOpenRequest(server.value, method, url.path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES, url.secure ? WINHTTP_FLAG_SECURE : 0)};
    DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    if (!native.value || !WinHttpSetOption(native.value, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled))) return {};
    std::array<char, 8192> buffer{};
    HttpRequest request(std::exchange(native.value, nullptr));
    if (!request.begin()) return {};
    std::stop_callback cancel(stop, [event = request.cancel_event()] { SetEvent(event); });
    const auto network_result = [&] { return HttpPost{{stop.stop_requested() ? ServiceStatus::Canceled : ServiceStatus::Network}}; };
    if (stop.stop_requested() || !request.send(headers, body) || !request.receive()) return network_result();
    const auto code = request.status();
    if (code < 200 || code >= 300) {
        if (headers_out && code >= 300 && code < 400 && code != 304)
            headers_out->location = request.header<service_url_limit + 1>(WINHTTP_QUERY_LOCATION);
        return {{ServiceStatus::HttpError, code}};
    }
    if (headers_out) headers_out->etag = request.header<256>(WINHTTP_QUERY_ETAG);
    const bool stream = request.streaming();
    size_t total = 0;
    for (;;) {
        DWORD count{};
        if (stop.stop_requested() || !request.read(buffer, count)) return network_result();
        if (!count) break;
        if (count > byte_limit - total) return {{ServiceStatus::Limit}};
        total += count;
        if (!receive({buffer.data(), count}, stream)) break;
    }
    return {{stop.stop_requested() ? ServiceStatus::Canceled : ServiceStatus::Complete, code}, stream};
}

} // namespace

HttpPost post_service(const ServiceUrl& url, std::wstring_view headers, std::string& body, size_t byte_limit,
                      std::stop_token stop, const HttpChunk& receive, int receive_timeout_ms) {
    return request_service(L"POST", L"WSnip/1.0", url, headers, body, byte_limit, stop, receive, receive_timeout_ms);
}

HttpGet get_service(const ServiceUrl& url, std::wstring_view headers, size_t byte_limit, std::stop_token stop) {
    HttpGet response;
    std::string empty;
    response.result = request_service(L"GET", L"WSnip", url, headers, empty, byte_limit, stop,
        [&](std::string_view chunk, bool) { response.body.append(chunk); return true; }, 5000, &response).result;
    return response;
}

} // namespace wsnip::win
