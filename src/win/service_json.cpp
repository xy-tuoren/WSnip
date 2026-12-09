#include "win/service_json.hpp"

#include <limits>

namespace wsnip::win {

std::wstring wide(std::string_view input) {
    if (input.empty() || input.size() > std::numeric_limits<int>::max()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()), nullptr, 0);
    if (!length) return {};
    std::wstring result(length, L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()), result.data(), length)) return {};
    return result;
}

std::string quote_json_utf8(std::string_view input) {
    constexpr auto hex = "0123456789abcdef";
    std::string output = "\"";
    for (const unsigned char c : input) {
        if (c == '\\' || c == '"') { output += '\\'; output += static_cast<char>(c); }
        else if (c < 0x20) { output += "\\u00"; output += hex[c >> 4]; output += hex[c & 15]; }
        else output += static_cast<char>(c);
    }
    output += '"';
    return output;
}

std::wstring json_string(json::IJsonObject& object, std::wstring_view name) {
    const HString key(name);
    HString value;
    return SUCCEEDED(object.GetNamedString(key.value, &value.value)) ? value.str() : std::wstring{};
}

ComPtr<json::IJsonObject> json_object(json::IJsonObject& object, std::wstring_view name) {
    const HString key(name);
    ComPtr<json::IJsonObject> value;
    object.GetNamedObject(key.value, &value);
    return value;
}

ComPtr<json::IJsonArray> json_array(json::IJsonObject& object, std::wstring_view name) {
    const HString key(name);
    ComPtr<json::IJsonArray> array;
    if (FAILED(object.GetNamedArray(key.value, &array))) return {};
    return array;
}

bool array_size(const ComPtr<json::IJsonArray>& array, UINT32& size) {
    ComPtr<ABI::Windows::Foundation::Collections::IVector<json::IJsonValue*>> items;
    return array && SUCCEEDED(array.As(&items)) && SUCCEEDED(items->get_Size(&size));
}

ComPtr<json::IJsonValueStatics> service_json_factory() {
    const HString type(L"Windows.Data.Json.JsonValue");
    ComPtr<json::IJsonValueStatics> factory;
    RoGetActivationFactory(type.value, IID_PPV_ARGS(&factory));
    return factory;
}

ComPtr<json::IJsonValue> parse_json_value(json::IJsonValueStatics& factory, std::wstring_view text) {
    const HString input(text);
    ComPtr<json::IJsonValue> parsed;
    boolean valid{};
    if (!input.value || FAILED(factory.TryParse(input.value, &parsed, &valid)) || !valid) return {};
    return parsed;
}

ComPtr<json::IJsonObject> parse_json_object(json::IJsonValueStatics& factory, std::wstring_view text) {
    const auto parsed = parse_json_value(factory, text);
    ComPtr<json::IJsonObject> object;
    if (!parsed || FAILED(parsed->GetObject(&object))) return {};
    return object;
}

} // namespace wsnip::win
