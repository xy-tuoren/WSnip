#pragma once

#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <iterator>
#include <string>
#include <string_view>

namespace wsnip::win {

// Service-specific tokens and UUIDs are printable ASCII. This does not apply
// to query text, JSON, custom authorization headers or other Unicode data.
inline bool service_token(std::wstring_view text, size_t limit = std::wstring_view::npos) {
    return !text.empty() && text.size() <= limit &&
        std::ranges::all_of(text, [](wchar_t ch) { return ch >= L'!' && ch <= L'~'; });
}

inline bool append_token_bytes(std::string& output, std::wstring_view token) {
    if (!service_token(token)) return false;
    for (const wchar_t ch : token) output.push_back(static_cast<char>(ch));
    return true;
}

inline std::string request_guid() {
    GUID id{};
    wchar_t text[39]{};
    if (FAILED(CoCreateGuid(&id)) || StringFromGUID2(id, text, static_cast<int>(std::size(text))) != 39) return {};
    std::string result;
    result.reserve(36);
    if (!append_token_bytes(result, std::wstring_view(text + 1, 36))) return {};
    return result;
}

// Append credentials directly to the reserved buffer without making a
// narrow temporary. Wipe its used bytes on both success and early return.
struct ServiceBytes {
    std::string value;
    ServiceBytes() = default;
    ServiceBytes(const ServiceBytes&) = delete;
    ServiceBytes& operator=(const ServiceBytes&) = delete;
    ~ServiceBytes() { SecureZeroMemory(value.data(), value.size()); }
};

} // namespace wsnip::win
