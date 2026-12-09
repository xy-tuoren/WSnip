#include "win/ocr_service_json.hpp"

namespace wsnip::win {
namespace {
constexpr auto whitespace = L" \t\r\n";
std::wstring_view trim(std::wstring_view text) {
    const auto first = text.find_first_not_of(whitespace);
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(whitespace) - first + 1);
}

void append_line(std::wstring& text, std::wstring_view line) {
    if (trim(line).empty()) return;
    if (!text.empty()) text += L'\n';
    text += line;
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

} // namespace

bool custom_ocr_headers(std::wstring_view text, std::wstring& output) {
    if (trim(text).empty()) {
        output += L"Content-Type: application/json\r\n";
        return true;
    }
    const auto factory = service_json_factory();
    return factory && append_json_service_headers(*factory.Get(), text, output, L"application/json");
}

bool valid_ocr_response_path(std::wstring_view path) {
    return path.size() <= ocr_path_limit && valid_json_text_path(path);
}

std::wstring parse_ocr_response(OcrService service, std::string_view bytes, std::wstring_view path) {
    auto text = wide(bytes);
    std::wstring_view input(text);
    if (input.starts_with(L'\ufeff')) input.remove_prefix(1);
    if (input.empty() || input.find(L'\0') != input.npos) return {};
    const auto factory = service_json_factory();
    if (!factory) return {};
    const auto node = parse_json_value(*factory.Get(), input);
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
    std::wstring result;
    visit_json_text(*node.Get(), path, [&](std::wstring_view text) {
        append_line(result, text);
        return true;
    });
    return result;
}

} // namespace wsnip::win
