#include "core/image.hpp"

#include <stdexcept>
#include <utility>

namespace wsnip {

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
    Image result(region.width(), region.height());
    for (int y = 0; y < result.height(); ++y)
        std::copy_n(row(region.top + y) + region.left, result.width(), result.row(y));
    return result;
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
    for (auto& pixel : pixels_) pixel |= 0xff000000;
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

Image mosaic(const Image& source, Rect bounds, int block_size) {
    auto out = source.crop(bounds);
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

Image blur(const Image& source, Rect bounds, int radius) {
    auto out = source.crop(bounds);
    if (out.empty()) return out;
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
