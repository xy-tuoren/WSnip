#pragma once

#include "core/translation_text.hpp"
#include "win/service_http.hpp"
#include "win/translation_languages.hpp"

#include <windows.h>

#include <functional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace wsnip::win {

inline constexpr int translation_text_limit = 12000;
inline constexpr int translation_endpoint_limit = service_url_limit;
inline constexpr int translation_model_limit = 128;
inline constexpr int translation_region_limit = 64;
inline constexpr int translation_app_id_limit = 128;
inline constexpr int translation_key_limit = 1200;
inline constexpr size_t translation_block_limit = 128;
inline constexpr int webhook_body_limit = 4096;
inline constexpr int webhook_path_limit = 256;
inline constexpr wchar_t webhook_default_body[] = LR"({"text":"{{text}}","source_lang":"{{from}}","target_lang":"{{to}}"})";
inline constexpr wchar_t caiyun_translation_endpoint[] = L"https://api.interpreter.caiyunai.com/v1/translator";
inline constexpr wchar_t google_direct_endpoint[] = L"https://translate.google.com/translate_a/single";
inline constexpr wchar_t niutrans_translation_endpoint[] = L"https://api.niutrans.com/NiuTransServer/translationArray";

// The ordinal is stored in translation profiles. Append new protocols before Count.
enum class TranslationProtocol {
    ChatCompletions, Responses, Anthropic, Gemini, DeepL, Microsoft, Offline, Baidu, Youdao, Tencent, Caiyun, NiuTrans, Webhook, GoogleDirect, DeepLX, Count
};
using wsnip::TextTask;
using wsnip::PolishTone;

constexpr bool translation_uses_model(TranslationProtocol protocol) {
    return protocol >= TranslationProtocol::ChatCompletions && protocol <= TranslationProtocol::Gemini;
}

inline std::wstring_view translation_request_target(TranslationProtocol protocol, std::wstring_view language, std::wstring_view style) {
    return !style.empty() && translation_uses_model(protocol) ? style : language;
}

constexpr bool translation_uses_app_id(TranslationProtocol protocol) {
    return protocol == TranslationProtocol::Baidu || protocol == TranslationProtocol::Youdao || protocol == TranslationProtocol::Tencent;
}

constexpr bool translation_uses_region(TranslationProtocol protocol) {
    return protocol == TranslationProtocol::Microsoft || protocol == TranslationProtocol::Tencent;
}

constexpr bool supports_text_task(TranslationProtocol protocol, TextTask task) {
    return translation_uses_model(protocol) ||
        (task == TextTask::Translate && (protocol == TranslationProtocol::DeepL ||
            protocol == TranslationProtocol::Microsoft || protocol == TranslationProtocol::Offline ||
            protocol == TranslationProtocol::Caiyun || protocol == TranslationProtocol::NiuTrans ||
            protocol == TranslationProtocol::Webhook || protocol == TranslationProtocol::GoogleDirect ||
            protocol == TranslationProtocol::DeepLX || translation_uses_app_id(protocol)));
}

struct TranslationProfile {
    bool enabled{};
    std::wstring endpoint;
    std::wstring model;
    TranslationProtocol protocol{TranslationProtocol::ChatCompletions};
    GUID credential_scope{};
    std::wstring region{};
    std::wstring app_id{};
    std::wstring webhook_body{}, webhook_path{};
    // A successful keyless sample is scoped to this exact model configuration.
    std::wstring keyless_check{};
};

std::string_view translation_language_code(std::wstring_view name, TranslationProtocol protocol, bool source);

bool valid_translation_profile(const TranslationProfile& profile);
bool translation_profile_ready(const TranslationProfile& profile);
std::wstring_view effective_translation_endpoint(const TranslationProfile& profile);
bool save_translation_key(const TranslationProfile& profile, std::wstring_view key);
bool clear_translation_key(const TranslationProfile& profile);

using TranslateStatus = ServiceStatus;
using TranslateResult = ServiceResult;

using TranslationUpdate = std::function<void(std::wstring_view)>;
TranslateResult request_model_image(const TranslationProfile& profile, std::string_view prompt, std::string_view instruction,
                                    std::string_view image_base64, std::stop_token stop, const TranslationUpdate& update,
                                    std::string_view image_mime = "image/png");
TranslateResult translate_text(const TranslationProfile& profile, std::wstring_view text, std::wstring_view from,
                               std::wstring_view to, std::stop_token stop, const TranslationUpdate& update,
                               TextTask task = TextTask::Translate, std::wstring_view unsaved_key = {},
                               PolishTone tone = PolishTone::Natural);

struct BlockTranslation {
    TranslateResult result;
    std::vector<std::wstring> blocks;
};

bool split_translated_lines(std::wstring_view translation, std::span<const std::wstring> source, std::vector<std::wstring>& result);
using BlockTranslationUpdate = std::function<void(size_t index, std::wstring_view text)>;
BlockTranslation translate_blocks(const TranslationProfile& profile, std::span<const std::wstring> blocks,
                                  std::wstring_view to, std::stop_token stop, const BlockTranslationUpdate& update = {});

} // namespace wsnip::win
