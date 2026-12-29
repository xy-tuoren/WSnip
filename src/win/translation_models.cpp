#include "win/translation_models.hpp"
#include "win/service_json.hpp"
#include "win/translation_credentials.hpp"

#include <algorithm>
#include <set>
#include <utility>

namespace wsnip::win {
namespace {
constexpr size_t model_response_limit = 2 * 1024 * 1024;
constexpr size_t model_cursor_limit = 512;
constexpr int model_page_limit = 8;

constexpr bool ascii_letter(wchar_t ch) {
    return (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z');
}

constexpr bool ascii_digit(wchar_t ch) { return ch >= L'0' && ch <= L'9'; }

void strip_trailing_slashes(std::wstring& path) {
    while (path.ends_with(L'/')) path.pop_back();
}

bool ends_in_numbered_version(std::wstring_view path) {
    const auto tail = path.substr(path.find_last_of(L'/') + 1);
    return tail.size() > 1 && tail.front() == L'v' && std::ranges::all_of(tail.substr(1), ascii_digit);
}

ServiceUrl model_list_url(const TranslationProfile& profile) {
    auto url = parse_service_url(profile.endpoint);
    if (url.host.empty()) return {};
    if (profile.protocol == TranslationProtocol::Gemini) {
        url = gemini_api_base(std::move(url));
        if (!url.host.empty()) url.path += L"/models";
        return url;
    }
    auto& path = url.path;
    std::wstring query;
    if (const auto query_at = path.find(L'?'); query_at != path.npos) {
        query = path.substr(query_at);
        path.resize(query_at);
    }
    strip_trailing_slashes(path);
    if (!path.ends_with(L"/models")) {
        bool has_resource = false;
        for (const std::wstring_view resource : {L"/chat/completions", L"/responses", L"/messages"}) {
            if (path.ends_with(resource)) {
                path.resize(path.size() - resource.size());
                has_resource = true;
                break;
            }
        }
        if (!has_resource && !ends_in_numbered_version(path)) path += L"/v1";
        path += L"/models";
    }
    path += query;
    return url;
}

bool read_member_presence(json::IJsonObject& object, HSTRING key, boolean& present) {
    ComPtr<ABI::Windows::Foundation::Collections::IMap<HSTRING, json::IJsonValue*>> fields;
    return SUCCEEDED(object.QueryInterface(IID_PPV_ARGS(&fields))) && SUCCEEDED(fields->HasKey(key, &present));
}

bool supports_generate_content(json::IJsonObject& model) {
    const HString methods_key(L"supportedGenerationMethods");
    boolean known{};
    if (!read_member_presence(model, methods_key.value, known)) return false;
    if (!known) return true; // Some gateways omit optional capability metadata.
    const auto methods = json_array(model, L"supportedGenerationMethods");
    UINT32 count{};
    if (!array_size(methods, count)) return false;
    for (UINT32 i = 0; i < count; ++i) {
        HString method;
        if (SUCCEEDED(methods->GetStringAt(i, &method.value)) && method.str() == L"generateContent") return true;
    }
    return false;
}

ServiceStatus collect_models(json::IJsonObject& page, TranslationProtocol protocol, std::set<std::wstring>& models) {
    const bool gemini = protocol == TranslationProtocol::Gemini;
    auto entries = json_array(page, gemini ? L"models" : L"data");
    if (!entries && !gemini) entries = json_array(page, L"models");
    UINT32 count{};
    if (!array_size(entries, count)) return ServiceStatus::InvalidResponse;
    for (UINT32 i = 0; i < count; ++i) {
        ComPtr<json::IJsonObject> item;
        if (FAILED(entries->GetObjectAt(i, &item)) || !item) continue;
        auto model = json_string(*item.Get(), gemini ? L"name" : L"id");
        if (model.empty() && !gemini) model = json_string(*item.Get(), L"name");
        if (gemini && !supports_generate_content(*item.Get())) continue;
        if (gemini && model.starts_with(L"models/")) model.erase(0, 7);
        if (!valid_translation_model(protocol, model)) continue;
        models.insert(std::move(model));
        if (models.size() > translation_model_count_limit) return ServiceStatus::Limit;
    }
    return ServiceStatus::Complete;
}

bool next_model_page(json::IJsonObject& page, TranslationProtocol protocol, std::wstring& cursor) {
    cursor.clear();
    if (protocol == TranslationProtocol::Gemini) cursor = json_string(page, L"nextPageToken");
    if (protocol == TranslationProtocol::Anthropic) {
        const HString more_key(L"has_more");
        boolean present{}, more{};
        if (!read_member_presence(page, more_key.value, present)) return false;
        if (present && FAILED(page.GetNamedBoolean(more_key.value, &more))) return false;
        if (more) {
            cursor = json_string(page, L"last_id");
            if (cursor.empty()) return false;
        }
    }
    return cursor.size() <= model_cursor_limit &&
        std::ranges::all_of(cursor, [](wchar_t ch) { return ch >= 0x21 && ch <= 0x7e; });
}

void append_encoded_cursor(std::wstring& path, std::wstring_view cursor) {
    constexpr auto hex = L"0123456789ABCDEF";
    for (const auto ch : cursor) {
        if (ascii_letter(ch) || ascii_digit(ch) || ch == L'-' || ch == L'_' || ch == L'.' || ch == L'~') path += ch;
        else { path += L'%'; path += hex[ch >> 4]; path += hex[ch & 15]; }
    }
}
} // namespace

bool valid_translation_model(TranslationProtocol protocol, std::wstring_view name) {
    if (name.empty() || name.size() > translation_model_limit) return false;
    if (protocol == TranslationProtocol::Gemini) {
        if (name.starts_with(L"models/")) name.remove_prefix(7);
        return !name.empty() && std::ranges::all_of(name, [](wchar_t ch) {
            return ascii_letter(ch) || ascii_digit(ch) || ch == L'-' || ch == L'_' || ch == L'.';
        });
    }
    return std::ranges::all_of(name, [](wchar_t ch) { return ch > 0x20 && ch != 0x7f; });
}

ServiceUrl gemini_api_base(ServiceUrl url) {
    auto& path = url.path;
    strip_trailing_slashes(path);
    if (path.find_first_of(L"?:") != path.npos || path.find(L"/models/") != path.npos) return {};
    if (path.ends_with(L"/models")) path.resize(path.size() - 7);
    if (!path.ends_with(L"/v1beta") && !path.ends_with(L"/v1") && !path.ends_with(L"/v1alpha")) path += L"/v1beta";
    return url;
}

TranslationModelList fetch_translation_models(const TranslationProfile& profile, std::wstring_view unsaved_key, std::stop_token stop) {
    if (stop.stop_requested()) return {{ServiceStatus::Canceled}, {}};
    if (!translation_uses_model(profile.protocol)) return {{ServiceStatus::InvalidProfile}, {}};
    const auto base = model_list_url(profile);
    if (base.host.empty()) return {{ServiceStatus::InvalidProfile}, {}};
    TranslationSecret headers{L"Accept: application/json\r\n"};
    if (!add_model_auth_headers(profile, unsaved_key, headers, ModelRequest::ListModels)) return {{ServiceStatus::InvalidProfile}, {}};
    if (FAILED(RoInitialize(RO_INIT_MULTITHREADED))) return {{ServiceStatus::InvalidResponse}, {}};
    struct Apartment { ~Apartment() { RoUninitialize(); } } apartment;
    const auto factory = service_json_factory();
    if (!factory) return {{ServiceStatus::InvalidResponse}, {}};

    auto url = base;
    std::set<std::wstring> models, cursors;
    for (int page = 0; page < model_page_limit; ++page) {
        auto response = get_service(url, headers.value, model_response_limit, stop);
        if (response.result.status != ServiceStatus::Complete) return {response.result, {}};
        std::string_view bytes = response.body;
        if (bytes.starts_with("\xef\xbb\xbf")) bytes.remove_prefix(3);
        const auto object = parse_json_object(*factory.Get(), wide(bytes));
        if (!object) return {{ServiceStatus::InvalidResponse}, {}};
        if (const auto status = collect_models(*object.Get(), profile.protocol, models); status != ServiceStatus::Complete)
            return {{status}, {}};
        std::wstring cursor;
        if (!next_model_page(*object.Get(), profile.protocol, cursor)) return {{ServiceStatus::InvalidResponse}, {}};
        if (stop.stop_requested()) return {{ServiceStatus::Canceled}, {}};
        if (cursor.empty()) {
            if (models.empty()) return {{ServiceStatus::InvalidResponse}, {}};
            return {response.result, {models.begin(), models.end()}};
        }
        if (!cursors.insert(cursor).second) return {{ServiceStatus::InvalidResponse}, {}};
        url.path = base.path;
        url.path += url.path.find(L'?') == url.path.npos ? L'?' : L'&';
        url.path += profile.protocol == TranslationProtocol::Gemini ? L"pageToken=" : L"after_id=";
        append_encoded_cursor(url.path, cursor);
    }
    return {{ServiceStatus::Limit}, {}};
}

} // namespace wsnip::win
