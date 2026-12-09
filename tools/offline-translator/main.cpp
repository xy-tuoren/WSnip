#include "core/offline_translation_wire.hpp"
#include "win/worker_process.hpp"

#include <ctranslate2/logging.h>
#include <ctranslate2/translator.h>
#include <sentencepiece_processor.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace {
using namespace wsnip::offline;
namespace fs = std::filesystem;

constexpr size_t tokens_per_segment = 192;
constexpr size_t max_predictions = 512;
constexpr size_t tokenizer_size_limit = 4 * 1024 * 1024;
constexpr std::string_view space_marker = "\xe2\x96\x81";

class LocalModelReader final : public ctranslate2::models::ModelReader {
public:
    explicit LocalModelReader(fs::path root) : root_(std::move(root)) {}

    std::string get_model_id() const override { return "WSnip OPUS-MT"; }
    std::unique_ptr<std::istream> get_file(const std::string& name, bool binary) override {
        // All names here come from CTranslate2. Use the native path for non-ASCII install folders.
        auto stream = std::make_unique<std::ifstream>(root_ / name, binary ? std::ios::binary : std::ios::in);
        if (!*stream) return {};
        return stream;
    }
private:
    fs::path root_;
};

bool load_tokenizer(const fs::path& path, sentencepiece::SentencePieceProcessor& tokenizer) {
    std::error_code error;
    const auto length = fs::file_size(path, error);
    if (error || !length || length > tokenizer_size_limit) return false;
    std::ifstream file(path, std::ios::binary);
    std::string bytes(static_cast<size_t>(length), '\0');
    return static_cast<bool>(file.read(bytes.data(), static_cast<std::streamsize>(length))) && tokenizer.LoadFromSerializedProto(bytes).ok();
}

class Engine {
public:
    explicit Engine(const fs::path& path) {
        if (!load_tokenizer(path / L"sentencepiece.model", tokenizer_) || !fs::exists(path / L"model" / L"model.bin")) return;
        ctranslate2::models::ModelLoader loader(std::make_shared<LocalModelReader>(path / L"model"));
        loader.compute_type = ctranslate2::ComputeType::INT8;
        ctranslate2::ReplicaPoolConfig config;
        config.num_threads_per_replica = 2;
        translator_ = std::make_unique<ctranslate2::Translator>(loader, config);
    }

    bool ready() const { return translator_ != nullptr; }

    WorkerExit translate(std::string_view source, bool separate_words, std::string& result) const {
        while (!source.empty()) {
            const auto end = source.find_first_of("\r\n");
            const auto line = source.substr(0, end);
            const auto status = translate_line(line, separate_words, result);
            if (status != WorkerComplete) return status;
            source.remove_prefix(line.size());
            if (source.empty()) break;
            const auto newline = source.starts_with("\r\n") ? 2 : 1;
            if (!append(result, source.substr(0, newline))) return WorkerLimit;
            source.remove_prefix(newline);
        }
        return WorkerComplete;
    }

private:
    static bool append(std::string& result, std::string_view part) {
        if (part.size() > max_output_bytes - result.size()) return false;
        result.append(part);
        return true;
    }

