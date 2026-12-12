#include "core/recording.hpp"

#include <cmath>

namespace wsnip {

Rect adjust_recording_region(Rect start, Handle grip, Point delta, Rect monitor, int minimum) {
    if (start.empty() || intersect(start, monitor) != start) return start;
    if (grip == Handle::None) return move_inside(start, delta, monitor);
    // Use displacement from the original grab point, even when the user grabs the edge of a grip.
    const auto anchor = handle_point(start, grip);
    auto next = resize(start, grip, {anchor.x + delta.x, anchor.y + delta.y}, monitor);
    const int width = std::clamp(minimum, 1, start.width());
    const int height = std::clamp(minimum, 1, start.height());
    if (next.left != start.left) next.left = std::min(next.left, start.right - width);
    if (next.right != start.right) next.right = std::max(next.right, start.left + width);
    if (next.top != start.top) next.top = std::min(next.top, start.bottom - height);
    if (next.bottom != start.bottom) next.bottom = std::max(next.bottom, start.top + height);
    return next;
}

Rect recording_panel_bounds(Rect region, Rect work, Point panel_size, int gap) {
    const auto [width, height] = panel_size;
    if (width <= 0 || height <= 0) return {};
    if (region.empty() || work.empty() || width > work.width() || height > work.height()) return {};
    const auto frame = region.inflated(gap);
    const int x = std::clamp(region.right - width, work.left, work.right - width);
    const int y = std::clamp(region.top, work.top, work.bottom - height);
    const std::array anchors{Point{x, frame.bottom}, Point{x, frame.top - height},
                            Point{frame.right, y}, Point{frame.left - width, y}};
    for (const auto p : anchors) {
        const Rect bounds{p.x, p.y, p.x + width, p.y + height};
        if (intersect(bounds, work) == bounds && intersect(bounds, frame).empty()) return bounds;
    }
    // Full-screen and nearly full-screen regions need their controls inside the capture.
    const int inner_x = std::clamp(std::min(region.right, work.right) - width - gap, work.left, work.right - width);
    const int inner_y = std::clamp(std::max(region.top, work.top) + gap, work.top, work.bottom - height);
    return {inner_x, inner_y, inner_x + width, inner_y + height};
}

Point recording_size(Point source, RecordingOptions options) {
    if (source.x < 2 || source.y < 2) return {};
    const bool gif = options.format == RecordingFormat::Gif;
    const int side = options.quality == RecordingQuality::Standard ? (gif ? 720 : 1280) :
                     options.quality == RecordingQuality::High ? (gif ? 1080 : 1920) : (gif ? 1600 : 4096);
    const auto max_area = gif ? 1600.0 * 1200 : 4096.0 * 2304;
    const double scale = std::min({1.0, static_cast<double>(side) / std::max(source.x, source.y),
        std::sqrt(max_area / (static_cast<double>(source.x) * source.y))});
    const auto dimension = [gif, scale](int value) {
        if (gif) return std::max(1, static_cast<int>(std::lround(value * scale)));
        // NV12 is 4:2:0. Floor to an even pixel without exceeding the codec's size budget.
        return std::max(2, static_cast<int>(value * scale) & ~1);
    };
    return {dimension(source.x), dimension(source.y)};
}

int recording_rate(RecordingOptions options, int display_rate) {
    if (options.format == RecordingFormat::Gif)
        return options.quality == RecordingQuality::Standard ? 8 : options.quality == RecordingQuality::High ? 12 : 16;
    return options.frames_per_second == 0 ? std::clamp(display_rate, 24, 120) : options.frames_per_second == 60 ? 60 : 30;
}

uint32_t recording_bitrate(Point size, int fps, RecordingQuality quality) {
    const double factor = quality == RecordingQuality::Standard ? 0.095 : quality == RecordingQuality::High ? 0.16 : 0.24;
    const double bit_rate = static_cast<double>(size.x) * size.y * fps * factor;
    return static_cast<uint32_t>(std::clamp(bit_rate, 400'000.0, 54'000'000.0));
}

Point recording_pixel_extent(Point source, Point output) {
    // Padding removal for NV12 does not resample the source pixels.
    if (((output.x | output.y) & 1) == 0 && source.x >= output.x && source.x - output.x <= 1 &&
        source.y >= output.y && source.y - output.y <= 1) return output;
    return source;
}

namespace {
Image resample(RecordingRows rows, Point size, uint32_t alpha) {
    const auto [pixels, source, stride] = rows;
    Image scaled(size.x, size.y);
    // A bounded four-tap box filter keeps text edges while avoiding a full-size intermediate.
    std::vector<int> from(static_cast<size_t>(size.x)), to(static_cast<size_t>(size.x));
    const auto sample = [](int index, int offset, int source_length, int dest_length) {
        return std::min(source_length - 1, static_cast<int>((4ll * index + offset) * source_length / (4ll * dest_length)));
    };
    for (int x = 0; x < size.x; ++x) {
        from[x] = sample(x, 1, source.x, size.x);
        to[x] = sample(x, 3, source.x, size.x);
    }
    for (int y = 0; y < size.y; ++y) {
        const auto* row_a = pixels.data() + static_cast<size_t>(sample(y, 1, source.y, size.y)) * stride;
        const auto* row_b = pixels.data() + static_cast<size_t>(sample(y, 3, source.y, size.y)) * stride;
        auto* out = scaled.row(y);
        for (int x = 0; x < size.x; ++x) {
            const uint32_t a = row_a[from[x]], b = row_a[to[x]], c = row_b[from[x]], d = row_b[to[x]];
            const uint32_t rb = (((a & 0xff00ff) + (b & 0xff00ff) + (c & 0xff00ff) + (d & 0xff00ff) + 0x020002) >> 2) & 0xff00ff;
            const uint32_t ag = ((((a >> 8) & 0xff00ff) + ((b >> 8) & 0xff00ff) + ((c >> 8) & 0xff00ff) +
                                  ((d >> 8) & 0xff00ff) + 0x020002) >> 2) & 0xff00ff;
            out[x] = rb | (ag << 8) | alpha;
        }
    }
    return scaled;
}

bool same_bgrx(RecordingRows rows, const Image& previous) {
    // Compare all RGB bits. A row at a time allows a vectorized comparison
    // on still pages and an early exit when the page starts moving.
    for (int y = 0; y < previous.height(); ++y) {
        const auto* row = rows.pixels.data() + static_cast<size_t>(y) * rows.stride;
        const auto* old = previous.row(y);
        uint32_t diff = 0;
        for (int x = 0; x < previous.width(); ++x) diff |= row[x] ^ old[x];
        if (diff & 0x00ffffffu) return false;
    }
    return true;
}
} // namespace

Image scale_recording_frame(const Image& source, Point size) {
    if (source.empty() || size.x <= 0 || size.y <= 0) return {};
    if (size == Point{source.width(), source.height()}) return source;
    if (recording_pixel_extent({source.width(), source.height()}, size) == size) {
        return source.crop({0, 0, size.x, size.y});
    }
    return resample({source.pixels(), {source.width(), source.height()}, static_cast<size_t>(source.width())}, size, 0);
}

std::optional<Image> recording_from_bgrx(RecordingRows rows, Point size, const Image* previous) {
    const auto source = rows.size;
    if (size.x <= 0 || size.y <= 0 || size.x > source.x || size.y > source.y ||
        static_cast<uint64_t>(source.x) * source.y > Image::max_pixels) return Image{};
    const auto width = static_cast<size_t>(source.x);
    if (!rows.stride) rows.stride = width;
    // The mapped range only needs to include the visible part of its final row.
    if (rows.stride < width || rows.pixels.size() < width ||
        static_cast<size_t>(source.y - 1) > (rows.pixels.size() - width) / rows.stride) return Image{};
    if (previous && previous->bounds() != Rect{0, 0, size.x, size.y}) previous = nullptr;
    if (recording_pixel_extent(source, size) != size) {
        auto reduced = resample(rows, size, 0xff000000u);
        if (previous && std::ranges::equal(reduced.pixels(), previous->pixels())) return std::nullopt;
        return reduced;
    }
    if (previous && same_bgrx(rows, *previous)) return std::nullopt;
    if (source == size && rows.stride == width) {
        const auto pixels = rows.pixels.first(width * source.y);
        auto frame = Image::from_pixels(size.x, size.y, {pixels.begin(), pixels.end()});
        frame.make_opaque();
        return frame;
    }
    Image cropped(size.x, size.y);
    for (int y = 0; y < size.y; ++y) {
        const auto* row = rows.pixels.data() + static_cast<size_t>(y) * rows.stride;
        auto* out = cropped.row(y);
        for (int x = 0; x < size.x; ++x) out[x] = row[x] | 0xff000000u;
    }
    return cropped;
}

size_t nv12_bytes(Point size) {
    if (size.x <= 0 || size.y <= 0 || size.x % 2 || size.y % 2) return 0;
    const auto pixels = static_cast<uint64_t>(size.x) * size.y;
    if (pixels > Image::max_pixels) return 0;
    return static_cast<size_t>(pixels + pixels / 2);
}

bool encode_nv12(const Image& source, std::span<uint8_t> destination) {
    const auto bytes = nv12_bytes({source.width(), source.height()});
    if (!bytes || destination.size() != bytes) return false;
    const auto width = source.width();
    auto* luma = destination.data();
    auto* chroma = luma + source.pixels().size();
    const auto red = [](uint32_t pixel) { return static_cast<int>((pixel >> 16) & 255); };
    const auto green = [](uint32_t pixel) { return static_cast<int>((pixel >> 8) & 255); };
    const auto blue = [](uint32_t pixel) { return static_cast<int>(pixel & 255); };
    const auto y709 = [&](uint32_t pixel) {
        return static_cast<uint8_t>(16 + ((47 * red(pixel) + 157 * green(pixel) + 16 * blue(pixel) + 128) >> 8));
    };
    for (int y = 0; y < source.height(); y += 2) {
        const auto* top = source.row(y);
        const auto* bottom = source.row(y + 1);
        auto* first = luma + static_cast<size_t>(y) * width;
        auto* second = first + width;
        for (int x = 0; x < width; x += 2) {
            const auto a = top[x], b = top[x + 1], c = bottom[x], d = bottom[x + 1];
            first[x] = y709(a);
            first[x + 1] = y709(b);
            second[x] = y709(c);
            second[x + 1] = y709(d);
            const int r = red(a) + red(b) + red(c) + red(d);
            const int g = green(a) + green(b) + green(c) + green(d);
            const int bl = blue(a) + blue(b) + blue(c) + blue(d);
            *chroma++ = static_cast<uint8_t>(128 + ((-26 * r - 87 * g + 113 * bl + 512) >> 10));
            *chroma++ = static_cast<uint8_t>(128 + ((112 * r - 102 * g - 10 * bl + 512) >> 10));
        }
    }
    return true;
}

void RecordingClock::resume(int64_t at) {
    if (running_) return;
    running_ = true;
    segment_ = at;
}

void RecordingClock::pause(int64_t timestamp) {
    if (!running_) return;
    elapsed_ = at(timestamp);
    running_ = false;
}

int64_t RecordingClock::at(int64_t timestamp) const {
    return elapsed_ + (running_ ? std::max<int64_t>(0, timestamp - segment_) : 0);
}

} // namespace wsnip
