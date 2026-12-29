#include "core/image.hpp"

#include <stdexcept>
#include <utility>

namespace wsnip {

Image::Image(const Image& other) {
    *this = other;
}

Image& Image::operator=(const Image& other) {
    if (this == &other) return *this;
    const auto source = other.pixels();
    pixels_.assign(source.begin(), source.end());
    buffer_.reset();
    width_ = other.width_;
    height_ = other.height_;
    return *this;
}

Image Image::from_buffer(int width, int height, size_t count, Buffer pixels) {
    if (!pixels || width <= 0 || height <= 0 || static_cast<uint64_t>(width) * height != count)
        throw std::invalid_argument("inconsistent image buffer");
    if (count > max_pixels) throw std::length_error("image pixel budget exceeded");
    Image image;
    image.width_ = width;
    image.height_ = height;
    image.buffer_ = std::move(pixels);
    return image;
}

Image::Image(int width, int height, uint32_t color) {
    if (width <= 0 || height <= 0) return;
    const auto count = static_cast<uint64_t>(width) * height;
    if (count > max_pixels) throw std::length_error("image pixel budget exceeded");
    width_ = width;
    height_ = height;
    pixels_.assign(static_cast<size_t>(count), color);
}

Image Image::from_pixels(int width, int height, std::vector<uint32_t>&& pixels) {
    if (width <= 0 || height <= 0 || static_cast<uint64_t>(width) * height != pixels.size())
        throw std::invalid_argument("inconsistent image dimensions");
    if (pixels.size() > max_pixels) throw std::length_error("image pixel budget exceeded");
    Image result;
    result.width_ = width;
    result.height_ = height;
    result.pixels_ = std::move(pixels);
    return result;
}

namespace {
size_t bgrx_stride(size_t w, size_t h, size_t count, size_t stride) {
    if (!stride) stride = w;
    // No padding is required after the final row. Avoid overflowing
    // (h - 1) * stride on an invalid source pitch.
    if (!w || !h || stride < w || count < w || h - 1 > (count - w) / stride) return 0;
    return stride;
}

// Reserve the destination once. Initialize and write one batch at a time
// to avoid a separate full-frame pass over a large destination.
template<bool opaque>
Image copy_rows(int width, int height, const uint32_t* pixels, size_t stride) {
    const auto w = static_cast<size_t>(width), h = static_cast<size_t>(height);
    std::vector<uint32_t> result;
    result.reserve(w * h);
    constexpr size_t batch_pixels = 64 * 1024 / sizeof(uint32_t);
    const auto batch = std::max<size_t>(1, batch_pixels / w);
    const auto copy = [](const uint32_t* input, uint32_t* out, size_t count) {
        if constexpr (opaque) {
            for (size_t x = 0; x < count; ++x) out[x] = input[x] | 0xff000000u;
        } else {
            std::copy_n(input, count, out);
        }
    };
    for (size_t y = 0; y < h; y += batch) {
        const auto rows = std::min(batch, h - y);
        result.resize((y + rows) * w);
        if (stride == w) {
            copy(pixels + y * w, result.data() + y * w, rows * w);
        } else {
            for (size_t i = y; i < y + rows; ++i) copy(pixels + i * stride, result.data() + i * w, w);
        }
    }
    return Image::from_pixels(width, height, std::move(result));
}
} // namespace

Image Image::from_bgrx(int width, int height, std::span<const uint32_t> pixels, size_t stride) {
    if (width <= 0 || height <= 0 || static_cast<uint64_t>(width) * height > max_pixels) return {};
    stride = bgrx_stride(width, height, pixels.size(), stride);
    if (!stride) return {};
    return copy_rows<true>(width, height, pixels.data(), stride);
}

bool Image::matches_bgrx(int width, int height, std::span<const uint32_t> pixels, size_t stride, bool transposed) const {
    if (empty() || width != (transposed ? height_ : width_) || height != (transposed ? width_ : height_)) return false;
    stride = bgrx_stride(width, height, pixels.size(), stride);
    if (!stride) return false;
    // Reject an ordinary scroll quickly even when a large header is
    // stationary. Equality still requires every visible pixel.
    constexpr uint32_t rgb = 0x00ffffffu;
    const int cx = width / 2, cy = height / 2;
    const auto middle = transposed ? row(cx)[cy] : row(cy)[cx];
    if ((middle ^ pixels[cy * stride + cx]) & rgb) return false;
    if (!transposed) {
        for (int y = 0; y < height; ++y) {
            const auto* live = pixels.data() + static_cast<size_t>(y) * stride;
            const auto* old = row(y);
            uint32_t diff = 0;
            for (int x = 0; x < width; ++x) diff |= live[x] ^ old[x];
            if (diff & rgb) return false;
        }
        return true;
    }
    // Compare a fixed block in screen order against four consecutive
    // rows in the reference. No temporary transpose or padded loads.
    constexpr int rows = 16, columns = 4;
    for (int top = 0; top < height; top += rows) {
        int x = 0;
        if (top + rows <= height) {
            for (; x + columns <= width; x += columns) {
                uint32_t diff = 0;
                for (int i = 0; i < columns; ++i) {
                    const auto* old = row(x + i) + top;
                    for (int j = 0; j < rows; ++j) diff |= pixels[(top + j) * stride + x + i] ^ old[j];
                }
                if (diff & rgb) return false;
            }
        }
        const int end = std::min(top + rows, height);
        for (; x < width; ++x) {
            const auto* old = row(x);
            uint32_t diff = 0;
            for (int y = top; y < end; ++y) diff |= pixels[static_cast<size_t>(y) * stride + x] ^ old[y];
            if (diff & rgb) return false;
        }
    }
    return true;
}

Image Image::crop(Rect region) const {
    region = intersect(region, bounds());
    if (region.empty()) return {};
    if (region.width() == width_) {
        // Most scroll strips are contiguous. Copy them once without first
        // filling every destination pixel with the default background.
        Image result;
        result.width_ = width_;
        result.height_ = region.height();
        const auto begin = row(region.top);
        result.pixels_.assign(begin, begin + static_cast<size_t>(width_) * result.height_);
        return result;
    }
    return copy_rows<false>(region.width(), region.height(), row(region.top) + region.left, width_);
}

Image Image::rotated_right(std::stop_token stop) const {
    if (stop.stop_requested()) return {};
    Image result(height_, width_);
    for (int y = 0; y < height_; ++y) {
        if (stop.stop_requested()) return {};
        for (int x = 0; x < width_; ++x)
            result.row(x)[height_ - 1 - y] = row(y)[x];
    }
    return result;
}

void Image::flip_horizontal(std::stop_token stop) {
    for (int y = 0; y < height_ && !stop.stop_requested(); ++y)
        std::reverse(row(y), row(y) + width_);
}

void Image::make_opaque() {
    for (auto& pixel : pixels()) pixel |= 0xff000000;
}

namespace {
struct ChannelSum {
    uint32_t blue{}, green{}, red{}, alpha{};

