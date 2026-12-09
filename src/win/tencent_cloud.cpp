#include "win/tencent_cloud.hpp"

#include "win/service_sha256.hpp"

namespace wsnip::win {
namespace {
void append_ascii(std::wstring& text, std::string_view ascii) { text.append(ascii.begin(), ascii.end()); }
} // namespace

bool tencent_cloud_headers(TencentCloudOperation operation, std::string_view host,
                           std::wstring_view account, std::wstring_view secret, std::wstring_view region,
                           std::string_view body, std::time_t now, std::wstring& headers) {
    constexpr auto content_type = "application/json; charset=utf-8";
    constexpr auto signed_headers = "content-type;host";
    std::tm utc{};
    if (gmtime_s(&utc, &now) != 0) return false;
    char date[11]{};
    if (std::strftime(date, sizeof(date), "%Y-%m-%d", &utc) != 10) return false;
    const auto timestamp = std::to_string(now);
    Sha256 sha, hmac(true);
    ShaDigest body_digest, request_digest, date_key, service_key, signing_key, signature;
    if (!sha.hash(body, body_digest)) return false;
    auto canonical = std::string("POST\n/\n\ncontent-type:") + content_type + "\nhost:";
    canonical.append(host).append("\n\n").append(signed_headers).append("\n").append(body_digest.hex());
    if (!sha.hash(canonical, request_digest)) return false;
    auto scope = std::string(date) + '/';
    scope.append(operation.service).append("/tc3_request");
    const auto sign = "TC3-HMAC-SHA256\n" + timestamp + "\n" + scope + "\n" + request_digest.hex();
    struct SecretBytes {
        std::string value;
        ~SecretBytes() { SecureZeroMemory(value.data(), value.size()); }
    } key;
    key.value.reserve(3 + secret.size());
    key.value = "TC3";
    key.value.append(secret.begin(), secret.end());
    if (!hmac.hash(date, date_key, reinterpret_cast<const UCHAR*>(key.value.data()), static_cast<ULONG>(key.value.size())) ||
        !hmac.hash(operation.service, service_key, date_key.bytes.data(), static_cast<ULONG>(date_key.bytes.size())) ||
        !hmac.hash("tc3_request", signing_key, service_key.bytes.data(), static_cast<ULONG>(service_key.bytes.size())) ||
        !hmac.hash(sign, signature, signing_key.bytes.data(), static_cast<ULONG>(signing_key.bytes.size()))) return false;

    headers.clear();
    headers.reserve(260 + account.size() + host.size() + region.size());
    headers = L"Content-Type: ";
    append_ascii(headers, content_type);
    headers.append(L"\r\nX-TC-Action: ").append(operation.action).append(L"\r\nX-TC-Version: ").append(operation.version);
    headers.append(L"\r\nX-TC-Timestamp: ");
    append_ascii(headers, timestamp);
    headers.append(L"\r\nX-TC-Region: ").append(region.empty() ? L"ap-guangzhou" : region);
    headers.append(L"\r\nAuthorization: TC3-HMAC-SHA256 Credential=").append(account).push_back(L'/');
    append_ascii(headers, scope);
    headers.append(L", SignedHeaders=");
    append_ascii(headers, signed_headers);
    headers.append(L", Signature=");
    append_ascii(headers, signature.hex());
    headers += L"\r\n";
    return true;
}

} // namespace wsnip::win
