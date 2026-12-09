#include "win/web_translation.hpp"

#include "win/service_json.hpp"
#include "win/translation_credentials.hpp"

#include <iterator>

namespace wsnip::win {
namespace {
constexpr size_t response_limit = 2 * 1024 * 1024, result_limit = 48000;
constexpr size_t google_batch_chars = 5000, dlx_batch_chars = 1500;
constexpr std::wstring_view whitespace = L" \t\r\n";

std::wstring_view trim(std::wstring_view text) {
    const auto first = text.find_first_not_of(whitespace);
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(whitespace) - first + 1);
}

std::string joined(std::span<const std::string> source) {
    std::string text;
    for (const auto& block : source) {
        if (!text.empty()) text += '\n';
        text.append(block);
    }
    return text;
}

std::string google_form(std::span<const std::string> source, std::string_view from, std::string_view to) {
    std::string body;
    form_field(body, "q", joined(source));
    form_field(body, "sl", from.empty() ? "auto" : from);
    form_field(body, "tl", to);
    body += "&dt=t&dj=1&ie=UTF-8&client=gtx";
    return body;
}

std::string deeplx_body(std::span<const std::string> source, std::string_view from, std::string_view to, bool legacy = false) {
    std::string body = "{\"text\":";
    if (source.size() == 1 || legacy) body += quote_json_utf8(joined(source));
    else {
        body += '[';
        for (size_t i = 0; i < source.size(); ++i) {
            if (i) body += ',';
            body += quote_json_utf8(source[i]);
        }
        body += ']';
    }
    body += ",\"source_lang\":" + quote_json_utf8(from.empty() ? "auto" : from);
    body += ",\"target_lang\":" + quote_json_utf8(to) + '}';
    return body;
}

// Google returns sentences, not paragraphs. Require every fragment of the echoed source to
// match its paragraph before applying the associated translation to a screenshot.
bool read_google(json::IJsonObject& root, std::span<const std::wstring> blocks, std::vector<std::wstring>& results) {
    const auto sentences = json_array(root, L"sentences");
    UINT32 size{};
    if (!array_size(sentences, size)) return false;
    auto remaining = trim(blocks.front());
    std::wstring translated;
    size_t length{};
    for (UINT32 i = 0; i < size; ++i) {
        ComPtr<json::IJsonObject> sentence;
        if (results.size() == blocks.size() || FAILED(sentences->GetObjectAt(i, &sentence)) || !sentence) return false;
        const auto original = json_string(*sentence.Get(), L"orig");
        const auto fragment = trim(original);
        const auto text = json_string(*sentence.Get(), L"trans");
        if (fragment.empty() || !remaining.starts_with(fragment) || text.empty() || text.find(L'\0') != text.npos ||
            text.size() > result_limit - length) return false;
        remaining = trim(remaining.substr(fragment.size()));
        translated.append(text);
        length += text.size();
        if (!remaining.empty()) continue;
        const auto result = trim(translated);
        if (result.empty()) return false;
        results.emplace_back(result);
        translated.clear();
        if (results.size() < blocks.size()) remaining = trim(blocks[results.size()]);
    }
    return results.size() == blocks.size();
}

bool read_deeplx(json::IJsonObject& root, std::span<const std::wstring> blocks, std::vector<std::wstring>& results, bool legacy) {
    const HString code(L"code"), field(L"data");
    double status{};
    ComPtr<json::IJsonValue> value;
    if (FAILED(root.GetNamedNumber(code.value, &status)) || status != 200 ||
        FAILED(root.GetNamedValue(field.value, &value)) || !value) return false;
    if (legacy) {
        HString text;
        return SUCCEEDED(value->GetString(&text.value)) && split_translated_lines(text.str(), blocks, results) &&
            results.size() == blocks.size();
    }
    size_t length{};
    return visit_json_text(*value.Get(), {}, [&](std::wstring_view text) {
        if (results.size() == blocks.size() || trim(text).empty() || text.find(L'\0') != text.npos ||
            text.size() > result_limit - length) return false;
        results.emplace_back(text);
        length += text.size();
        return true;
    }, true) && results.size() == blocks.size();
}
} // namespace

