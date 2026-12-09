#include "win/offline_translation.hpp"

#include "core/offline_translation_wire.hpp"
#include "win/service_json.hpp"
#include "win/worker_process.hpp"

#include <filesystem>
#include <memory>
#include <new>
#include <optional>

namespace wsnip::win {
namespace {
static_assert(offline::max_input_units == translation_text_limit && offline::max_blocks == translation_block_limit);
using offline::Direction;
using Handle = std::unique_ptr<void, decltype([](HANDLE handle) { CloseHandle(handle); })>;
using TransferView = std::unique_ptr<offline::TranslationTransfer, decltype([](offline::TranslationTransfer* data) { UnmapViewOfFile(data); })>;

std::string to_utf8(std::wstring_view text) {
    if (text.empty()) return {};
    const int length = static_cast<int>(text.size());
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length, nullptr, 0, nullptr, nullptr);
    if (!bytes) return {};
    std::string result(static_cast<size_t>(bytes), '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length, result.data(), bytes, nullptr, nullptr)) return {};
    return result;
}

enum class Language { English, Chinese, Japanese, Korean };

struct LanguagePair {
    Language language;
    std::wstring_view label;
    Direction from_english, to_english;
};
constexpr LanguagePair pairs[]{
    {Language::Chinese, L"Simplified Chinese", Direction::EnglishToChinese, Direction::ChineseToEnglish},
    {Language::Japanese, L"Japanese", Direction::EnglishToJapanese, Direction::JapaneseToEnglish},
    {Language::Korean, L"Korean", Direction::EnglishToKorean, Direction::KoreanToEnglish},
};

std::optional<Language> language(std::wstring_view label) {
    if (label == L"English") return Language::English;
    for (const auto& pair : pairs)
        if (label == pair.label) return pair.language;
    return {};
}

Language detect_language(std::span<const std::wstring> blocks, Language target) {
    size_t latin{}, han{}, kana{}, hangul{};
    for (const auto& block : blocks) {
        for (const auto ch : block) {
            if ((ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z')) ++latin;
            else if ((ch >= 0x3040 && ch <= 0x30ff) || (ch >= 0xff66 && ch <= 0xff9f)) ++kana;
            else if ((ch >= 0xac00 && ch <= 0xd7af) || (ch >= 0x1100 && ch <= 0x11ff) ||
                     (ch >= 0x3130 && ch <= 0x318f)) ++hangul;
            else if ((ch >= 0x4e00 && ch <= 0x9fff) || (ch >= 0x3400 && ch <= 0x4dbf)) ++han;
        }
    }
    if (hangul > kana && hangul * 2 >= latin) return Language::Korean;
    if (kana && (kana + han) * 2 >= latin) return Language::Japanese;
    if (han && han * 2 >= latin) return Language::Chinese;
    if (latin) return Language::English;
    if (target == Language::English) return Language::Chinese;
    return Language::English;
}

BlockTranslation translate_pair(std::span<const std::wstring> blocks, Direction direction,
                                std::stop_token stop, ULONGLONG deadline) {
    using namespace offline;
    if (stop.stop_requested()) return {{TranslateStatus::Canceled}, {}};
    if (blocks.empty() || blocks.size() > max_blocks) return {{TranslateStatus::Limit}, {}};

    auto exe_path = std::filesystem::path(current_executable());
    if (!exe_path.is_absolute()) return {{TranslateStatus::OfflineUnavailable}, {}};
    exe_path = exe_path.parent_path() / folder_name / helper_name;
    const auto attr = GetFileAttributesW(exe_path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) return {{TranslateStatus::OfflineUnavailable}, {}};

    SECURITY_ATTRIBUTES inheritable{sizeof(inheritable), nullptr, TRUE};
    const Handle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, &inheritable, PAGE_READWRITE,
                                             0, sizeof(TranslationTransfer), nullptr));
    if (!mapping) return {{TranslateStatus::OfflineUnavailable}, {}};
    const auto base = MapViewOfFile(mapping.get(), FILE_MAP_WRITE, 0, 0, sizeof(TranslationTransfer));
    if (!base) return {{TranslateStatus::OfflineUnavailable}, {}};
    const TransferView transfer(new (base) TranslationTransfer{});
    transfer->direction = direction;
    transfer->count = static_cast<uint32_t>(blocks.size());
    size_t units{}, offset{};
    for (size_t i = 0; i < blocks.size(); ++i) {
        const auto& block = blocks[i];
        if (block.size() > max_input_units - units) return {{TranslateStatus::Limit}, {}};
        units += block.size();
        const auto encoded = to_utf8(block);
        if ((encoded.empty() && !block.empty()) || encoded.find('\0') != encoded.npos) return {{TranslateStatus::InvalidResponse}, {}};
        if (!transfer->source.append(transfer->input, i, offset, encoded)) return {{TranslateStatus::Limit}, {}};
    }

    const auto code = run_isolated_worker(exe_path.native(), worker_mode, mapping.get(), stop, deadline);
    if (stop.stop_requested()) return {{TranslateStatus::Canceled}, {}};
    if (code == WorkerUnavailable || code == STILL_ACTIVE ||
        (code == WorkerMalformed && direction > Direction::ChineseToEnglish)) return {{TranslateStatus::OfflineUnavailable}, {}};
    if (code == WorkerLimit) return {{TranslateStatus::Limit}, {}};
    if (code != WorkerComplete || transfer->version != protocol_version || transfer->direction != direction ||
        transfer->result_count != blocks.size())
        return {{TranslateStatus::InvalidResponse}, {}};
    std::vector<std::wstring> output;
    output.reserve(blocks.size());
    offset = units = 0;
    for (size_t i = 0; i < blocks.size(); ++i) {
        std::string_view item;
        if (!transfer->result.read(transfer->output, i, offset, item)) return {{TranslateStatus::InvalidResponse}, {}};
        auto decoded = wide(item);
        if ((decoded.empty() && !item.empty()) || decoded.find(L'\0') != decoded.npos) return {{TranslateStatus::InvalidResponse}, {}};
        if (decoded.size() > max_output_units - units) return {{TranslateStatus::Limit}, {}};
        units += decoded.size();
        output.push_back(std::move(decoded));
    }
    return {{TranslateStatus::Complete}, std::move(output)};
}

} // namespace

BlockTranslation translate_offline(std::span<const std::wstring> blocks, std::wstring_view from,
                                   std::wstring_view to, std::stop_token stop) {
    if (stop.stop_requested()) return {{TranslateStatus::Canceled}, {}};
    const auto target = language(to);
    if (!target) return {{TranslateStatus::UnsupportedLanguage}, {}};
    if (blocks.empty() || blocks.size() > offline::max_blocks) return {{TranslateStatus::Limit}, {}};
    size_t units{};
    for (const auto& block : blocks) {
        if (block.size() > offline::max_input_units - units) return {{TranslateStatus::Limit}, {}};
        units += block.size();
    }
    const auto source = from.empty() ? std::optional(detect_language(blocks, *target)) : language(from);
    if (!source || *source == *target) return {{TranslateStatus::UnsupportedLanguage}, {}};

    // The packs for Chinese, Japanese and Korean each translate to and from English.
    // Release the first model before starting a second pass for a non-English pair.
    const auto deadline = GetTickCount64() + 60'000;
    BlockTranslation intermediate;
    for (const auto& pair : pairs) {
        if (*source != pair.language) continue;
        intermediate = translate_pair(blocks, pair.to_english, stop, deadline);
        if (*target == Language::English || intermediate.result.status != TranslateStatus::Complete) return intermediate;
        blocks = intermediate.blocks;
        break;
    }
    for (const auto& pair : pairs)
        if (*target == pair.language) return translate_pair(blocks, pair.from_english, stop, deadline);
    return {{TranslateStatus::UnsupportedLanguage}, {}};
}

} // namespace wsnip::win
