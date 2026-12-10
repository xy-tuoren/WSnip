#pragma once

#include "win/service_http.hpp"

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
enum class TextTask { Translate, Polish, Correct, Explain };

constexpr bool translation_uses_model(TranslationProtocol protocol) {
    return protocol >= TranslationProtocol::ChatCompletions && protocol <= TranslationProtocol::Gemini;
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
};

// Settings files store 1-based indices into this catalog (0 means Auto). Append new languages.
// A provider inherits the standard code unless it has a different spelling or an empty, unsupported code.
struct TranslationCodes {
    const char* standard;
    const char* deepl;
    const char* deepl_target{deepl};
    const char* baidu{standard};
    const char* youdao{standard};
    const char* tencent{standard};
    const char* caiyun{standard};
    const char* niutrans{standard};
    const char* google{standard};
    const char* webhook{standard};
};
struct TranslationLanguage { const wchar_t* zh; const wchar_t* en; const wchar_t* tag; TranslationCodes codes; };
inline constexpr TranslationLanguage translation_languages[] = {
    {L"简体中文", L"Simplified Chinese", L"zh-CN", {.standard = "zh-Hans", .deepl = "ZH", .deepl_target = "ZH-HANS",
        .baidu = "zh", .youdao = "zh-CHS", .tencent = "zh", .caiyun = "zh", .niutrans = "zh", .google = "zh-CN", .webhook = "zh"}},
    {L"英语", L"English", L"en-US", {.standard = "en", .deepl = "EN", .deepl_target = "EN-US"}},
    {L"繁體中文", L"Traditional Chinese", L"zh-TW", {.standard = "zh-Hant", .deepl = "ZH", .deepl_target = "ZH-HANT",
        .baidu = "cht", .youdao = "zh-CHT", .tencent = "zh-TW", .niutrans = "cht", .google = "zh-TW", .webhook = "zh-TW"}},
    {L"日语", L"Japanese", L"ja-JP", {.standard = "ja", .deepl = "JA", .baidu = "jp"}},
    {L"韩语", L"Korean", L"ko-KR", {.standard = "ko", .deepl = "KO", .baidu = "kor"}},
    {L"法语", L"French", L"fr-FR", {.standard = "fr", .deepl = "FR", .baidu = "fra"}},
    {L"德语", L"German", L"de-DE", {.standard = "de", .deepl = "DE"}},
    {L"西班牙语", L"Spanish", L"es-ES", {.standard = "es", .deepl = "ES", .baidu = "spa"}},
    {L"俄语", L"Russian", L"ru-RU", {.standard = "ru", .deepl = "RU"}},
    {L"葡萄牙语", L"Portuguese", L"pt-BR", {.standard = "pt", .deepl = "PT", .deepl_target = "PT-BR"}},
    {L"粤语（广东话）", L"Cantonese", L"yue-HK", {.standard = "yue", .deepl = "YUE", .tencent = "", .caiyun = ""}},
    {L"文言文", L"Classical Chinese", L"lzh", {.standard = "lzh", .deepl = "", .baidu = "wyw", .youdao = "",
        .tencent = "", .caiyun = "", .niutrans = "", .google = ""}},
    {L"意大利语", L"Italian", L"it-IT", {.standard = "it", .deepl = "IT"}},
    {L"越南语", L"Vietnamese", L"vi-VN", {.standard = "vi", .deepl = "VI", .baidu = "vie"}},
    {L"泰语", L"Thai", L"th-TH", {.standard = "th", .deepl = "TH", .caiyun = ""}},
    {L"阿拉伯语", L"Arabic", L"ar-SA", {.standard = "ar", .deepl = "AR", .baidu = "ara", .caiyun = ""}},
};

std::string_view translation_language_code(std::wstring_view name, TranslationProtocol protocol, bool source);

bool valid_translation_profile(const TranslationProfile& profile);
std::wstring_view effective_translation_endpoint(const TranslationProfile& profile);
bool save_translation_key(const TranslationProfile& profile, std::wstring_view key);
bool clear_translation_key(const TranslationProfile& profile);

using TranslateStatus = ServiceStatus;
using TranslateResult = ServiceResult;

using TranslationUpdate = std::function<void(std::wstring_view)>;
TranslateResult request_model_image(const TranslationProfile& profile, std::string_view prompt, std::string_view instruction,
                                    std::string_view png_base64, std::stop_token stop, const TranslationUpdate& update);
TranslateResult translate_text(const TranslationProfile& profile, std::wstring_view text, std::wstring_view from,
                               std::wstring_view to, std::stop_token stop, const TranslationUpdate& update,
                               TextTask task = TextTask::Translate, std::wstring_view unsaved_key = {});

struct BlockTranslation {
    TranslateResult result;
    std::vector<std::wstring> blocks;
};

bool split_translated_lines(std::wstring_view translation, std::span<const std::wstring> source, std::vector<std::wstring>& result);
using BlockTranslationUpdate = std::function<void(size_t index, std::wstring_view text)>;
BlockTranslation translate_blocks(const TranslationProfile& profile, std::span<const std::wstring> blocks,
                                  std::wstring_view to, std::stop_token stop, const BlockTranslationUpdate& update = {});

} // namespace wsnip::win