BlockTranslation request_web_translation(const TranslationProfile& profile, const ServiceUrl& endpoint,
                                         std::span<const std::wstring> blocks, std::string_view from,
                                         std::string_view to, std::stop_token stop) {
    const bool google = profile.protocol == TranslationProtocol::GoogleDirect;
    const auto batch_limit = google ? google_batch_chars : dlx_batch_chars;
    std::vector<std::string> source;
    source.reserve(blocks.size());
    size_t characters{};
    for (const auto& block : blocks) {
        if (block.size() > translation_text_limit - characters) return {{TranslateStatus::Limit}, {}};
        if (trim(block).empty() || block.find(L'\0') != block.npos) return {{TranslateStatus::InvalidResponse}, {}};
        auto text = utf8_from_wide(block);
        if (text.empty()) return {{TranslateStatus::InvalidResponse}, {}};
        source.push_back(std::move(text));
        characters += block.size();
    }

    TranslationSecret headers;
    if (google) headers.value = L"Content-Type: application/x-www-form-urlencoded; charset=utf-8\r\nAccept: application/json\r\n";
    else {
        TranslationSecret key;
        load_translation_key(profile, key);
        if (!valid_translation_key(key.value)) return {{TranslateStatus::InvalidProfile}, {}};
        headers.value.reserve(112 + key.value.size());
        headers.value = L"Content-Type: application/json; charset=utf-8\r\nAccept: application/json\r\n";
        if (!key.value.empty()) headers.value.append(L"Authorization: Bearer ").append(key.value).append(L"\r\n");
    }
    const JsonApartment apartment;
    if (!apartment.available()) return {};
    const auto factory = service_json_factory();
    if (!factory) return {{TranslateStatus::InvalidResponse}, {}};

    std::vector<std::wstring> results;
    results.reserve(blocks.size());
    size_t written{};
    for (size_t start = 0; start < source.size();) {
        size_t count = 1, batch_chars = blocks[start].size();
        while (start + count < source.size() && batch_chars < batch_limit) {
            const size_t extra = blocks[start + count].size() + (google ? 1 : 0);
            if (extra > batch_limit - batch_chars) break;
            batch_chars += extra;
            ++count;
        }
        const auto batch = blocks.subspan(start, count);
        const auto encoded = std::span<const std::string>(source).subspan(start, count);
        auto body = google ? google_form(encoded, from, to) : deeplx_body(encoded, from, to);
        std::string response;
        const auto post = [&] {
            response.clear();
            return post_service(endpoint, headers.value, body, response_limit, stop, [&](std::string_view chunk, bool streaming) {
                if (!streaming) response.append(chunk);
                return !streaming;
            });
        };
        auto received = post();
        const bool legacy = !google && count > 1 && received.result.http_status == 400;
        if (legacy) {
            body = deeplx_body(encoded, from, to, true);
            received = post();
        }
        if (received.result.http_status == 413) return {{TranslateStatus::Limit, 413}, {}};
        if (received.result.status != TranslateStatus::Complete) return {received.result, {}};
        if (received.streaming) return {{TranslateStatus::InvalidResponse}, {}};
        const auto decoded = wide(response);
        const auto object = parse_json_object(*factory.Get(), decoded);
        std::vector<std::wstring> translated;
        if (!object || !(google ? read_google(*object.Get(), batch, translated) : read_deeplx(*object.Get(), batch, translated, legacy)))
            return {{TranslateStatus::InvalidResponse}, {}};
        for (const auto& text : translated) {
            if (text.size() > result_limit - written) return {{TranslateStatus::Limit}, {}};
            written += text.size();
        }
        results.insert(results.end(), std::make_move_iterator(translated.begin()), std::make_move_iterator(translated.end()));
        start += count;
    }
    if (stop.stop_requested()) return {{TranslateStatus::Canceled}, {}};
    return {{TranslateStatus::Complete}, std::move(results)};
}
} // namespace wsnip::win
