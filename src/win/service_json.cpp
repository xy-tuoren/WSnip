#include "win/service_json.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace wsnip::win {

std::wstring wide(std::string_view input) {
    if (input.empty() || input.size() > std::numeric_limits<int>::max()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()), nullptr, 0);
    if (!length) return {};
    std::wstring result(length, L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()), result.data(), length)) return {};
    return result;
}

std::string utf8_from_wide(std::wstring_view input) {
    if (input.empty() || input.size() > std::numeric_limits<int>::max()) return {};
    const auto length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()),
                                            nullptr, 0, nullptr, nullptr);
    if (!length) return {};
    std::string result(length, '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()), result.data(),
                             length, nullptr, nullptr)) return {};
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

namespace {
bool token_char(wchar_t ch) {
    constexpr std::wstring_view punctuation = L"!#$%&'*+-.^_`|~";
    return (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') ||
        (ch >= L'0' && ch <= L'9') || punctuation.find(ch) != punctuation.npos;
}

bool split_path(std::wstring_view path, std::vector<std::wstring_view>& parts) {
    constexpr std::wstring_view whitespace = L" \t\r\n";
    const auto first = path.find_first_not_of(whitespace);
    if (first == path.npos) return true;
    path = path.substr(first, path.find_last_not_of(whitespace) - first + 1);
    while (!path.empty()) {
        const auto end = path.find(L'.');
        const auto part = path.substr(0, end);
        if (part.empty() || parts.size() >= 32) return false;
        parts.push_back(part);
        if (end == path.npos) return true;
        path.remove_prefix(end + 1);
        if (path.empty()) return false;
    }
    return true;
}

std::optional<UINT32> array_index(std::wstring_view part) {
    UINT32 index = 0;
    for (const auto ch : part) {
        if (ch < L'0' || ch > L'9') return std::nullopt;
        const auto digit = static_cast<UINT32>(ch - L'0');
        if (index > (std::numeric_limits<UINT32>::max() - digit) / 10) return std::nullopt;
        index = index * 10 + digit;
    }
    return index;
}

bool visit_string(const HString& text, const std::function<bool(std::wstring_view)>& visit) {
    UINT32 length{};
    const auto* chars = WindowsGetStringRawBuffer(text.value, &length);
    return visit({chars, length});
}

bool walk_text(json::IJsonValue& node, std::span<const std::wstring_view> path,
               const std::function<bool(std::wstring_view)>& visit, bool strict) {
    json::JsonValueType type{};
    if (FAILED(node.get_ValueType(&type))) return !strict;
    if (path.empty() && type == json::JsonValueType_String) {
        HString text;
        if (FAILED(node.GetString(&text.value))) return !strict;
        return visit_string(text, visit);
    }
    if (type == json::JsonValueType_Array) {
        ComPtr<json::IJsonArray> array;
        ComPtr<ABI::Windows::Foundation::Collections::IVector<json::IJsonValue*>> values;
        UINT32 size{};
        if (FAILED(node.GetArray(&array)) || !array || FAILED(array.As(&values)) || FAILED(values->get_Size(&size))) return !strict;
        if (path.empty()) {
            for (UINT32 i = 0; i < size; ++i) {
                HString text;
                if (FAILED(array->GetStringAt(i, &text.value))) {
                    if (strict) return false;
                } else if (!visit_string(text, visit)) return false;
            }
            return true;
        }
        const auto select = [&](UINT32 index) {
            ComPtr<json::IJsonValue> element;
            if (FAILED(values->GetAt(index, &element)) || !element) return !strict;
            return walk_text(*element.Get(), path.subspan(1), visit, strict);
        };
        if (path.front() == L"*") {
            for (UINT32 i = 0; i < size; ++i) if (!select(i)) return false;
            return true;
        }
        const auto index = array_index(path.front());
        return index && *index < size ? select(*index) : !strict;
    }
    if (type != json::JsonValueType_Object || path.empty()) return !strict;
    ComPtr<json::IJsonObject> object;
    if (FAILED(node.GetObject(&object)) || !object) return !strict;
    ComPtr<json::IJsonValue> value;
    const HString key(path.front());
    if (FAILED(object->GetNamedValue(key.value, &value)) || !value) return !strict;
    return walk_text(*value.Get(), path.subspan(1), visit, strict);
}
} // namespace

bool append_json_service_headers(json::IJsonValueStatics& factory, std::wstring_view text, std::wstring& output,
                                 std::wstring_view default_content_type, std::wstring_view default_accept) {
    namespace collections = ABI::Windows::Foundation::Collections;
    using JsonEntry = collections::IKeyValuePair<HSTRING, json::IJsonValue*>;
    const auto object = parse_json_object(factory, text);
    ComPtr<collections::IIterable<JsonEntry*>> pairs;
    ComPtr<collections::IIterator<JsonEntry*>> iterator;
    if (!object || FAILED(object.As(&pairs)) || FAILED(pairs->First(&iterator)) || !iterator) return false;
    boolean more{};
    if (FAILED(iterator->get_HasCurrent(&more))) return false;

    // Windows.Data.Json keeps only the last value for identical keys,
    // even when one spelling uses a Unicode escape. In this flat object
    // every value must be a string, so each unquoted colon names a field.
    size_t fields = 0;
    bool quoted = false;
    for (size_t i = 0; i < text.size(); ++i) {
        if (quoted && text[i] == L'\\') ++i;
        else if (text[i] == L'"') quoted = !quoted;
        else if (!quoted && text[i] == L':') ++fields;
    }

    constexpr std::array<std::wstring_view, 11> reserved{
        L"connection", L"content-length", L"expect", L"host", L"keep-alive", L"proxy-authorization",
        L"proxy-connection", L"te", L"trailer", L"transfer-encoding", L"upgrade"
    };
    output.reserve(output.size() + text.size() + default_content_type.size() + default_accept.size() + 32);
    std::vector<std::wstring> names;
    while (more) {
        ComPtr<JsonEntry> pair;
        ComPtr<json::IJsonValue> field;
        HString name, value;
        if (FAILED(iterator->get_Current(&pair)) || !pair || FAILED(pair->get_Key(&name.value)) ||
            FAILED(pair->get_Value(&field)) || !field || FAILED(field->GetString(&value.value))) return false;
        auto header = name.str();
        UINT32 length{};
        const auto* raw = WindowsGetStringRawBuffer(value.value, &length);
        const std::wstring_view content(raw, length);
        if (header.empty() || !std::ranges::all_of(header, token_char) ||
            !std::ranges::all_of(content, [](wchar_t ch) { return ch == L'\t' || (ch >= L' ' && ch <= L'~'); })) return false;
        for (auto& ch : header) if (ch >= L'A' && ch <= L'Z') ch += L'a' - L'A';
        if (std::ranges::find(reserved, header) != reserved.end() || std::ranges::find(names, header) != names.end()) return false;
        output.append(header).append(L": ").append(content).append(L"\r\n");
        names.push_back(std::move(header));
        if (FAILED(iterator->MoveNext(&more))) return false;
    }
    if (fields != names.size()) return false;
    if (!default_content_type.empty() && std::ranges::find(names, L"content-type") == names.end())
        output.append(L"Content-Type: ").append(default_content_type).append(L"\r\n");
    if (!default_accept.empty() && std::ranges::find(names, L"accept") == names.end())
        output.append(L"Accept: ").append(default_accept).append(L"\r\n");
    return true;
}

bool valid_json_text_path(std::wstring_view path) {
    std::vector<std::wstring_view> parts;
    return split_path(path, parts);
}

bool visit_json_text(json::IJsonValue& node, std::wstring_view path, const std::function<bool(std::wstring_view)>& visit, bool strict) {
    std::vector<std::wstring_view> parts;
    return split_path(path, parts) && walk_text(node, parts, visit, strict);
}

} // namespace wsnip::win
