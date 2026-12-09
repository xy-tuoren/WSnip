#include "win/ocr_service_json.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <span>
#include <vector>

namespace wsnip::win {
namespace {
namespace collections = ABI::Windows::Foundation::Collections;
using JsonEntry = collections::IKeyValuePair<HSTRING, json::IJsonValue*>;
constexpr auto whitespace = L" \t\r\n";
constexpr size_t max_depth = 32;

std::wstring_view trim(std::wstring_view text) {
    const auto first = text.find_first_not_of(whitespace);
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(whitespace) - first + 1);
}

bool split_path(std::wstring_view path, std::vector<std::wstring_view>& parts) {
    path = trim(path);
    while (!path.empty()) {
        const auto end = path.find(L'.');
        const auto part = path.substr(0, end);
        if (part.empty() || parts.size() >= max_depth) return false;
        parts.push_back(part);
        if (end == path.npos) return true;
        path.remove_prefix(end + 1);
        if (path.empty()) return false;
    }
    return true;
}

ComPtr<json::IJsonValue> parse_value(json::IJsonValueStatics& factory, std::wstring_view text) {
    const HString input(text);
    ComPtr<json::IJsonValue> result;
    boolean valid{};
    if (!input.value || FAILED(factory.TryParse(input.value, &result, &valid)) || !valid) return {};
    return result;
}

void append_line(std::wstring& text, std::wstring_view line) {
    if (trim(line).empty()) return;
    if (!text.empty()) text += L'\n';
    text += line;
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

void collect_text(json::IJsonValue& node, std::span<const std::wstring_view> path, std::wstring& result) {
    json::JsonValueType type{};
    if (FAILED(node.get_ValueType(&type))) return;
    if (path.empty() && type == json::JsonValueType_String) {
        HString line;
        if (SUCCEEDED(node.GetString(&line.value))) append_line(result, line.str());
        return;
    }
    if (type == json::JsonValueType_Array) {
        ComPtr<json::IJsonArray> array;
        if (FAILED(node.GetArray(&array)) || !array) return;
        ComPtr<collections::IVector<json::IJsonValue*>> values;
        UINT32 size{};
        if (FAILED(array.As(&values)) || FAILED(values->get_Size(&size))) return;
        if (path.empty()) {
            for (UINT32 i = 0; i < size; ++i) {
                HString line;
                if (SUCCEEDED(array->GetStringAt(i, &line.value))) append_line(result, line.str());
            }
            return;
        }
        const auto visit = [&](UINT32 index) {
            ComPtr<json::IJsonValue> element;
            if (SUCCEEDED(values->GetAt(index, &element)) && element) collect_text(*element.Get(), path.subspan(1), result);
        };
        if (path.front() == L"*") {
            for (UINT32 i = 0; i < size; ++i) visit(i);
        } else if (const auto index = array_index(path.front()); index && *index < size) visit(*index);
        return;
    }
    if (type != json::JsonValueType_Object || path.empty()) return;
    ComPtr<json::IJsonObject> object;
    if (FAILED(node.GetObject(&object)) || !object) return;
    ComPtr<json::IJsonValue> value;
    const HString key(path.front());
    if (SUCCEEDED(object->GetNamedValue(key.value, &value)) && value) collect_text(*value.Get(), path.subspan(1), result);
}

bool has_field(json::IJsonObject& object, std::wstring_view field) {
    const HString key(field);
    ComPtr<json::IJsonValue> value;
    return SUCCEEDED(object.GetNamedValue(key.value, &value)) && value;
}

bool provider_succeeded(OcrService service, json::IJsonObject& root) {
    switch (service) {
    case OcrService::Baidu: return !has_field(root, L"error_code") && !has_field(root, L"error_msg");
    case OcrService::Tencent: {
        const auto response = json_object(root, L"Response");
        return response && !has_field(*response.Get(), L"Error");
    }
    case OcrService::Youdao: {
        if (json_string(root, L"errorCode") == L"0") return true;
        double code{};
        const HString name(L"errorCode");
        return SUCCEEDED(root.GetNamedNumber(name.value, &code)) && code == 0;
    }
    default: return false;
    }
}

bool token_char(wchar_t ch) {
    constexpr std::wstring_view punctuation = L"!#$%&'*+-.^_`|~";
    return (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') ||
        (ch >= L'0' && ch <= L'9') || punctuation.find(ch) != punctuation.npos;
}
} // namespace

bool custom_ocr_headers(std::wstring_view text, std::wstring& output) {
    bool has_content_type = false;
    if (!trim(text).empty()) {
        const auto factory = service_json_factory();
        const auto object = factory ? parse_json_object(*factory.Get(), text) : nullptr;
        ComPtr<collections::IIterable<JsonEntry*>> pairs;
        ComPtr<collections::IIterator<JsonEntry*>> iterator;
        if (!object || FAILED(object.As(&pairs)) || FAILED(pairs->First(&iterator)) || !iterator) return false;
        boolean more{};
        if (FAILED(iterator->get_HasCurrent(&more))) return false;
        output.reserve(text.size() + 64);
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
                !std::ranges::all_of(content, [](wchar_t ch) { return ch == L'\t' || (ch >= L' ' && ch <= L'~'); }))
                return false;
            for (auto& ch : header) if (ch >= L'A' && ch <= L'Z') ch += L'a' - L'A';
            constexpr std::array reserved{L"host", L"content-length", L"transfer-encoding", L"connection", L"proxy-authorization"};
            if (std::ranges::find(names, header) != names.end() ||
                std::ranges::find(reserved, std::wstring_view(header)) != reserved.end()) return false;
            names.push_back(header);
            if (header == L"content-type") has_content_type = true;
            output += header;
            output += L": ";
            output += content;
            output += L"\r\n";
            if (FAILED(iterator->MoveNext(&more))) return false;
        }
    }
    if (!has_content_type) output += L"Content-Type: application/json\r\n";
    return true;
}

bool valid_ocr_response_path(std::wstring_view path) {
    std::vector<std::wstring_view> parts;
    return path.size() <= ocr_path_limit && split_path(path, parts);
}

std::wstring parse_ocr_response(OcrService service, std::string_view bytes, std::wstring_view path) {
    auto text = wide(bytes);
    std::wstring_view input(text);
    if (input.starts_with(L'\ufeff')) input.remove_prefix(1);
    if (input.empty() || input.find(L'\0') != input.npos) return {};
    const auto factory = service_json_factory();
    if (!factory) return {};
    const auto node = parse_value(*factory.Get(), input);
    if (!node) {
        const auto plain = trim(input);
        if (service == OcrService::Custom && !plain.empty() && plain.front() != L'{' && plain.front() != L'[')
            return std::wstring(input);
        return {};
    }
    if (service != OcrService::Custom) {
        ComPtr<json::IJsonObject> root;
        if (FAILED(node->GetObject(&root)) || !root || !provider_succeeded(service, *root.Get())) return {};
        switch (service) {
        case OcrService::Baidu: path = L"words_result.*.words"; break;
        case OcrService::Tencent: path = L"Response.TextDetections.*.DetectedText"; break;
        case OcrService::Youdao: path = L"Result.regions.*.lines.*.text"; break;
        default: return {};
        }
    }
    std::vector<std::wstring_view> parts;
    if (!split_path(path, parts)) return {};
    std::wstring result;
    collect_text(*node.Get(), parts, result);
    return result;
}

} // namespace wsnip::win