    void add(uint32_t pixel) {
        blue += pixel & 255;
        green += (pixel >> 8) & 255;
        red += (pixel >> 16) & 255;
        alpha += pixel >> 24;
    }
    void subtract(uint32_t pixel) {
        blue -= pixel & 255;
        green -= (pixel >> 8) & 255;
        red -= (pixel >> 16) & 255;
        alpha -= pixel >> 24;
    }
    uint32_t mean(uint32_t count) const {
        return ((alpha / count) << 24) | ((red / count) << 16) | ((green / count) << 8) | (blue / count);
    }
};

void box_pass(const Image& source, Image& dest, int radius, bool horizontal) {
    const int along = horizontal ? source.width() : source.height();
    const int across = horizontal ? source.height() : source.width();
    const auto count = static_cast<uint32_t>(2 * radius + 1);
    for (int line = 0; line < across; ++line) {
        const auto sample = [&](int pos) {
            pos = std::clamp(pos, 0, along - 1);
            return horizontal ? source.row(line)[pos] : source.row(pos)[line];
        };
        ChannelSum sum;
        for (int i = -radius; i <= radius; ++i) sum.add(sample(i));
        for (int pos = 0; pos < along; ++pos) {
            auto* output = horizontal ? dest.row(line) + pos : dest.row(pos) + line;
            *output = sum.mean(count);
            sum.subtract(sample(pos - radius));
            sum.add(sample(pos + radius + 1));
        }
    }
}
} // namespace

void apply_solid_masks(Image& image, Point origin, std::span<const SolidMask> masks) {
    const auto area = image.bounds().offset(origin.x, origin.y);
    for (const auto& mask : masks) {
        const auto covered = intersect(area, mask.bounds);
        for (int y = covered.top; y < covered.bottom; ++y)
            std::fill_n(image.row(y - origin.y) + (covered.left - origin.x), covered.width(), mask.color | 0xff000000u);
    }
}

Image mosaic(const Image& source, Rect bounds, int block_size, std::span<const SolidMask> masks) {
    bounds = intersect(bounds, source.bounds());
    auto out = source.crop(bounds);
    // Mask before filtering so a block straddling a mask cannot sample hidden pixels.
    apply_solid_masks(out, {bounds.left, bounds.top}, masks);
    block_size = std::clamp(block_size, 2, 128);
    for (int y = 0; y < out.height(); y += block_size) {
        for (int x = 0; x < out.width(); x += block_size) {
            const int rows = std::min(block_size, out.height() - y);
            const int columns = std::min(block_size, out.width() - x);
            ChannelSum sum;
            for (int line = 0; line < rows; ++line)
                for (int column = 0; column < columns; ++column)
                    sum.add(out.row(y + line)[x + column]);
            const auto value = sum.mean(static_cast<uint32_t>(rows * columns));
            for (int line = 0; line < rows; ++line) std::fill_n(out.row(y + line) + x, columns, value);
        }
    }
    return out;
}

Image blur(const Image& source, Rect bounds, int radius, std::span<const SolidMask> masks) {
    bounds = intersect(bounds, source.bounds());
    auto out = source.crop(bounds);
    if (out.empty()) return out;
    apply_solid_masks(out, {bounds.left, bounds.top}, masks);
    radius = std::clamp(radius, 1, 40);
    Image scratch(out.width(), out.height());
    // Three separable box passes approximate a Gaussian in linear time.
    for (int pass = 0; pass < 3; ++pass) {
        box_pass(out, scratch, radius, true);
        box_pass(scratch, out, radius, false);
    }
    return out;
}

} // namespace wsnip
