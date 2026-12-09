#include "win/webhook_translation.hpp"

#include "win/service_json.hpp"
#include "win/translation_credentials.hpp"

namespace wsnip::win {
namespace {
constexpr size_t request_limit = 128 * 1024, response_limit = 2 * 1024 * 1024, result_limit = 48000;
constexpr std::wstring_view whitespace = L" \r\n\t";

std::wstring_view body_template(const TranslationProfile& profile) {
    return profile.webhook_body.empty() ? std::wstring_view(webhook_default_body) : std::wstring_view(profile.webhook_body);
}

std::wstring_view trim(std::wstring_view value) {
    const auto first = value.find_first_not_of(whitespace);
    if (first == value.npos) return {};
    return value.substr(first, value.find_last_not_of(whitespace) - first + 1);
}

struct JsonApartment {
    HRESULT status{RoInitialize(RO_INIT_MULTITHREADED)};
    ~JsonApartment() { if (SUCCEEDED(status)) RoUninitialize(); }
    bool available() const { return SUCCEEDED(status) || status == RPC_E_CHANGED_MODE; }
};

bool build_headers(json::IJsonValueStatics& factory, std::wstring_view credential, TranslationSecret& headers) {
    if (credential.size() > translation_key_limit) return false;
    if (trim(credential).starts_with(L'{'))
        return append_json_service_headers(factory, credential, headers.value, L"application/json; charset=utf-8", L"application/json, text/plain");
    headers.value.reserve(128 + credential.size());
    if (!valid_translation_key(credential)) return false;
    headers.value = L"Content-Type: application/json; charset=utf-8\r\nAccept: application/json, text/plain\r\n";
    if (!credential.empty()) headers.value.append(L"Authorization: Bearer ").append(credential).append(L"\r\n");
    return true;
}

std::string_view without_quotes(const std::string& quoted) {
    return std::string_view(quoted).substr(1, quoted.size() - 2);
}

struct EncodedInput {
    std::string text, array;
};

TranslateStatus encode_input(std::span<const std::wstring> blocks, EncodedInput& result) {
    size_t chars{};
    std::string joined;
    result.array = '[';
    for (const auto& block : blocks) {
        if (block.size() > translation_text_limit - chars) return TranslateStatus::Limit;
        const auto encoded = utf8_from_wide(block);
        if (encoded.empty() || block.find(L'\0') != block.npos) return TranslateStatus::InvalidResponse;
        if (chars) { joined += '\n'; result.array += ','; }
        chars += block.size();
        joined += encoded;
        result.array += quote_json_utf8(encoded);
    }
    result.array += ']';
    result.text = quote_json_utf8(joined);
    return TranslateStatus::Complete;
}

bool expand_body(std::string_view source, const EncodedInput& input, std::string_view from, std::string_view to, std::string& body) {
    const auto append = [&](std::string_view part) {
        if (part.size() > request_limit - body.size()) return false;
        body += part;
        return true;
    };
    while (!source.empty()) {
        const auto open = source.find("{{");
        if (open == source.npos) return append(source);
        if (!append(source.substr(0, open))) return false;
        source.remove_prefix(open);
        const auto close = source.find("}}", 2);
        if (close == source.npos) return append(source);
        const auto token = source.substr(0, close + 2);
        auto value = token;
        if (token == "{{text}}") value = without_quotes(input.text);
        else if (token == "{{texts}}") value = input.array;
        else if (token == "{{from}}") value = from.empty() ? "auto" : from;
        else if (token == "{{to}}") value = to;
        if (!append(value)) return false;
        source.remove_prefix(token.size());
    }
    return true;
}

bool append_matched_lines(std::wstring_view translation, std::span<const std::wstring> blocks, std::vector<std::wstring>& result) {
    for (const auto& block : blocks) if (block.find_first_of(L"\r\n") != block.npos) return false;
    while (!translation.empty()) {
        if (result.size() == blocks.size()) return false;
        const auto next = translation.find(L'\n');
        auto value = translation.substr(0, next);
        if (value.ends_with(L'\r')) value.remove_suffix(1);
        if (trim(value).empty()) return false;
        result.emplace_back(value);
        if (next == translation.npos) return true;
        translation.remove_prefix(next + 1);
    }
    return false;
}

BlockTranslation parse_reply(json::IJsonValueStatics& factory, std::string_view response, std::wstring_view path,
                             std::span<const std::wstring> blocks, bool allow_line_mapping) {
    auto decoded = wide(response);
    std::wstring_view text(decoded);
    if (text.starts_with(L'\ufeff')) text.remove_prefix(1);
    if (text.empty() || text.find(L'\0') != text.npos) return {{TranslateStatus::InvalidResponse}, {}};
    path = trim(path);
    std::vector<std::wstring> translations;
    translations.reserve(blocks.size());
    size_t chars{};
    bool too_long{};
    const auto add = [&](std::wstring_view translation) {
        if (trim(translation).empty() || translation.find(L'\0') != translation.npos || translations.size() == blocks.size()) return false;
        if (translation.size() > result_limit - chars) { too_long = true; return false; }
        chars += translation.size();
        translations.emplace_back(translation);
        return true;
    };
    const auto parsed = parse_json_value(factory, text);
    if (parsed) {
        if (!visit_json_text(*parsed.Get(), path, add, true)) return {{too_long ? TranslateStatus::Limit : TranslateStatus::InvalidResponse}, {}};
    } else {
        const auto plain = trim(text);
        if (!path.empty() || plain.empty() || plain.front() == L'{' || plain.front() == L'[' || plain.front() == L'<' || !add(text))
            return {{too_long ? TranslateStatus::Limit : TranslateStatus::InvalidResponse}, {}};
    }
    if (allow_line_mapping && translations.size() == 1 && blocks.size() > 1) {
        auto joined = std::move(translations.front());
        translations.clear();
        if (!append_matched_lines(joined, blocks, translations)) return {{TranslateStatus::InvalidResponse}, {}};
    }
    if (translations.size() != blocks.size()) return {{TranslateStatus::InvalidResponse}, {}};
    return {{TranslateStatus::Complete}, std::move(translations)};
}
} // namespace

bool valid_webhook_options(const TranslationProfile& profile) {
    const auto body = body_template(profile);
    return body.size() <= webhook_body_limit && body.find(L'\0') == body.npos &&
        (body.find(L"{{text}}") != body.npos || body.find(L"{{texts}}") != body.npos) &&
        profile.webhook_path.size() <= webhook_path_limit && profile.webhook_path.find(L'\0') == profile.webhook_path.npos &&
        valid_json_text_path(profile.webhook_path);
}

bool valid_webhook_template(const TranslationProfile& profile) {
    const JsonApartment apartment;
    if (!apartment.available()) return false;
    const auto factory = service_json_factory();
    if (!factory) return false;
    std::string body;
    const EncodedInput example{R"("sample")", R"(["sample"])"};
    return expand_body(utf8_from_wide(body_template(profile)), example, "auto", "en", body) &&
        parse_json_value(*factory.Get(), wide(body)) != nullptr;
}

bool valid_webhook_credential(std::wstring_view credential) {
    if (!trim(credential).starts_with(L'{')) return valid_translation_key(credential);
    if (credential.size() > translation_key_limit) return false;
    const JsonApartment apartment;
    if (!apartment.available()) return false;
    const auto factory = service_json_factory();
    TranslationSecret headers;
    return factory && build_headers(*factory.Get(), credential, headers);
}

BlockTranslation request_webhook(const TranslationProfile& profile, const ServiceUrl& endpoint,
                                 std::span<const std::wstring> blocks, std::string_view from,
                                 std::string_view to, std::stop_token stop) {
    TranslationSecret key, headers;
    load_translation_key(profile, key);
    const JsonApartment apartment;
    if (!apartment.available()) return {};
    const auto factory = service_json_factory();
    if (!factory) return {{TranslateStatus::InvalidResponse}, {}};

    EncodedInput input;
    const auto encoded = encode_input(blocks, input);
    if (encoded != TranslateStatus::Complete) return {{encoded}, {}};
    const auto body_text = utf8_from_wide(body_template(profile));
    std::string body;
    if (!expand_body(body_text, input, from, to, body)) return {{TranslateStatus::Limit}, {}};
    if (!parse_json_value(*factory.Get(), wide(body))) return {{TranslateStatus::InvalidProfile}, {}};

    if (!build_headers(*factory.Get(), key.value, headers)) return {{TranslateStatus::InvalidProfile}, {}};
    std::string response;
    const auto sent = post_service(endpoint, headers.value, body, response_limit, stop,
        [&](std::string_view bytes, bool streaming) { if (!streaming) response.append(bytes); return !streaming; });
    if (sent.result.status != TranslateStatus::Complete) return {sent.result, {}};
    auto result = parse_reply(*factory.Get(), response, profile.webhook_path, blocks, body_text.find("{{texts}}") == body_text.npos);
    if (stop.stop_requested()) return {{TranslateStatus::Canceled}, {}};
    return result;
}
} // namespace wsnip::win
