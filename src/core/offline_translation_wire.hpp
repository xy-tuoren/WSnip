#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

namespace wsnip::offline {

inline constexpr std::wstring_view worker_mode = L"--translate-v1";
inline constexpr auto helper_name = L"WSnipOfflineTranslator.exe";
inline constexpr auto folder_name = L"OfflineTranslation";
inline constexpr uint32_t protocol_version = 1;
inline constexpr size_t max_blocks = 128;
inline constexpr size_t max_input_units = 12000;
inline constexpr size_t max_output_units = 48000;
inline constexpr size_t max_input_bytes = max_input_units * 3;
inline constexpr size_t max_output_bytes = max_output_units * 3;

// The first two values remain compatible with the original component.
enum class Direction : uint32_t { EnglishToChinese, ChineseToEnglish, EnglishToJapanese, JapaneseToEnglish,
                                  EnglishToKorean, KoreanToEnglish };
enum WorkerExit : uint32_t { WorkerComplete, WorkerMalformed, WorkerUnavailable, WorkerLimit, WorkerFailed };

struct BlockList {
    std::array<uint32_t, max_blocks> lengths{};

    bool append(std::span<char> buffer, size_t index, size_t& offset, std::string_view text) {
        if (index >= lengths.size() || offset > buffer.size() || text.size() > buffer.size() - offset) return false;
        if (!text.empty()) std::memcpy(buffer.data() + offset, text.data(), text.size());
        lengths[index] = static_cast<uint32_t>(text.size());
        offset += text.size();
        return true;
    }

    bool read(std::span<const char> buffer, size_t index, size_t& offset, std::string_view& text) const {
        if (index >= lengths.size() || offset > buffer.size() || lengths[index] > buffer.size() - offset) return false;
        text = std::string_view(buffer.data() + offset, lengths[index]);
        offset += text.size();
        return true;
    }
};

struct TranslationTransfer {
    uint32_t version{protocol_version};
    Direction direction{};
    uint32_t count{};
    uint32_t result_count{};
    BlockList source;
    BlockList result;
    std::array<char, max_input_bytes> input{};
    std::array<char, max_output_bytes> output{};
};

} // namespace wsnip::offline
