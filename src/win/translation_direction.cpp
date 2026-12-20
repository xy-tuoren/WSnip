#include "win/translation_direction.hpp"

#include <cctype>
#include <filesystem>

namespace wsnip::win {
namespace {
consteval int catalog_index(std::wstring_view tag) {
    for (int i = 0; i < automatic_translation_target; ++i)
        if (translation_languages[i].tag == tag) return i;
    throw "Missing translation language";
}
constexpr int chinese = catalog_index(L"zh-CN"), english = catalog_index(L"en-US");
constexpr int japanese = catalog_index(L"ja-JP"), korean = catalog_index(L"ko-KR");

int bilingual_target(int source) {
    const std::string_view code = translation_languages[source].codes.standard;
    return (code.starts_with("zh-") || code == "yue" || code == "lzh") ? english : chinese;
}

struct ScriptCounts {
    size_t han{}, kana{}, hangul{}, other_letters{};
    void count(std::wstring_view text);
    int source_language() const;
};

void ScriptCounts::count(std::wstring_view text) {
    for (size_t i = 0; i < text.size(); ++i) {
        const auto ch = text[i];
        if (ch >= 0x3040 && ch <= 0x30ff) ++kana;
        else if (ch >= 0xac00 && ch <= 0xd7af) ++hangul;
        else if ((ch >= 0x3400 && ch <= 0x4dbf) || (ch >= 0x4e00 && ch <= 0x9fff)) ++han;
        else if (ch < 128) other_letters += (ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z');
        else {
            const bool pair = ch >= 0xd800 && ch <= 0xdbff && i + 1 < text.size() && text[i + 1] >= 0xdc00 && text[i + 1] <= 0xdfff;
            WORD types[2]{};
            if (GetStringTypeW(CT_CTYPE1, &text[i], pair ? 2 : 1, types) && ((types[0] | types[1]) & C1_ALPHA)) ++other_letters;
            if (pair) ++i;
        }
    }
}

int ScriptCounts::source_language() const {
    const auto letters = han + kana + hangul + other_letters;
    if (kana && kana * 8 >= letters) return japanese;
    if (hangul && hangul * 6 >= letters) return korean;
    if (han && han * 100 >= letters * 22) return chinese;
    return english;
}
} // namespace

bool valid_translation_style(std::wstring_view style) {
    if (style.empty() || style.size() > translation_style_limit || style.front() == L' ' || style.back() == L' ') return false;
    for (const wchar_t ch : style) if (ch < L' ' || ch == 0x7f) return false;
    return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, style.data(), static_cast<int>(style.size()), nullptr, 0, nullptr, nullptr) > 0;
}

int language_for_style(std::wstring_view style) {
    const auto contains = [&](std::wstring_view word) {
        return !word.empty() && FindStringOrdinal(FIND_FROMSTART, style.data(), static_cast<int>(style.size()),
            word.data(), static_cast<int>(word.size()), TRUE) >= 0;
    };
    // A free-form model target also needs a concrete language for code-based services and speech.
    // Check dialects first, then catalog names (including native names), then common Chinese abbreviations.
    if (contains(L"粤") || contains(L"粵") || contains(L"广东话") || contains(L"廣東話")) return catalog_index(L"yue-HK");
    if (contains(L"文言") || contains(L"古文")) return catalog_index(L"lzh");
    if (contains(L"繁体") || contains(L"繁體") || contains(L"台灣") || contains(L"台湾")) return catalog_index(L"zh-TW");
    for (int i = 0; i < automatic_translation_target; ++i) {
        const auto& language = translation_languages[i];
        if (contains(language.zh) || contains(language.en) || contains(language.native)) return i;
    }
    if (contains(L"英文") || contains(L"英式") || contains(L"美式")) return english;
    if (contains(L"日文")) return japanese;
    if (contains(L"韩文") || contains(L"韓文")) return korean;
    if (contains(L"法文")) return catalog_index(L"fr-FR");
    if (contains(L"德文")) return catalog_index(L"de-DE");
    if (contains(L"西语") || contains(L"西文")) return catalog_index(L"es-ES");
    if (contains(L"俄文")) return catalog_index(L"ru-RU");
    return chinese;
}

std::string_view translation_language_code(std::wstring_view name, TranslationProtocol protocol, bool source) {
    for (const auto& language : translation_languages) {
        if (name != language.en) continue;
        const auto& codes = language.codes;
        switch (protocol) {
        case TranslationProtocol::Microsoft: return codes.microsoft;
        case TranslationProtocol::DeepL: return source ? codes.deepl : codes.deepl_target;
        case TranslationProtocol::DeepLX: return codes.deepl;
        case TranslationProtocol::Baidu: return codes.baidu;
        case TranslationProtocol::Youdao: return codes.youdao;
        case TranslationProtocol::Tencent: return codes.tencent;
        case TranslationProtocol::Caiyun: return codes.caiyun;
        case TranslationProtocol::NiuTrans: return codes.niutrans;
        case TranslationProtocol::GoogleDirect: return codes.google;
        case TranslationProtocol::Webhook: return codes.webhook;
        default: return {};
        }
    }
    return {};
}

std::optional<TextTranslationDirection> resolve_text_direction(int source_choice, int target_choice, std::wstring_view sample) {
    if (source_choice < 0 || source_choice > automatic_translation_target || target_choice < 0 || target_choice > automatic_translation_target) return {};
    const bool detect = source_choice == 0;
    ScriptCounts scripts;
    if (detect) scripts.count(sample);
    int source = detect ? scripts.source_language() : source_choice - 1;
    if (target_choice == automatic_translation_target) return TextTranslationDirection{source, bilingual_target(source)};
    if (detect && source == target_choice) source = target_choice == english ? chinese : english;
    return TextTranslationDirection{source, target_choice};
}

int automatic_block_translation_target(std::span<const std::wstring> blocks) {
    ScriptCounts scripts;
    for (const auto& block : blocks) scripts.count(block);
    return bilingual_target(scripts.source_language());
}

TextTranslationDirection TextTranslationDirection::swapped() const {
    return {target, source == target ? bilingual_target(target) : source};
}

int translation_language_index_for_code(std::string_view normalized_code) {
    const auto code = normalize_language_code(normalized_code);
    if (code.empty()) return -1;
    if (code == "zh-Hans") return chinese;
    if (code == "zh-Hant") return catalog_index(L"zh-TW");
    if (code == "en") return english;
    for (int i = 0; i < automatic_translation_target; ++i) {
        if (normalize_language_code(translation_languages[i].codes.standard) == code) return i;
    }
    return -1;
}

std::string app_memory_key(HWND window) {
    if (!window) return {};
    DWORD pid{};
    GetWindowThreadProcessId(window, &pid);
    if (!pid || pid == GetCurrentProcessId()) return {};
    std::string key;
    if (const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t buffer[MAX_PATH * 4]{};
        DWORD size = static_cast<DWORD>(std::size(buffer));
        if (QueryFullProcessImageNameW(process, 0, buffer, &size) && size > 0) {
            const auto name = std::filesystem::path(std::wstring_view(buffer, size)).filename().native();
            if (!name.empty()) {
                const int bytes = WideCharToMultiByte(CP_UTF8, 0, name.data(), static_cast<int>(name.size()), nullptr, 0, nullptr, nullptr);
                if (bytes > 0) {
                    key.resize(static_cast<size_t>(bytes));
                    WideCharToMultiByte(CP_UTF8, 0, name.data(), static_cast<int>(name.size()), key.data(), bytes, nullptr, nullptr);
                    for (auto& ch : key) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                }
            }
        }
        CloseHandle(process);
    }
    if (key.empty()) key = "pid:" + std::to_string(pid);
    return key;
}

} // namespace wsnip::win
