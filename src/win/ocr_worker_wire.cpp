#include "win/ocr_worker_detail.hpp"

#include <cstring>
#include <limits>

namespace wsnip::win::ocr_worker_detail {
namespace {
static_assert(sizeof(wchar_t) == 2 && sizeof(Rect) == 16);

class Writer {
public:
    explicit Writer(std::span<std::byte> buffer) : buffer_(buffer) {}

    template<class T> bool put(const T& value) { return bytes(std::as_bytes(std::span(&value, 1))); }

    bool count(size_t value) {
        return value <= std::numeric_limits<uint32_t>::max() && put(static_cast<uint32_t>(value));
    }

    bool text(std::wstring_view value) {
        return count(value.size()) && bytes(std::as_bytes(std::span(value.data(), value.size())));
    }

    size_t size() const { return size_; }

private:
    bool bytes(std::span<const std::byte> value) {
        if (value.size() > buffer_.size() - size_) return false;
        if (!value.empty()) std::memcpy(buffer_.data() + size_, value.data(), value.size());
        size_ += value.size();
        return true;
    }

    std::span<std::byte> buffer_;
    size_t size_{};
};

class Reader {
public:
    explicit Reader(std::span<const std::byte> buffer) : buffer_(buffer) {}

    template<class T> bool get(T& value) { return bytes(std::as_writable_bytes(std::span(&value, 1))); }

    bool count(uint32_t& value, size_t minimum_item_bytes) {
        return get(value) && value <= buffer_.size() / minimum_item_bytes;
    }

    bool text(std::wstring& value) {
        uint32_t units{};
        if (!count(units, sizeof(wchar_t))) return false;
        value.resize(units);
        return bytes(std::as_writable_bytes(std::span(value.data(), value.size())));
    }

    bool bounds(Rect& rect, Rect image) {
        return get(rect) && !rect.empty() && intersect(rect, image) == rect;
    }

    bool empty() const { return buffer_.empty(); }

private:
    bool bytes(std::span<std::byte> value) {
        if (value.size() > buffer_.size()) return false;
        if (!value.empty()) std::memcpy(value.data(), buffer_.data(), value.size());
        buffer_ = buffer_.subspan(value.size());
        return true;
    }

    std::span<const std::byte> buffer_;
};

bool put_text(Writer& writer, const OcrResult& result) {
    if (!writer.count(result.lines.size())) return false;
    for (const auto& line : result.lines) {
        if (!writer.put(line.bounds) || !writer.text(line.text) || !writer.count(line.words.size())) return false;
        for (const auto& word : line.words)
            if (!writer.put(word.bounds) || !writer.text(word.text)) return false;
    }
    if (!writer.count(result.table ? result.table->rows.size() : 0)) return false;
    if (!result.table) return true;
    // Table recovery already ran in the child. Only the finished cells are needed by the UI.
    for (const auto& row : result.table->rows) {
        if (!writer.count(row.size())) return false;
        for (const auto& cell : row)
            if (!writer.text(cell)) return false;
    }
    return true;
}

bool get_text(Reader& reader, OcrResult& result, Rect image, Operation operation) {
    uint32_t lines{};
    if (!reader.count(lines, sizeof(Rect) + 2 * sizeof(uint32_t))) return false;
    result.lines.reserve(lines);
    for (uint32_t i = 0; i < lines; ++i) {
        OcrLine line;
        uint32_t words{};
        if (!reader.bounds(line.bounds, image) || !reader.text(line.text) || line.text.empty() ||
            !reader.count(words, sizeof(Rect) + sizeof(uint32_t))) return false;
        line.words.reserve(words);
        for (uint32_t j = 0; j < words; ++j) {
            OcrWord word;
            if (!reader.bounds(word.bounds, line.bounds) || !reader.text(word.text) || word.text.empty()) return false;
            line.words.push_back(std::move(word));
        }
        result.lines.push_back(std::move(line));
    }
    uint32_t rows{};
    if (!reader.count(rows, sizeof(uint32_t))) return false;
    if (!rows) return true;
    if (operation != Operation::Text) return false;
    auto& table = result.table.emplace();
    table.rows.reserve(rows);
    size_t columns{};
    for (uint32_t i = 0; i < rows; ++i) {
        uint32_t cells{};
        if (!reader.count(cells, sizeof(uint32_t)) || !cells || (columns && columns != cells)) return false;
        columns = cells;
        auto& row = table.rows.emplace_back(cells);
        for (auto& cell : row)
            if (!reader.text(cell)) return false;
    }
    return true;
}
} // namespace

std::optional<size_t> write_response(std::span<std::byte> buffer, Operation operation, const Response& response) {
    if (response.text.status != OcrStatus::Complete) return 0;
    Writer writer(buffer);
    if (operation == Operation::Sensitive) {
        if (!writer.count(response.masks.size())) return {};
        for (auto box : response.masks)
            if (!writer.put(box)) return {};
    } else if (!put_text(writer, response.text)) return {};
    return writer.size();
}

std::optional<Response> read_response(std::span<const std::byte> buffer, Operation operation, OcrStatus status, Rect bounds) {
    Response result{{status}, {}};
    if (status != OcrStatus::Complete) return buffer.empty() ? std::optional(std::move(result)) : std::nullopt;
    Reader reader(buffer);
    if (operation == Operation::Sensitive) {
        uint32_t masks{};
        if (!reader.count(masks, sizeof(Rect))) return {};
        result.masks.resize(masks);
        for (auto& box : result.masks)
            if (!reader.bounds(box, bounds)) return {};
    } else if (!get_text(reader, result.text, bounds, operation)) return {};
    if (!reader.empty()) return {};
    return result;
}

} // namespace wsnip::win::ocr_worker_detail
