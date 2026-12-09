#include "win/ocr_service.hpp"

#include "win/ocr_service_json.hpp"

#include <bcrypt.h>
#include <objbase.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <ctime>
#include <utility>

namespace wsnip::win {
namespace {
constexpr auto baidu_url = L"https://aip.baidubce.com/rest/2.0/ocr/v1/accurate_basic";
constexpr auto baidu_token_url = L"https://aip.baidubce.com/oauth/2.0/token";
constexpr auto tencent_url = L"https://ocr.tencentcloudapi.com/";
constexpr auto youdao_url = L"https://openapi.youdao.com/ocrapi";
constexpr auto form_header = L"Content-Type: application/x-www-form-urlencoded\r\n";
constexpr auto image_base64 = L"{{image_base64}}";
constexpr auto image_data_uri = L"{{image_data_uri}}";
constexpr auto default_body = L"{\"base64\":\"{{image_base64}}\"}";
constexpr size_t response_limit = 512 * 1024;
constexpr size_t baidu_token_limit = 4096;

struct SecretHeaders {
    std::wstring value;
    ~SecretHeaders() { SecureZeroMemory(value.data(), value.size() * sizeof(wchar_t)); }
};

struct SecretText {
    std::string value;
    ~SecretText() { SecureZeroMemory(value.data(), value.size()); }
};

struct ShaDigest {
    std::array<UCHAR, 32> bytes{};
    ~ShaDigest() { SecureZeroMemory(bytes.data(), bytes.size()); }
    std::string hex() const {
        constexpr auto digits = "0123456789abcdef";
        std::string out;
        out.reserve(bytes.size() * 2);
        for (const auto byte : bytes) {
            out += digits[byte >> 4];
            out += digits[byte & 15];
        }
        return out;
    }
};

class Sha256 {
public:
    explicit Sha256(bool keyed = false) {
        if (BCryptOpenAlgorithmProvider(&handle_, BCRYPT_SHA256_ALGORITHM, nullptr, keyed ? BCRYPT_ALG_HANDLE_HMAC_FLAG : 0) < 0)
            handle_ = nullptr;
    }
    ~Sha256() { if (handle_) BCryptCloseAlgorithmProvider(handle_, 0); }
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;
    bool hash(std::string_view text, ShaDigest& out, const UCHAR* key = nullptr, ULONG key_size = 0) const {
        return handle_ && BCryptHash(handle_, const_cast<UCHAR*>(key), key_size,
            reinterpret_cast<UCHAR*>(const_cast<char*>(text.data())), static_cast<ULONG>(text.size()),
            out.bytes.data(), static_cast<ULONG>(out.bytes.size())) >= 0;
    }
private:
    BCRYPT_ALG_HANDLE handle_{};
};

bool token(std::wstring_view text, size_t limit) {
    return !text.empty() && text.size() <= limit &&
        std::ranges::all_of(text, [](wchar_t ch) { return ch >= L'!' && ch <= L'~'; });
}

std::string utf8(std::wstring_view text) {
    if (text.empty()) return {};
    const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (!count) return {};
    std::string bytes(count, '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), bytes.data(), count, nullptr, nullptr)) return {};
    return bytes;
}

// The vendor form fields are ASCII credentials, URL tokens and Base64.
template<class String, class View>
void append_encoded(String& output, View value) {
    constexpr auto digits = "0123456789ABCDEF";
    using Char = typename String::value_type;
    for (const auto ch : value) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
            ch == '-' || ch == '_' || ch == '.' || ch == '~') output += static_cast<Char>(ch);
        else {
            output += static_cast<Char>('%');
            output += static_cast<Char>(digits[(ch >> 4) & 15]);
            output += static_cast<Char>(digits[ch & 15]);
        }
    }
}

ServiceResult post_ocr(const ServiceUrl& url, std::wstring_view headers, std::string& body, size_t limit,
                       std::stop_token stop, std::string& response) {
    const auto posted = post_service(url, headers, body, limit, stop, [&](std::string_view chunk, bool stream) {
        if (stream) return false;
        response += chunk;
        return true;
    }, 25'000);
    if (posted.result.status == ServiceStatus::Complete && posted.streaming) return {ServiceStatus::InvalidResponse};
    return posted.result;
}

ServiceResult baidu_authorize(const OcrServiceConfig& config, ServiceUrl url, std::stop_token stop, SecretHeaders& access) {
    // Keep URL credentials scoped to the fixed HTTPS token host (or explicit loopback in tests).
    url.path.reserve(url.path.size() + 61 + (config.account.size() + config.secret.size()) * 3);
    url.path += L"?grant_type=client_credentials&client_id=";
    append_encoded(url.path, config.account);
    url.path += L"&client_secret=";
    append_encoded(url.path, config.secret);
    SecretText response;
    std::string body;
    const auto result = post_ocr(url, form_header, body, 32 * 1024, stop, response.value);
    SecureZeroMemory(url.path.data(), url.path.size() * sizeof(wchar_t));
    if (result.status != ServiceStatus::Complete) return result;
    const auto factory = service_json_factory();
    SecretHeaders decoded{wide(response.value)};
    const auto root = factory ? parse_json_object(*factory.Get(), decoded.value) : nullptr;
    if (!root) return {ServiceStatus::InvalidResponse};
    access.value = json_string(*root.Get(), L"access_token");
    return {token(access.value, baidu_token_limit) ? ServiceStatus::Complete : ServiceStatus::InvalidResponse};
}

bool tencent_request(const OcrServiceConfig& config, std::string_view png, std::time_t now, std::wstring& headers, std::string& body) {
    constexpr auto content_type = "application/json; charset=utf-8";
    constexpr auto action = L"GeneralAccurateOCR";
    constexpr auto signed_headers = "content-type;host";
    constexpr auto host = "ocr.tencentcloudapi.com";
    std::tm utc{};
    if (gmtime_s(&utc, &now) != 0) return false;
    char date[11]{};
    if (std::strftime(date, sizeof(date), "%Y-%m-%d", &utc) != 10) return false;
    const auto timestamp = std::to_string(now);
    body.reserve(png.size() + 24);
    body = "{\"ImageBase64\":\"";
    body += png;
    body += "\"}";
    Sha256 sha, hmac(true);
    ShaDigest body_digest, request_digest, date_key, service_key, signing_key, signature;
    if (!sha.hash(body, body_digest)) return false;
    const auto canonical = std::string("POST\n/\n\ncontent-type:") + content_type + "\nhost:" + host + "\n\n" + signed_headers + "\n" + body_digest.hex();
    if (!sha.hash(canonical, request_digest)) return false;
    const auto scope = std::string(date) + "/ocr/tc3_request";
    const auto sign = "TC3-HMAC-SHA256\n" + timestamp + "\n" + scope + "\n" + request_digest.hex();
    SecretText tc3_key;
    tc3_key.value.reserve(3 + config.secret.size());
    tc3_key.value = "TC3";
    tc3_key.value.append(config.secret.begin(), config.secret.end());
    if (!hmac.hash(date, date_key, reinterpret_cast<const UCHAR*>(tc3_key.value.data()), static_cast<ULONG>(tc3_key.value.size())) ||
        !hmac.hash("ocr", service_key, date_key.bytes.data(), static_cast<ULONG>(date_key.bytes.size())) ||
        !hmac.hash("tc3_request", signing_key, service_key.bytes.data(), static_cast<ULONG>(service_key.bytes.size())) ||
        !hmac.hash(sign, signature, signing_key.bytes.data(), static_cast<ULONG>(signing_key.bytes.size()))) return false;
    headers = L"Content-Type: " + wide(content_type) + L"\r\nX-TC-Action: ";
    headers += action;
    headers += L"\r\nX-TC-Version: 2018-11-19\r\nX-TC-Timestamp: " + wide(timestamp) + L"\r\nX-TC-Region: ";
    headers += config.region.empty() ? L"ap-guangzhou" : config.region;
    headers += L"\r\nAuthorization: TC3-HMAC-SHA256 Credential=" + config.account + L"/" + wide(scope) +
        L", SignedHeaders=" + wide(signed_headers) + L", Signature=" + wide(signature.hex()) + L"\r\n";
    return true;
}

bool youdao_request(const OcrServiceConfig& config, std::string_view png, std::time_t now, std::string& body) {
    GUID nonce{};
    wchar_t guid[39]{};
    if (FAILED(CoCreateGuid(&nonce)) || StringFromGUID2(nonce, guid, static_cast<int>(std::size(guid))) != std::size(guid)) return false;
    const std::string salt(guid + 1, guid + 37);
    const auto timestamp = std::to_string(now);
    SecretText input;
    input.value.reserve(config.account.size() + config.secret.size() + 90);
    input.value.append(config.account.begin(), config.account.end());
    if (png.size() <= 20) input.value += png;
    else {
        input.value += png.substr(0, 10);
        input.value += std::to_string(png.size());
        input.value += png.substr(png.size() - 10);
    }
    input.value += salt;
    input.value += timestamp;
    input.value.append(config.secret.begin(), config.secret.end());
    Sha256 sha;
    ShaDigest signature;
    if (!sha.hash(input.value, signature)) return false;
    body = "langType=auto&detectType=10012&imageType=1&docType=json&signType=v3&appKey=";
    append_encoded(body, std::string(config.account.begin(), config.account.end()));
    body += "&salt=" + salt + "&curtime=" + timestamp + "&sign=" + signature.hex() + "&img=";
    append_encoded(body, png);
    return true;
}

std::string custom_body(std::wstring_view pattern, std::string_view png) {
    const auto base64 = utf8(image_base64);
    const auto data_uri = utf8(image_data_uri);
    const auto format = utf8(pattern.empty() ? std::wstring_view(default_body) : pattern);
    std::string body;
    size_t start = 0;
    for (;;) {
        const auto at = std::min(format.find(base64, start), format.find(data_uri, start));
        if (at == format.npos) { body.append(format.substr(start)); break; }
        const bool data = format.compare(at, data_uri.size(), data_uri) == 0;
        body.append(format, start, at - start);
        if (data) body += "data:image/png;base64,";
        body += png;
        if (body.size() > 12 * 1024 * 1024) return {};
        start = at + (data ? data_uri.size() : base64.size());
    }
    return body;
}

bool valid_transport(const ServiceUrl& url) { return !url.host.empty() && (url.secure || url.local); }
} // namespace

bool valid_ocr_service_config(OcrService service, const OcrServiceConfig& config) {
    if (service == OcrService::Custom) {
        const std::wstring_view body(config.body);
        if (config.headers.size() > ocr_headers_limit || config.body.size() > ocr_template_limit ||
            !valid_transport(parse_service_url(config.endpoint)) || !valid_ocr_response_path(config.response_path) ||
            (!body.empty() && (utf8(body).empty() || (body.find(image_base64) == body.npos && body.find(image_data_uri) == body.npos))))
            return false;
        const auto initialized = RoInitialize(RO_INIT_SINGLETHREADED);
        struct Apartment { bool owned; ~Apartment() { if (owned) RoUninitialize(); } } apartment{SUCCEEDED(initialized)};
        if (!apartment.owned && initialized != RPC_E_CHANGED_MODE) return false;
        SecretHeaders checked;
        return custom_ocr_headers(config.headers, checked.value);
    }
    if (service >= OcrService::Custom || !token(config.account, ocr_account_limit) || !token(config.secret, ocr_secret_limit)) return false;
    return service != OcrService::Tencent || (config.region.size() <= ocr_region_limit &&
        std::ranges::all_of(config.region, [](wchar_t ch) { return (ch >= L'a' && ch <= L'z') || (ch >= L'0' && ch <= L'9') || ch == L'-'; }));
}

VisionResult request_ocr_service(OcrService service, const OcrServiceConfig& config, ServiceUrl endpoint,
                                ServiceUrl token_endpoint, const Image& image, std::stop_token stop) {
    if (stop.stop_requested()) return {{ServiceStatus::Canceled}, {}};
    if (!valid_transport(endpoint) || (service == OcrService::Baidu && !valid_transport(token_endpoint)) ||
        !valid_ocr_service_config(service, config)) return {{ServiceStatus::InvalidProfile}, {}};
    const auto png = encode_recognition_png(image, UploadPng::Base64, stop, 2'600'000, 2048);
    if (stop.stop_requested()) return {{ServiceStatus::Canceled}, {}};
    if (png.empty()) return {{ServiceStatus::Limit}, {}};
    const auto initialized = RoInitialize(RO_INIT_MULTITHREADED);
    if (FAILED(initialized)) return {{ServiceStatus::InvalidResponse}, {}};
    struct Apartment { ~Apartment() { RoUninitialize(); } } apartment;
    SecretHeaders headers, access;
    SecretText body;
    const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    switch (service) {
    case OcrService::Baidu: {
        const auto result = baidu_authorize(config, std::move(token_endpoint), stop, access);
        if (result.status != ServiceStatus::Complete) return {result, {}};
        endpoint.path += L"?access_token=";
        append_encoded(endpoint.path, access.value);
        headers.value = form_header;
        body.value = "image=";
        append_encoded(body.value, std::string_view(png));
        break;
    }
    case OcrService::Tencent:
        if (!tencent_request(config, png, now, headers.value, body.value)) return {{ServiceStatus::Network}, {}};
        break;
    case OcrService::Youdao:
        headers.value = form_header;
        if (!youdao_request(config, png, now, body.value)) return {{ServiceStatus::Network}, {}};
        break;
    case OcrService::Custom:
        if (!custom_ocr_headers(config.headers, headers.value)) return {{ServiceStatus::InvalidProfile}, {}};
        body.value = custom_body(config.body, png);
        if (body.value.empty()) return {{ServiceStatus::Limit}, {}};
        break;
    default: return {{ServiceStatus::InvalidProfile}, {}};
    }
    std::string response;
    const auto received = post_ocr(endpoint, headers.value, body.value, response_limit, stop, response);
    if (service == OcrService::Baidu) SecureZeroMemory(endpoint.path.data(), endpoint.path.size() * sizeof(wchar_t));
    if (received.status != ServiceStatus::Complete) return {received, {}};
    auto text = parse_ocr_response(service, response, config.response_path);
    if (stop.stop_requested()) return {{ServiceStatus::Canceled}, {}};
    return normalize_recognition_output(std::move(text), OcrMode::Text);
}

VisionResult recognize_with_ocr_service(OcrServiceSelection selected, const Image& image, std::stop_token stop) {
    if (stop.stop_requested()) return {{ServiceStatus::Canceled}, {}};
    OcrServiceConfig config;
    if (!load_ocr_service_config(selected.service, config, &selected.revision)) return {{ServiceStatus::InvalidProfile}, {}};
    const wchar_t* url = nullptr;
    ServiceUrl token_url;
    switch (selected.service) {
    case OcrService::Baidu: url = baidu_url; token_url = parse_service_url(baidu_token_url); break;
    case OcrService::Tencent: url = tencent_url; break;
    case OcrService::Youdao: url = youdao_url; break;
    case OcrService::Custom: url = config.endpoint.c_str(); break;
    default: return {{ServiceStatus::InvalidProfile}, {}};
    }
    return request_ocr_service(selected.service, config, parse_service_url(url), std::move(token_url), image, stop);
}

} // namespace wsnip::win
