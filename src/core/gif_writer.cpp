#include "core/gif_writer.hpp"

#include <bit>
#include <cstring>

namespace wsnip {
namespace {
constexpr int64_t centisecond = media_second / 100;

void byte(std::ostream& output, unsigned value) { output.put(static_cast<char>(value & 255)); }

void word(std::ostream& output, unsigned value) {
    byte(output, value);
    byte(output, value >> 8);
}

struct Palette {
    std::array<uint32_t, 256> colors{};
    std::vector<uint8_t> pixels;
    int size{};
};

Palette exact_or_quantized_palette(const Image& image, Rect area) {
    Palette result;
    result.pixels.resize(static_cast<size_t>(area.width()) * area.height());
    constexpr size_t slots = 512;
    std::array<uint32_t, slots> keys{};
    std::array<uint8_t, slots> values{};
    size_t write = 0;
    bool exact = true;
    for (int y = area.top; y < area.bottom && exact; ++y) {
        const auto* row = image.row(y);
        for (int x = area.left; x < area.right; ++x) {
            const uint32_t color = (row[x] & 0x00ffffffu) | 0xff000000u;
            auto slot = (color * 2654435761u) >> 23;
            while (keys[slot] && keys[slot] != color) slot = (slot + 1) % slots;
            if (!keys[slot]) {
                if (result.size == 256) { exact = false; break; }
                keys[slot] = color;
                values[slot] = static_cast<uint8_t>(result.size);
                result.colors[result.size++] = color;
            }
            result.pixels[write++] = values[slot];
        }
    }
    if (exact) return result;

    // 216 colors plus 40 gray levels retain gradients and anti-aliased text.
    result.size = 256;
    for (int r = 0; r < 6; ++r)
        for (int g = 0; g < 6; ++g)
            for (int b = 0; b < 6; ++b)
                result.colors[r * 36 + g * 6 + b] = static_cast<uint32_t>((r * 51 << 16) | (g * 51 << 8) | b * 51);
    for (int i = 0; i < 40; ++i) result.colors[216 + i] = static_cast<uint32_t>((i * 255 + 19) / 39) * 0x010101u;
    write = 0;
    for (int y = area.top; y < area.bottom; ++y) {
        const auto* row = image.row(y);
        for (int x = area.left; x < area.right; ++x) {
            const int r = static_cast<int>((row[x] >> 16) & 255);
            const int g = static_cast<int>((row[x] >> 8) & 255);
            const int b = static_cast<int>(row[x] & 255);
            const int hi = std::max({r, g, b}), low = std::min({r, g, b});
            const int index = hi - low < 12 ? 216 + ((r + 2 * g + b) * 39 + 510) / 1020 :
                ((r + 25) / 51) * 36 + ((g + 25) / 51) * 6 + (b + 25) / 51;
            result.pixels[write++] = static_cast<uint8_t>(index);
        }
    }
    return result;
}

class SubBlocks {
public:
    explicit SubBlocks(std::ostream& stream) : stream_(stream) {}
    void put_code(unsigned code, unsigned bits) {
        pending_ |= code << bits_;
        bits_ += bits;
        while (bits_ >= 8) {
            append(static_cast<char>(pending_ & 255));
            pending_ >>= 8;
            bits_ -= 8;
        }
    }
    void finish() {
        if (bits_) append(static_cast<char>(pending_ & 255));
        flush();
        byte(stream_, 0);
    }
private:
    void append(char value) {
        block_[count_++] = value;
        if (count_ == block_.size()) flush();
    }
    void flush() {
        if (!count_) return;
        byte(stream_, static_cast<unsigned>(count_));
        stream_.write(block_.data(), static_cast<std::streamsize>(count_));
        count_ = 0;
    }
    std::ostream& stream_;
    std::array<char, 255> block_{};
    size_t count_{};
    unsigned pending_{};
    unsigned bits_{};
};

void compress(std::ostream& output, std::span<const uint8_t> indices, unsigned table_bits) {
    byte(output, table_bits);
    SubBlocks blocks(output);
    constexpr unsigned max_code = 4096;
    constexpr unsigned slots = 8192;
    std::array<unsigned, slots> keys{};
    std::array<uint16_t, slots> values;
    const auto clear = 1u << table_bits;
    const auto end = clear + 1;
    auto bits = table_bits + 1;
    auto next = end + 1;
    blocks.put_code(clear, bits);
    unsigned prefix = indices.front();
    for (const auto suffix : indices.subspan(1)) {
        const auto key = ((prefix << 8) | suffix) + 1;
        auto slot = (key * 2654435761u) >> 19;
        while (keys[slot] && keys[slot] != key) slot = (slot + 1) & (slots - 1);
        if (keys[slot] == key) {
            prefix = values[slot];
            continue;
        }
        blocks.put_code(prefix, bits);
        if (next == max_code) {
            blocks.put_code(clear, bits);
            keys.fill(0);
            bits = table_bits + 1;
            next = end + 1;
        } else {
            if (next == (1u << bits)) ++bits;
            keys[slot] = key;
            values[slot] = static_cast<uint16_t>(next++);
        }
        prefix = suffix;
    }
    blocks.put_code(prefix, bits);
    if (next < max_code && next == (1u << bits)) ++bits;
    blocks.put_code(end, bits);
    blocks.finish();
}

Rect changes(const Image& old, const Image& image) {
    if (old.empty()) return image.bounds();
    Rect dirty{image.width(), image.height(), 0, 0};
    const auto bytes = static_cast<size_t>(image.width()) * sizeof(uint32_t);
    for (int y = 0; y < image.height(); ++y) {
        const auto* a = old.row(y);
        const auto* b = image.row(y);
        if (std::memcmp(a, b, bytes) == 0) continue;
        int left = 0, right = image.width();
        while (left < dirty.left && a[left] == b[left]) ++left;
        while (right > dirty.right && right > left && a[right - 1] == b[right - 1]) --right;
        dirty.left = std::min(dirty.left, left);
        dirty.right = std::max(dirty.right, right);
        dirty.top = std::min(dirty.top, y);
        dirty.bottom = y + 1;
    }
    return dirty;
}
} // namespace

GifWriter::GifWriter(std::ostream& output, Point size) : output_(output), size_(size) {
    if (size.x <= 0 || size.y <= 0 || size.x > 65535 || size.y > 65535) return;
    output_.write("GIF89a", 6);
    word(output_, size.x);
    word(output_, size.y);
    byte(output_, 0xf0);
    constexpr char global[] = {0, 0, 0, 0, 0, 0, 0, 0};
    output_.write(global, sizeof(global));
    constexpr unsigned char loop[] = {0x21, 0xff, 11, 'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E', '2', '.', '0', 3, 1, 0, 0, 0};
    output_.write(reinterpret_cast<const char*>(loop), sizeof(loop));
    valid_ = static_cast<bool>(output_);
}

bool GifWriter::add(Image frame, int64_t timestamp) {
    if (!valid() || frame.empty() || Point{frame.width(), frame.height()} != size_) return false;
    if (pending_.empty()) {
        pending_ = std::move(frame);
        return true;
    }
    if (timestamp / centisecond <= start_tick_ ||
        std::memcmp(pending_.pixels().data(), frame.pixels().data(), frame.pixels().size_bytes()) == 0) return true;
    if (!write_pending(timestamp)) return false;
    pending_ = std::move(frame);
    return true;
}

bool GifWriter::finish(int64_t timestamp) {
    if (!valid() || pending_.empty() || !write_pending(timestamp)) return false;
    byte(output_, 0x3b);
    output_.flush();
    finished_ = true;
    return static_cast<bool>(output_);
}

bool GifWriter::write_pending(int64_t until) {
    const auto end = std::max(start_tick_ + 1, (until + centisecond / 2) / centisecond);
    auto dirty = changes(last_, pending_);
    if (dirty.empty()) dirty = {0, 0, 1, 1};
    while (start_tick_ < end && output_) {
        const int ticks = static_cast<int>(std::min<int64_t>(65535, end - start_tick_));
        write_frame(dirty, ticks);
        start_tick_ += ticks;
        dirty = {0, 0, 1, 1};
    }
    last_ = std::move(pending_);
    valid_ = static_cast<bool>(output_);
    return valid_;
}

void GifWriter::write_frame(Rect dirty, int ticks) {
    const auto palette = exact_or_quantized_palette(pending_, dirty);
    const auto palette_bits = std::max(2, static_cast<int>(std::bit_width(static_cast<unsigned>(palette.size - 1))));
    const char control[] = {0x21, static_cast<char>(0xf9), 4, 4}; // Keep the rectangle for the next frame.
    output_.write(control, sizeof(control));
    word(output_, ticks);
    word(output_, 0);
    byte(output_, 0x2c);
    word(output_, dirty.left);
    word(output_, dirty.top);
    word(output_, dirty.width());
    word(output_, dirty.height());
    byte(output_, 0x80 | (palette_bits - 1));
    for (int i = 0; i < (1 << palette_bits); ++i) {
        byte(output_, palette.colors[i] >> 16);
        byte(output_, palette.colors[i] >> 8);
        byte(output_, palette.colors[i]);
    }
    compress(output_, palette.pixels, static_cast<unsigned>(palette_bits));
}

} // namespace wsnip
