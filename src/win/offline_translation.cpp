#include "win/offline_translation.hpp"

#include "core/offline_translation_wire.hpp"
#include "win/service_json.hpp"
#include "win/worker_process.hpp"

#include <filesystem>
#include <memory>
#include <new>

namespace wsnip::win {
namespace {
static_assert(offline::max_input_units == translation_text_limit && offline::max_blocks == translation_block_limit);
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
} // namespace

BlockTranslation translate_offline(std::span<const std::wstring> blocks, std::wstring_view from,
                                   std::wstring_view to, std::stop_token stop) {
    using namespace offline;
    if (stop.stop_requested()) return {{TranslateStatus::Canceled}, {}};
    const auto chinese = std::wstring_view(translation_languages[0].en);
    const auto english = std::wstring_view(translation_languages[1].en);
    Direction direction{};
    if (to == chinese && (from.empty() || from == english)) direction = Direction::EnglishToChinese;
    else if (to == english && (from.empty() || from == chinese)) direction = Direction::ChineseToEnglish;
    else return {{TranslateStatus::UnsupportedLanguage}, {}};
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

    const auto code = run_isolated_worker(exe_path.native(), worker_mode, mapping.get(), stop, GetTickCount64() + 60'000);
    if (stop.stop_requested()) return {{TranslateStatus::Canceled}, {}};
    if (code == WorkerUnavailable || code == STILL_ACTIVE) return {{TranslateStatus::OfflineUnavailable}, {}};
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

} // namespace wsnip::win