    WorkerExit translate_line(std::string_view line, bool separate_words, std::string& result) const {
        const auto first = line.find_first_not_of(" \t");
        if (first == line.npos) return append(result, line) ? WorkerComplete : WorkerLimit;
        const auto last = line.find_last_not_of(" \t");
        std::vector<std::string> tokens;
        if (!tokenizer_.Encode(line.substr(first, last + 1 - first), &tokens).ok()) return WorkerFailed;
        if (tokens.empty()) return append(result, line) ? WorkerComplete : WorkerLimit;
        if (!append(result, line.substr(0, first))) return WorkerLimit;
        ctranslate2::TranslationOptions options;
        options.beam_size = 2;
        options.max_input_length = 0;
        options.max_decoding_length = max_predictions;
        options.length_penalty = 0.2f;
        options.replace_unknowns = true;
        for (size_t offset = 0; offset < tokens.size();) {
            auto end = std::min(offset + tokens_per_segment, tokens.size());
            if (end != tokens.size()) {
                // Prefer the beginning of a new word when splitting a long input line.
                for (auto boundary = end; boundary > end - 32; --boundary) {
                    if (tokens[boundary].starts_with(space_marker)) { end = boundary; break; }
                }
            }
            const std::vector<std::string> segment(tokens.begin() + offset, tokens.begin() + end);
            const auto translations = translator_->translate_batch({segment}, options);
            if (translations.size() != 1 || translations.front().hypotheses.empty()) return WorkerFailed;
            const auto& predicted = translations.front().hypotheses.front();
            if (predicted.size() >= max_predictions) return WorkerLimit;
            std::string decoded;
            if (!tokenizer_.Decode(predicted, &decoded).ok()) return WorkerFailed;
            // The Argos models can return target pieces absent from the source tokenizer's vocabulary.
            for (size_t position = 0; (position = decoded.find(space_marker, position)) != decoded.npos; ++position)
                decoded.replace(position, space_marker.size(), " ");
            const auto content = decoded.find_first_not_of(' ');
            if (content == decoded.npos) return WorkerFailed;
            if (content) decoded.erase(0, content);
            if (offset && separate_words && !append(result, " ")) return WorkerLimit;
            if (!append(result, decoded)) return WorkerLimit;
            offset = end;
        }
        return append(result, line.substr(last + 1)) ? WorkerComplete : WorkerLimit;
    }

    sentencepiece::SentencePieceProcessor tokenizer_;
    std::unique_ptr<ctranslate2::Translator> translator_;
};

WorkerExit translate(TranslationTransfer& transfer) {
    if (transfer.version != protocol_version || !transfer.count || transfer.count > max_blocks) return WorkerMalformed;
    const wchar_t* pair{};
    bool separate_words = true;
    switch (transfer.direction) {
    case Direction::EnglishToChinese: pair = L"en-zh"; separate_words = false; break;
    case Direction::ChineseToEnglish: pair = L"zh-en"; break;
    case Direction::EnglishToJapanese: pair = L"en-ja"; separate_words = false; break;
    case Direction::JapaneseToEnglish: pair = L"ja-en"; break;
    case Direction::EnglishToKorean: pair = L"en-ko"; break;
    case Direction::KoreanToEnglish: pair = L"ko-en"; break;
    default: return WorkerMalformed;
    }
    std::array<std::string_view, max_blocks> inputs{};
    size_t offset{};
    for (size_t i = 0; i < transfer.count; ++i) {
        if (!transfer.source.read(transfer.input, i, offset, inputs[i]) || inputs[i].find('\0') != inputs[i].npos) return WorkerMalformed;
    }
    const auto installation = fs::path(wsnip::win::current_executable()).parent_path();
    ctranslate2::set_log_level(ctranslate2::LogLevel::Off);
    Engine engine(installation / L"models" / pair);
    if (!engine.ready()) return WorkerUnavailable;
    offset = 0;
    for (size_t i = 0; i < transfer.count; ++i) {
        std::string output;
        const auto status = engine.translate(inputs[i], separate_words, output);
        if (status != WorkerComplete) return status;
        if (!transfer.result.append(transfer.output, i, offset, output)) return WorkerLimit;
    }
    transfer.result_count = transfer.count;
    return WorkerComplete;
}
} // namespace

int wmain(int argc, wchar_t** argv) try {
    using namespace wsnip::offline;
    if (argc != 3 || std::wstring_view(argv[1]) != worker_mode) return WorkerMalformed;
    const auto handle = wsnip::win::read_inherited_handle(argv[2]);
    if (!handle) return WorkerMalformed;
    const auto mapping = reinterpret_cast<HANDLE>(handle);
    const auto view = MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(TranslationTransfer));
    CloseHandle(mapping);
    if (!view) return WorkerMalformed;
    const std::unique_ptr<TranslationTransfer, decltype([](TranslationTransfer* data) { UnmapViewOfFile(data); })>
        transfer(static_cast<TranslationTransfer*>(view));
    return translate(*transfer);
} catch (...) {
    return wsnip::offline::WorkerFailed;
}
