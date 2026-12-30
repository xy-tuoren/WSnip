#include "core/png_stream.hpp"

#include <zlib.h>
#include <algorithm>
#include <array>
#include <vector>

namespace wsnip {
namespace {

std::array<uint8_t, 4> big_endian(uint32_t n) {
    return {static_cast<uint8_t>(n >> 24), static_cast<uint8_t>(n >> 16),
            static_cast<uint8_t>(n >> 8), static_cast<uint8_t>(n)};
}

bool chunk(const PngSink& write, const char (&type)[5], std::span<const uint8_t> data) {
    const auto* name = reinterpret_cast<const uint8_t*>(type);
    auto crc = crc32(0, name, 4);
    if (!data.empty()) crc = crc32(crc, data.data(), static_cast<uInt>(data.size()));
    return write(big_endian(static_cast<uint32_t>(data.size()))) && write({name, 4}) &&
           (data.empty() || write(data)) && write(big_endian(static_cast<uint32_t>(crc)));
}

// WIC's scaler can reject partial rows in a very wide image. Compute exact
// area weights in units of 1 / destination length. They sum to source width
// times source height, at most Image::max_pixels, even for a one-pixel output.
uint32_t area_pixel(const Image& image, Point size, int x, int y) {
    const int64_t left = int64_t{x} * image.width(), right = left + image.width();
    const int64_t top = int64_t{y} * image.height(), bottom = top + image.height();
    std::array<int64_t, 4> sum{};
    for (int64_t j = top; j < bottom;) {
        const int sy = static_cast<int>(j / size.y);
        const auto next_y = std::min(bottom, int64_t{sy + 1} * size.y);
        const auto* row = image.row(sy);
        for (int64_t i = left; i < right;) {
            const int sx = static_cast<int>(i / size.x);
            const auto next_x = std::min(right, int64_t{sx + 1} * size.x);
            const auto weight = (next_x - i) * (next_y - j);
            for (int c = 0; c < 4; ++c)
                sum[c] += ((row[sx] >> (c * 8)) & 255u) * weight;
            i = next_x;
        }
        j = next_y;
    }
    const auto total = int64_t{image.width()} * image.height();
    uint32_t pixel{};
    for (int c = 0; c < 4; ++c)
        pixel |= static_cast<uint32_t>((sum[c] + total / 2) / total) << (c * 8);
    return pixel;
}

std::array<uint8_t, 4> straight_rgba(uint32_t pixel) {
    const auto alpha = pixel >> 24;
    if (!alpha) return {};
    const auto channel = [&](int shift) {
        const auto value = std::min((pixel >> shift) & 255u, alpha);
        return static_cast<uint8_t>((value * 255 + alpha / 2) / alpha);
    };
    return {channel(16), channel(8), channel(0), static_cast<uint8_t>(alpha)};
}

} // namespace

bool write_png(const Image& image, Point size, const PngSink& write) {
    if (image.empty() || size.x <= 0 || size.y <= 0 || size.x > image.width() || size.y > image.height() ||
        !write) return false;
    z_stream stream{};
    if (deflateInit(&stream, Z_BEST_SPEED) != Z_OK) return false;
    struct End {
        z_stream& stream;
        ~End() { deflateEnd(&stream); }
    } end{stream};

    constexpr uint8_t signature[]{137, 80, 78, 71, 13, 10, 26, 10};
    std::array<uint8_t, 13> header{};
    std::ranges::copy(big_endian(size.x), header.begin());
    std::ranges::copy(big_endian(size.y), header.begin() + 4);
    header[8] = 8;
    header[9] = 6; // RGBA, non-interlaced.
    if (!write(signature) || !chunk(write, "IHDR", header)) return false;
    const bool scaled = size != Point{image.width(), image.height()};
    constexpr uint8_t resolution[]{0, 0, 14, 196, 0, 0, 14, 196, 1}; // 96 dpi in pixels per metre.
    if (scaled && !chunk(write, "pHYs", resolution)) return false;

    // PNG requires one continuous zlib stream across all IDAT chunks.
    std::vector<uint8_t> output(64 * 1024);
    stream.next_out = output.data();
    stream.avail_out = static_cast<uInt>(output.size());
    const auto compress_block = [&](std::span<uint8_t> bytes, int flush) {
        stream.next_in = bytes.data();
        stream.avail_in = static_cast<uInt>(bytes.size());
        do {
            const int status = deflate(&stream, flush);
            if (status != Z_OK && status != Z_STREAM_END) return false;
            if (!stream.avail_out || status == Z_STREAM_END) {
                const auto used = output.size() - stream.avail_out;
                if (used && !chunk(write, "IDAT", {output.data(), used})) return false;
                stream.next_out = output.data();
                stream.avail_out = static_cast<uInt>(output.size());
            }
            if (status == Z_STREAM_END) return true;
        } while (stream.avail_in || flush == Z_FINISH);
        return true;
    };

    // Buffer partial rows as well as groups of narrow rows. The Sub filter
    // resets at scanline boundaries, independently of the block boundaries.
    std::vector<uint8_t> filtered(64 * 1024);
    size_t used{};
    for (int y = 0; y < size.y; ++y) {
        const auto* row = image.row(y);
        std::array<uint8_t, 4> previous{};
        for (int x = 0; x < size.x; ++x) {
            if (used + 5 > filtered.size()) {
                if (!compress_block({filtered.data(), used}, Z_NO_FLUSH)) return false;
                used = 0;
            }
            if (x == 0) filtered[used++] = 1;
            const auto rgba = straight_rgba(scaled ? area_pixel(image, size, x, y) : row[x]);
            for (size_t c = 0; c < rgba.size(); ++c)
                filtered[used++] = static_cast<uint8_t>(rgba[c] - previous[c]);
            previous = rgba;
        }
    }
    return compress_block({filtered.data(), used}, Z_FINISH) && chunk(write, "IEND", {});
}

} // namespace wsnip
