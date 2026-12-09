#include "win/formula_service.hpp"

#include "win/service_json.hpp"

#include <bcrypt.h>
#include <objbase.h>
#include <wincred.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <optional>
#include <utility>

namespace wsnip::win {
namespace {
constexpr auto simpletex_url = L"https://server.simpletex.cn/api/latex_ocr";
constexpr auto mathpix_url = L"https://api.mathpix.com/v3/text";
constexpr size_t response_limit = 256 * 1024;
constexpr size_t max_blob_units = formula_account_limit + 1 + formula_token_limit;
// The Windows Credential Manager limit is 5 × 512 bytes. Some headers still define the XP limit.
static_assert(max_blob_units * sizeof(wchar_t) <= 5 * 512);

struct SecureText {
    std::wstring value;
    ~SecureText() { SecureZeroMemory(value.data(), value.size() * sizeof(wchar_t)); }
};

struct SecureBytes {
    std::string value;
    ~SecureBytes() { SecureZeroMemory(value.data(), value.size()); }
};

struct Keys {
    std::wstring_view account, key;
};

const wchar_t* credential_target(FormulaService service) {
    return service == FormulaService::SimpleTex ? L"WSnip/Formula/SimpleTex" : L"WSnip/Formula/Mathpix";
}

bool valid_token(std::wstring_view value, size_t limit) {
    return !value.empty() && value.size() <= limit &&
        std::ranges::all_of(value, [](wchar_t character) { return character >= L'!' && character <= L'~'; });
}

bool valid_keys(FormulaService service, Keys keys) {
    if (!valid_token(keys.key, formula_token_limit)) return false;
    return (service == FormulaService::SimpleTex && keys.account.empty()) || valid_token(keys.account, formula_account_limit);
}

std::optional<Keys> read_keys(FormulaService service, SecureText& storage) {
    PCREDENTIALW native{};
    if (!CredReadW(credential_target(service), CRED_TYPE_GENERIC, 0, &native) || !native) return std::nullopt;
    struct Credential {
        PCREDENTIALW native;
        ~Credential() {
            if (native->CredentialBlob) SecureZeroMemory(native->CredentialBlob, native->CredentialBlobSize);
            CredFree(native);
        }
    } credential{native};
    const auto bytes = native->CredentialBlobSize;
    if (!native->CredentialBlob || bytes == 0 || bytes > max_blob_units * sizeof(wchar_t) || bytes % sizeof(wchar_t) != 0)
        return std::nullopt;
    storage.value.resize(bytes / sizeof(wchar_t));
    std::memcpy(storage.value.data(), native->CredentialBlob, bytes);
    const std::wstring_view blob(storage.value);
    const auto delimiter = blob.find(L'\0');
    if (delimiter == blob.npos) return std::nullopt;
    const Keys keys{blob.substr(0, delimiter), blob.substr(delimiter + 1)};
    return valid_keys(service, keys) ? std::optional(keys) : std::nullopt;
}

bool append_simpletex_auth(Keys keys, SecureText& headers) {
    if (keys.account.empty()) {
        headers.value += L"token: ";
        headers.value += keys.key;
        headers.value += L"\r\n";
        return true;
    }
    std::array<UCHAR, 8> seed{};
    if (BCryptGenRandom(nullptr, seed.data(), static_cast<ULONG>(seed.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) return false;
    const auto hex = [](const auto& bytes) {
        constexpr auto digits = "0123456789abcdef";
        std::string result;
        result.reserve(bytes.size() * 2);
        for (auto byte : bytes) { result += digits[byte >> 4]; result += digits[byte & 15]; }
        return result;
    };
    const auto nonce = hex(seed);
    const auto timestamp = std::to_string(std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    SecureBytes signed_data;
    auto& fields = signed_data.value;
    fields.reserve(keys.account.size() + keys.key.size() + 90);
    fields += "app-id=";
    fields.append(keys.account.begin(), keys.account.end());
    fields += "&random-str=" + nonce + "&timestamp=" + timestamp + "&secret=";
    fields.append(keys.key.begin(), keys.key.end());
    BCRYPT_ALG_HANDLE md5{};
    if (BCryptOpenAlgorithmProvider(&md5, BCRYPT_MD5_ALGORITHM, nullptr, 0) < 0) return false;
    std::array<UCHAR, 16> digest{};
    const auto hashed = BCryptHash(md5, nullptr, 0, reinterpret_cast<PUCHAR>(fields.data()), static_cast<ULONG>(fields.size()),
        digest.data(), static_cast<ULONG>(digest.size()));
    BCryptCloseAlgorithmProvider(md5, 0);
    if (hashed < 0) return false;
    headers.value += L"app-id: ";
    headers.value += keys.account;
    headers.value += L"\r\nrandom-str: " + wide(nonce) + L"\r\ntimestamp: " + wide(timestamp) + L"\r\nsign: " + wide(hex(digest)) + L"\r\n";
    return true;
}

bool make_simpletex_request(std::string_view png, Keys keys, SecureText& headers, std::string& body) {
    GUID guid{};
    wchar_t id[39]{};
    if (FAILED(CoCreateGuid(&guid)) || StringFromGUID2(guid, id, static_cast<int>(std::size(id))) != 39) return false;
    std::wstring boundary = L"WSnip-";
    boundary.append(id + 1, 36);
    const std::string ascii_boundary(boundary.begin(), boundary.end());
    headers.value.reserve(230 + std::max(keys.account.size(), keys.key.size()));
    headers.value += L"Content-Type: multipart/form-data; boundary=" + boundary + L"\r\nAccept: application/json\r\n";
    if (!append_simpletex_auth(keys, headers)) return false;
    body.reserve(png.size() + 240);
    body += "--" + ascii_boundary + "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"formula.png\"\r\nContent-Type: image/png\r\n\r\n";
    body += png;
    body += "\r\n--" + ascii_boundary + "--\r\n";
    return true;
}

void make_mathpix_request(std::string_view png, Keys keys, SecureText& headers, std::string& body) {
    headers.value.reserve(120 + keys.account.size() + keys.key.size());
    headers.value += L"Content-Type: application/json\r\nAccept: application/json\r\napp_id: ";
    headers.value += keys.account;
    headers.value += L"\r\napp_key: ";
    headers.value += keys.key;
    headers.value += L"\r\n";
    body.reserve(png.size() + 100);
    body += "{\"src\":\"data:image/png;base64,";
    body += png;
    body += "\",\"formats\":[\"latex_styled\",\"text\"],\"metadata\":{\"improve_mathpix\":false}}";
}

VisionResult decode_formula(FormulaService service, std::string_view payload) {
    if (FAILED(RoInitialize(RO_INIT_MULTITHREADED))) return {{ServiceStatus::InvalidResponse}, {}};
    struct Apartment { ~Apartment() { RoUninitialize(); } } apartment;
    const auto factory = service_json_factory();
    const auto root = factory ? parse_json_object(*factory.Get(), wide(payload)) : ComPtr<json::IJsonObject>{};
    if (!root) return {{ServiceStatus::InvalidResponse}, {}};
    std::wstring text;
    if (service == FormulaService::SimpleTex) {
        const HString field(L"status");
        boolean accepted{};
        if (SUCCEEDED(root->GetNamedBoolean(field.value, &accepted)) && !accepted) return {{ServiceStatus::InvalidResponse}, {}};
        const auto result = json_object(*root.Get(), L"res");
        if (result) text = json_string(*result.Get(), L"latex");
        if (text == L"[EMPTY]") text.clear();
    } else if (json_string(*root.Get(), L"error").empty()) {
        text = json_string(*root.Get(), L"latex_styled");
        if (text.empty()) text = json_string(*root.Get(), L"text");
    }
    return normalize_recognition_output(std::move(text), OcrMode::Formula);
}
} // namespace

const wchar_t* formula_service_name(FormulaService service) {
    return service == FormulaService::SimpleTex ? L"SimpleTex" : L"Mathpix";
}

bool formula_service_configured(FormulaService service) {
    SecureText storage;
    return read_keys(service, storage).has_value();
}

bool save_formula_credentials(FormulaService service, std::wstring_view account, std::wstring_view key) {
    if (!valid_keys(service, {account, key})) return false;
    SecureText blob;
    blob.value.reserve(account.size() + 1 + key.size());
    blob.value += account;
    blob.value += L'\0';
    blob.value += key;
    CREDENTIALW credential{};
    credential.Type = CRED_TYPE_GENERIC;
    credential.TargetName = const_cast<wchar_t*>(credential_target(service));
    credential.CredentialBlobSize = static_cast<DWORD>(blob.value.size() * sizeof(wchar_t));
    credential.CredentialBlob = reinterpret_cast<LPBYTE>(blob.value.data());
    credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
    credential.UserName = const_cast<wchar_t*>(L"WSnip");
    return CredWriteW(&credential, 0) != FALSE;
}

bool clear_formula_credentials(FormulaService service) {
    return CredDeleteW(credential_target(service), CRED_TYPE_GENERIC, 0) || GetLastError() == ERROR_NOT_FOUND;
}

VisionResult recognize_with_formula_service(FormulaService service, const Image& image, std::stop_token stop) {
    if (stop.stop_requested()) return {{ServiceStatus::Canceled}, {}};
    SecureText storage;
    const auto keys = read_keys(service, storage);
    if (!keys) return {{ServiceStatus::Disabled}, {}};
    const auto endpoint = service == FormulaService::SimpleTex ? simpletex_url : mathpix_url;
    return request_formula(service, parse_service_url(endpoint), keys->account, keys->key, image, stop);
}

VisionResult request_formula(FormulaService service, const ServiceUrl& url, std::wstring_view account,
                             std::wstring_view key, const Image& image, std::stop_token stop) {
    if (stop.stop_requested()) return {{ServiceStatus::Canceled}, {}};
    const Keys keys{account, key};
    if ((!url.secure && !url.local) || !valid_keys(service, keys)) return {{ServiceStatus::InvalidProfile}, {}};
    const bool simpletex = service == FormulaService::SimpleTex;
    const auto png = encode_recognition_png(image, simpletex ? UploadPng::Binary : UploadPng::Base64, stop);
    if (stop.stop_requested()) return {{ServiceStatus::Canceled}, {}};
    if (png.empty()) return {{ServiceStatus::Limit}, {}};
    SecureText headers;
    std::string body;
    if (simpletex) {
        if (!make_simpletex_request(png, keys, headers, body)) return {};
    } else make_mathpix_request(png, keys, headers, body);
    std::string response;
    const auto received = post_service(url, headers.value, body, response_limit, stop, [&](std::string_view chunk, bool stream) {
        if (stream) return false;
        response += chunk;
        return true;
    }, 30'000);
    if (received.result.status != ServiceStatus::Complete) return {received.result, {}};
    if (received.streaming) return {{ServiceStatus::InvalidResponse}, {}};
    return decode_formula(service, response);
}

} // namespace wsnip::win
