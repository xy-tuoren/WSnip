#pragma once

#include <windows.h>
#include <roapi.h>
#include <windows.data.json.h>
#include <winstring.h>
#include <wrl/client.h>

#include <functional>
#include <string>
#include <string_view>

namespace wsnip::win {

using Microsoft::WRL::ComPtr;
namespace json = ABI::Windows::Data::Json;

struct JsonApartment {
    JsonApartment() = default;
    JsonApartment(const JsonApartment&) = delete;
    JsonApartment& operator=(const JsonApartment&) = delete;
    ~JsonApartment() { if (SUCCEEDED(status_)) RoUninitialize(); }
    bool available() const { return SUCCEEDED(status_) || status_ == RPC_E_CHANGED_MODE; }

private:
    HRESULT status_{RoInitialize(RO_INIT_MULTITHREADED)};
};

struct HString {
    HSTRING value{};
    HString() = default;
    explicit HString(std::wstring_view text) { WindowsCreateString(text.data(), static_cast<UINT32>(text.size()), &value); }
    HString(const HString&) = delete;
    HString& operator=(const HString&) = delete;
    ~HString() { WindowsDeleteString(value); }
    std::wstring str() const {
        UINT32 length{};
        const auto* data = WindowsGetStringRawBuffer(value, &length);
        return {data, length};
    }
};

std::wstring wide(std::string_view utf8);
std::string utf8_from_wide(std::wstring_view text);
std::string quote_json_utf8(std::string_view text);
ComPtr<json::IJsonValueStatics> service_json_factory();
ComPtr<json::IJsonValue> parse_json_value(json::IJsonValueStatics& factory, std::wstring_view text);
ComPtr<json::IJsonObject> parse_json_object(json::IJsonValueStatics& factory, std::wstring_view text);
std::wstring json_string(json::IJsonObject& object, std::wstring_view name);
ComPtr<json::IJsonObject> json_object(json::IJsonObject& object, std::wstring_view name);
ComPtr<json::IJsonArray> json_array(json::IJsonObject& object, std::wstring_view name);
bool array_size(const ComPtr<json::IJsonArray>& array, UINT32& size);
bool append_json_service_headers(json::IJsonValueStatics& factory, std::wstring_view text, std::wstring& output,
                                 std::wstring_view default_content_type, std::wstring_view default_accept = {});
bool valid_json_text_path(std::wstring_view path);
bool visit_json_text(json::IJsonValue& node, std::wstring_view path,
                     const std::function<bool(std::wstring_view)>& visit, bool strict = false);

} // namespace wsnip::win
