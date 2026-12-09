#include "win/ocr_service.hpp"

#include <objbase.h>
#include <wincrypt.h>

#include <array>
#include <cstring>
#include <vector>

namespace wsnip::win {
namespace {
constexpr auto store = L"Software\\WSnip\\OcrServices";
constexpr DWORD max_record_bytes = 32 * 1024;
constexpr wchar_t version[] = L"1";
constexpr std::array targets{L"Baidu", L"Tencent", L"Youdao", L"Custom"};
constexpr std::array labels_zh{L"百度 OCR", L"腾讯 OCR", L"有道 OCR", L"自定义 HTTP OCR"};
constexpr std::array labels_en{L"Baidu OCR", L"Tencent OCR", L"Youdao OCR", L"Custom HTTP OCR"};
static_assert(targets.size() == static_cast<size_t>(OcrService::Count));

constexpr auto fields = std::array{&OcrServiceConfig::account, &OcrServiceConfig::secret, &OcrServiceConfig::region,
                                   &OcrServiceConfig::endpoint, &OcrServiceConfig::headers, &OcrServiceConfig::body,
                                   &OcrServiceConfig::response_path};
constexpr std::array limits{ocr_account_limit, ocr_secret_limit, ocr_region_limit, service_url_limit,
                           ocr_headers_limit, ocr_template_limit, ocr_path_limit};
static_assert(limits.size() == fields.size());

const wchar_t* target(OcrService service) {
    const auto index = static_cast<size_t>(service);
    return index < targets.size() ? targets[index] : nullptr;
}

void wipe(std::wstring& value) { SecureZeroMemory(value.data(), value.size() * sizeof(wchar_t)); }

struct LocalBlob {
    DATA_BLOB blob{};
    ~LocalBlob() {
        if (!blob.pbData) return;
        SecureZeroMemory(blob.pbData, blob.cbData);
        LocalFree(blob.pbData);
    }
};

std::vector<BYTE> read_record(OcrService service) {
    const auto value = target(service);
    DWORD length{};
    if (!value || RegGetValueW(HKEY_CURRENT_USER, store, value, RRF_RT_REG_BINARY, nullptr, nullptr, &length) != ERROR_SUCCESS ||
        length <= sizeof(GUID) || length > max_record_bytes) return {};
    std::vector<BYTE> record(length);
    if (RegGetValueW(HKEY_CURRENT_USER, store, value, RRF_RT_REG_BINARY, nullptr, record.data(), &length) != ERROR_SUCCESS ||
        length <= sizeof(GUID)) return {};
    record.resize(length);
    return record;
}

GUID revision_of(const std::vector<BYTE>& record) {
    GUID revision{};
    std::memcpy(&revision, record.data(), sizeof(revision));
    return revision;
}
} // namespace

OcrServiceConfig::~OcrServiceConfig() {
    for (auto field : fields) wipe(this->*field);
}

const wchar_t* ocr_service_name(OcrService service, bool chinese) {
    const auto index = static_cast<size_t>(service);
    if (index >= labels_en.size()) return L"";
    return chinese ? labels_zh[index] : labels_en[index];
}

std::optional<OcrServiceSelection> configured_ocr_service(OcrService service) {
    const auto record = read_record(service);
    if (record.empty()) return std::nullopt;
    return OcrServiceSelection{service, revision_of(record)};
}

bool load_ocr_service_config(OcrService service, OcrServiceConfig& config, const GUID* expected_revision) {
    auto record = read_record(service);
    if (record.empty() || (expected_revision && !IsEqualGUID(revision_of(record), *expected_revision))) return false;
    DATA_BLOB encrypted{static_cast<DWORD>(record.size() - sizeof(GUID)), record.data() + sizeof(GUID)};
    LocalBlob clear;
    if (!CryptUnprotectData(&encrypted, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &clear.blob) ||
        !clear.blob.pbData || clear.blob.cbData % sizeof(wchar_t)) return false;
    std::wstring_view data(reinterpret_cast<const wchar_t*>(clear.blob.pbData), clear.blob.cbData / sizeof(wchar_t));
    const auto take = [&]() -> std::optional<std::wstring_view> {
        const auto end = data.find(L'\0');
        if (end == data.npos) return std::nullopt;
        const auto part = data.substr(0, end);
        data.remove_prefix(end + 1);
        return part;
    };
    if (take() != std::wstring_view(version)) return false;
    std::array<std::wstring_view, fields.size()> values;
    for (size_t i = 0; i < fields.size(); ++i) {
        const auto value = take();
        if (!value || value->size() > static_cast<size_t>(limits[i])) return false;
        values[i] = *value;
    }
    if (!data.empty()) return false;
    for (size_t i = 0; i < fields.size(); ++i) {
        auto& field = config.*fields[i];
        wipe(field);
        field.assign(values[i]);
    }
    return true;
}

bool save_ocr_service_config(OcrService service, const OcrServiceConfig& config) {
    const auto value = target(service);
    if (!value || !valid_ocr_service_config(service, config)) return false;
    struct ClearText {
        std::wstring value;
        ~ClearText() { wipe(value); }
    } clear;
    size_t length = std::size(version);
    for (size_t i = 0; i < fields.size(); ++i) {
        const auto& text = config.*fields[i];
        if (text.size() > static_cast<size_t>(limits[i]) || text.find(L'\0') != text.npos) return false;
        length += text.size() + 1;
    }
    clear.value.reserve(length);
    clear.value.append(version, std::size(version));
    for (auto field : fields) { clear.value += config.*field; clear.value += L'\0'; }
    DATA_BLOB plain{static_cast<DWORD>(clear.value.size() * sizeof(wchar_t)), reinterpret_cast<BYTE*>(clear.value.data())};
    LocalBlob encrypted;
    if (!CryptProtectData(&plain, L"WSnip OCR settings", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &encrypted.blob) ||
        encrypted.blob.cbData > max_record_bytes - sizeof(GUID)) return false;
    GUID revision{};
    if (FAILED(CoCreateGuid(&revision))) return false;
    std::vector<BYTE> record(sizeof(revision) + encrypted.blob.cbData);
    std::memcpy(record.data(), &revision, sizeof(revision));
    std::memcpy(record.data() + sizeof(revision), encrypted.blob.pbData, encrypted.blob.cbData);
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, store, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    const auto result = RegSetValueExW(key, value, 0, REG_BINARY, record.data(), static_cast<DWORD>(record.size()));
    RegCloseKey(key);
    return result == ERROR_SUCCESS;
}

bool clear_ocr_service_config(OcrService service) {
    const auto value = target(service);
    if (!value) return false;
    const auto result = RegDeleteKeyValueW(HKEY_CURRENT_USER, store, value);
    return result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND;
}

} // namespace wsnip::win
