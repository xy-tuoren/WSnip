#pragma once

#include "core/geometry.hpp"

#include <memory>
#include <span>
#include <stop_token>
#include <vector>

namespace wsnip {

// Top-down BGRA8; ordinary screen captures have 255 alpha in every pixel.
class Image {
public:
    // Native pixels may be owned by an opaque resource, such as a bitmap.
    // For an ordinary allocation the pixel address itself is the owner.
    struct Release {
        void (*dispose)(void*) noexcept{};
        void* owner{};
        void operator()(uint32_t* pixels) const noexcept {
            if (dispose) dispose(owner ? owner : pixels);
            else delete[] pixels;
        }
    };
    using Buffer = std::unique_ptr<uint32_t[], Release>;

    Image() = default;
    Image(const Image& other);
    Image& operator=(const Image& other);
    Image(Image&&) noexcept = default;
    Image& operator=(Image&&) noexcept = default;
    Image(int width, int height, uint32_t color = 0xff000000);
    // Adopt a complete, tightly packed BGRA8 buffer without allocating another one.
    static Image from_pixels(int width, int height, std::vector<uint32_t>&& pixels);
    // Transfer a fully initialized, contiguous buffer with its own allocator.
    static Image from_buffer(int width, int height, size_t count, Buffer pixels);
    // Copy the visible BGRX rows as opaque pixels. Stride is in pixels, zero means tightly packed.
    static Image from_bgrx(int width, int height, std::span<const uint32_t> pixels, size_t stride = 0);
    // Compare visible RGB bits in a borrowed frame. A horizontal scroll
    // reference has exchanged axes while the input stays in screen order.
    bool matches_bgrx(int width, int height, std::span<const uint32_t> pixels, size_t stride = 0,
                      bool transposed = false) const;

    int width() const { return width_; }
    int height() const { return height_; }
    Rect bounds() const { return {0, 0, width_, height_}; }
    bool empty() const { return !buffer_ && pixels_.empty(); }
    std::span<uint32_t> pixels() { return {data(), count()}; }
    std::span<const uint32_t> pixels() const { return {data(), count()}; }
    uint32_t* row(int y) { return data() + static_cast<size_t>(y) * width_; }
    const uint32_t* row(int y) const { return data() + static_cast<size_t>(y) * width_; }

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
    Buffer buffer_{};
    uint32_t* data() { return buffer_ ? buffer_.get() : pixels_.data(); }
    const uint32_t* data() const { return buffer_ ? buffer_.get() : pixels_.data(); }
    size_t count() const { return buffer_ ? static_cast<size_t>(width_) * height_ : pixels_.size(); }
};

struct SolidMask {
    Rect bounds;
    uint32_t color;
    bool operator==(const SolidMask&) const = default;
};

// Both the mask and the origin of this image are in full-resolution source pixels.
void apply_solid_masks(Image& image, Point origin, std::span<const SolidMask> masks);
Image mosaic(const Image& source, Rect bounds, int block_size, std::span<const SolidMask> masks = {});
Image blur(const Image& source, Rect bounds, int radius, std::span<const SolidMask> masks = {});

} // namespace wsnip
