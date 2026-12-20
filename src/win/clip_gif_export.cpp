#include "win/clip_gif_export.hpp"

#include "core/clip_crop.hpp"
#include "core/gif_writer.hpp"

#include <fstream>
#include <utility>

namespace wsnip::win {
namespace {
constexpr auto cancelled = HRESULT_FROM_WIN32(ERROR_CANCELLED);
constexpr auto write_error = HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);
constexpr auto tick = media_second / 100;

struct GifProfile { int long_side; int fps; };

GifProfile profile(ClipGifQuality quality) {
    switch (quality) {
    case ClipGifQuality::Compact: return {640, 10};
    case ClipGifQuality::Crisp: return {1280, 15};
    default: return {960, 12};
    }
}

// GIF stores centiseconds. Round cumulative offsets to avoid drift across joins.
int64_t gif_time(int64_t time) {
    return (time / tick + (time % tick >= tick / 2)) * tick;
}

Point gif_size(Point source, int long_side) {
    const int extent = std::max(source.x, source.y);
    if (extent <= long_side) return source;
    const auto scale = [extent, long_side](int value) { return std::max(1, (value * long_side + extent / 2) / extent); };
    return {scale(source.x), scale(source.y)};
}

HRESULT finish_gif(GifWriter& writer, std::ofstream& file, int64_t duration) {
    if (!writer.finish(std::max(tick, gif_time(duration)))) return write_error;
    file.close();
    return file ? S_OK : write_error;
}

HRESULT trim_gif(const std::filesystem::path& source, const std::filesystem::path& destination,
                 std::span<const ClipRange> ranges, std::stop_token stop, const ClipExportOptions& options) {
    GifClipReader reader;
    const auto opened = reader.open(source, stop);
    if (FAILED(opened)) return opened;
    auto size = reader.info().size;
    auto crop = options.crop;
    if (crop) {
        crop = clip_crop_rect(size, *crop, false);
        if (crop->empty()) return E_INVALIDARG;
        size = {crop->width(), crop->height()};
    }
    int64_t interval = 0;
    if (options.gif_quality) {
        const auto preset = profile(*options.gif_quality);
        size = gif_size(size, preset.long_side);
        interval = media_second / preset.fps;
    }
    std::ofstream file(destination, std::ios::binary | std::ios::trunc);
    GifWriter writer(file, size);
    int64_t offset = 0;
    for (auto range : ranges) {
        if (stop.stop_requested()) return cancelled;
        range.end = std::min(range.end, reader.info().duration);
        if (range.start >= range.end) return E_INVALIDARG;
        const auto start = clip_output_time(offset, options.speed);
        const auto limit = std::max(tick, gif_time(clip_output_time(offset + range.duration(), options.speed)));
        int64_t last = -1;
        for (size_t i = reader.frame_index(range.start); i < reader.count() && reader.start(i) < range.end; ++i) {
            const auto source_elapsed = std::max<int64_t>(0, reader.start(i) - range.start);
            const auto time = gif_time(clip_output_time(offset + source_elapsed, options.speed));
            const auto elapsed = clip_output_time(offset + source_elapsed, options.speed) - start;
            if (time >= limit) break;
            if (last >= 0 && elapsed - last < interval) continue;
            if (!reader.frame(i, stop)) return stop.stop_requested() ? cancelled : E_FAIL;
            if (crop) {
                auto image = reader.image().crop(*crop);
                if (Point{image.width(), image.height()} != size) image = scale_recording_frame(image, size);
                if (!writer.add(std::move(image), time)) return write_error;
            } else if (!writer.add(scale_recording_frame(reader.image(), size), time)) return write_error;
            last = elapsed;
        }
        offset += range.duration();
    }
    return finish_gif(writer, file, clip_output_time(offset, options.speed));
}

HRESULT append_mp4_gif_range(Mp4ClipReader& reader, GifWriter& writer, ClipRange range, int64_t offset, int64_t interval,
                             Point size, std::optional<Rect> crop, ClipSpeed speed, std::stop_token stop) {
    if (stop.stop_requested()) return cancelled;
    auto status = reader.seek(range.start);
    if (FAILED(status)) return status;
    ClipSample held, next;
    std::optional<int64_t> emitted;
    Image frame;
    bool eof = false;
    const auto start = clip_output_time(offset, speed);
    const auto end = clip_output_time(offset + range.duration(), speed);
    const auto limit = std::max(tick, gif_time(end));
    for (auto at = start; at < end;) {
        const auto time = gif_time(at);
        if (time >= limit) break;
        const auto source_elapsed = at == start ? 0 :
            std::clamp<int64_t>(clip_source_time(at, speed) - offset, 0, range.duration() - 1);
        // Keep only the current decoded sample and one future sample. A held
        // frame consumes no extra pixel copy or GIF tile at later ticks.
        while (!eof && (!next.sample || next.time <= range.start + source_elapsed)) {
            if (stop.stop_requested()) return cancelled;
            if (next.sample) held = std::move(next);
            if (FAILED(status = reader.read(next))) return status;
            eof = next.kind == ClipSample::Kind::End;
        }
        const auto& sample = held.sample ? held : next;
        if (!sample.sample) return E_FAIL;
        if (sample.time != emitted) {
            if (stop.stop_requested()) return cancelled;
            if (FAILED(status = reader.image(sample, frame, crop))) return status;
            if (!writer.add(scale_recording_frame(frame, size), time)) return write_error;
            emitted = sample.time;
        }
        if (eof || end - at <= interval) break;
        at += interval;
    }
    // A very short segment can disappear when both bounds round to the same tick.
    return stop.stop_requested() ? cancelled : S_OK;
}

HRESULT convert_mp4(const std::filesystem::path& source, const std::filesystem::path& destination,
                    std::span<ClipRange> ranges, std::stop_token stop, const ClipExportOptions& options) {
    Mp4ClipReader reader;
    auto status = reader.open(source, false);
    if (FAILED(status)) return status;
    auto size = reader.info().size;
    auto crop = options.crop;
    if (crop) {
        // Match the crop that MP4 preview and full-resolution snapshots use.
        crop = clip_crop_rect(size, *crop, true);
        if (crop->empty()) return E_INVALIDARG;
        size = {crop->width(), crop->height()};
    }
    int64_t duration = 0;
    for (auto& range : ranges) {
        range.end = std::min(range.end, reader.info().duration);
        if (range.start >= range.end) return E_INVALIDARG;
        duration += range.duration();
    }
    const auto preset = profile(options.gif_quality.value_or(ClipGifQuality::Balanced));
    const auto output_duration = clip_output_time(duration, options.speed);
    if (output_duration > max_mp4_to_gif_duration) return gif_duration_limit_exceeded;
    size = gif_size(size, preset.long_side);
    // Reserve one first sample for every segment when setting the sampling
    // interval. Long clips get fewer samples per second, with no duration loss.
    const auto slots = 361 - static_cast<int64_t>(ranges.size());
    const auto interval = std::max(media_second / preset.fps, output_duration / slots + (output_duration % slots != 0));
    std::ofstream file(destination, std::ios::binary | std::ios::trunc);
    GifWriter writer(file, size);
    if (!writer.valid()) return write_error;
    int64_t offset = 0;
    for (const auto range : ranges) {
        status = append_mp4_gif_range(reader, writer, range, offset, interval, size, crop, options.speed, stop);
        if (FAILED(status)) return status;
        offset += range.duration();
    }
    return finish_gif(writer, file, output_duration);
}
} // namespace

HRESULT export_clip_gif(const std::filesystem::path& source, const std::filesystem::path& destination, RecordingFormat source_format,
                        std::span<ClipRange> ranges, std::stop_token stop, const ClipExportOptions& options) {
    return source_format == RecordingFormat::Mp4 ? convert_mp4(source, destination, ranges, stop, options)
                                                 : trim_gif(source, destination, ranges, stop, options);
}

} // namespace wsnip::win
