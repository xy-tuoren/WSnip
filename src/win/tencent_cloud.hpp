#pragma once

#include <ctime>
#include <string>
#include <string_view>

namespace wsnip::win {

struct TencentCloudOperation {
    std::string_view service;
    std::wstring_view action, version;
};

// Sign a JSON POST to the root path according to Tencent Cloud API 3.0.
bool tencent_cloud_headers(TencentCloudOperation operation, std::string_view host,
                           std::wstring_view account, std::wstring_view secret, std::wstring_view region,
                           std::string_view body, std::time_t now, std::wstring& headers);

} // namespace wsnip::win
