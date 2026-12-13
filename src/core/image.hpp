#pragma once

#include "core/geometry.hpp"

#include <span>
#include <stop_token>
#include <vector>

namespace wsnip {

// Top-down BGRA8; ordinary screen captures have 255 alpha in every pixel.
class Image {
public:
    Image() = default;
    Image(int width, int height, uint32_t color = 0xff000000);
    // Adopt a complete, tightly packed BGRA8 buffer without allocating another one.
    static Image from_pixels(int width, int height, std::vector<uint32_t>&& pixels);
    // Copy the visible BGRX rows as opaque pixels. Stride is in pixels, zero means tightly packed.
    static Image from_bgrx(int width, int height, std::span<const uint32_t> pixels, size_t stride = 0);

    int width() const { return width_; }
    int height() const { return height_; }
    Rect bounds() const { return {0, 0, width_, height_}; }
    bool empty() const { return pixels_.empty(); }
    std::span<uint32_t> pixels() { return pixels_; }
    std::span<const uint32_t> pixels() const { return pixels_; }
    uint32_t* row(int y) { return pixels_.data() + static_cast<size_t>(y) * width_; }
    const uint32_t* row(int y) const { return pixels_.data() + static_cast<size_t>(y) * width_; }

    Image crop(Rect region) const;
    Image rotated_right(std::stop_token stop = {}) const;
    // A cancelled in-place flip leaves a partial result. Only pass a token on a disposable copy.
    void flip_horizontal(std::stop_token stop = {});
    void make_opaque();

    static constexpr uint64_t max_pixels = 128ull * 1024 * 1024;

private:
    int width_{};
    int height_{};
    std::vector<uint32_t> pixels_;
};

Image mosaic(const Image& source, Rect bounds, int block_size);
Image blur(const Image& source, Rect bounds, int radius);

} // namespace wsnip
