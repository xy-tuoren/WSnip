#pragma once

#include "win/vision_service.hpp"

#include <optional>

namespace wsnip::win {

enum class OcrService { Baidu, Tencent, Youdao, Custom, Count };
inline constexpr int ocr_account_limit = 200;
inline constexpr int ocr_secret_limit = 1024;
inline constexpr int ocr_region_limit = 64;
inline constexpr int ocr_headers_limit = 4096;
inline constexpr int ocr_template_limit = 4096;
inline constexpr int ocr_path_limit = 256;

struct OcrServiceConfig {
    std::wstring account, secret, region;
    std::wstring endpoint, headers, body, response_path;

    OcrServiceConfig() = default;
    OcrServiceConfig(const OcrServiceConfig&) = delete;
    OcrServiceConfig& operator=(const OcrServiceConfig&) = delete;
    ~OcrServiceConfig();
};

struct OcrServiceSelection {
    OcrService service{};
    GUID revision{};
    bool operator==(const OcrServiceSelection& other) const {
        return service == other.service && IsEqualGUID(revision, other.revision);
    }
};

const wchar_t* ocr_service_name(OcrService service, bool chinese);
std::optional<OcrServiceSelection> configured_ocr_service(OcrService service);
bool load_ocr_service_config(OcrService service, OcrServiceConfig& config, const GUID* expected_revision = nullptr);
bool save_ocr_service_config(OcrService service, const OcrServiceConfig& config);
bool clear_ocr_service_config(OcrService service);
bool valid_ocr_service_config(OcrService service, const OcrServiceConfig& config);
VisionResult recognize_with_ocr_service(OcrServiceSelection selected, const Image& image, std::stop_token stop);

// Alternative destinations require explicit credentials, for protocol tests against loopback.
// The normal entry point chooses the fixed vendor hosts or the exact saved custom URL.
VisionResult request_ocr_service(OcrService service, const OcrServiceConfig& config, ServiceUrl endpoint,
                                ServiceUrl token_endpoint, const Image& image, std::stop_token stop);

} // namespace wsnip::win
