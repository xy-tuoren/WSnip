#include "win/clip_export.hpp"

#include "core/audio_timeline.hpp"
#include "core/clip_crop.hpp"
#include "core/gif_writer.hpp"
#include "win/mp4_writer.hpp"

#include <fstream>

namespace wsnip::win {
namespace {
constexpr auto cancelled = HRESULT_FROM_WIN32(ERROR_CANCELLED);
constexpr auto write_error = HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);

class ClipStagingFile {
public:
    ~ClipStagingFile() { if (!path.empty()) DeleteFileW(path.c_str()); }
    HRESULT reserve(const std::filesystem::path& destination, RecordingFormat format) {
        GUID id{};
        const auto status = CoCreateGuid(&id);
        if (FAILED(status)) return status;
        wchar_t suffix[39]{};
        if (!StringFromGUID2(id, suffix, static_cast<int>(std::size(suffix)))) return E_FAIL;
        auto candidate = destination.parent_path() / (std::wstring(L".WSnip-") + suffix +
            (format == RecordingFormat::Gif ? L".gif" : L".mp4"));
        const auto file = CreateFileW(candidate.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
        CloseHandle(file);
        path = std::move(candidate);
        return S_OK;
    }
    std::filesystem::path path;
};

HRESULT trim_gif(const std::filesystem::path& source, const std::filesystem::path& destination,
                 std::span<const ClipRange> ranges, std::stop_token stop, std::optional<Rect> crop) {
    GifClipReader reader;
    const auto opened = reader.open(source, stop);
    if (FAILED(opened)) return opened;
    // GIF stores centiseconds. Round cumulative offsets so that errors do
    // not add up as the writer joins more frames or segments.
    constexpr auto tick = media_second / 100;
    const auto rounded = [](int64_t time) { return (time / tick + (time % tick >= tick / 2)) * tick; };
    auto size = reader.info().size;
    if (crop) {
        crop = clip_crop_rect(size, *crop, false);
        if (crop->empty()) return E_INVALIDARG;
        size = {crop->width(), crop->height()};
    }
    std::ofstream file(destination, std::ios::binary | std::ios::trunc);
    GifWriter writer(file, size);
    int64_t offset = 0;
    for (auto range : ranges) {
        range.end = std::min(range.end, reader.info().duration);
        if (range.start >= range.end) return E_INVALIDARG;
        const auto limit = std::max(tick, rounded(offset + range.duration()));
        for (size_t i = reader.frame_index(range.start); i < reader.count() && reader.start(i) < range.end; ++i) {
            const auto time = rounded(offset + std::max<int64_t>(0, reader.start(i) - range.start));
            if (time >= limit) break;
            if (!reader.frame(i, stop)) return stop.stop_requested() ? cancelled : E_FAIL;
            if (!writer.add(crop ? reader.image().crop(*crop) : reader.image(), time)) return write_error;
        }
        offset += range.duration();
    }
    if (!writer.finish(std::max(tick, rounded(offset)))) return write_error;
    file.close();
    return file ? S_OK : write_error;
}

HRESULT write_audio(Mp4ClipReader& reader, Mp4Writer& writer, const ClipSample& sample, ClipRange range,
                    int64_t offset, std::vector<int16_t>& pcm, int64_t& written) {
    if (sample.time >= range.end) return S_OK;
    auto status = reader.audio(sample, pcm);
    if (FAILED(status)) return status;
    const auto packet = audio_frame_at(sample.time);
    const auto clip_start = audio_frame_at(range.start);
    const auto output_start = audio_frame_at(offset);
    const auto output_length = audio_frame_at(offset + range.duration()) - output_start;
    const auto clip_end = std::min(audio_frame_at(range.end), clip_start + output_length);
    const auto first = std::max({packet, clip_start, clip_start + written});
    const auto last = std::min(clip_end, packet + static_cast<int64_t>(pcm.size() / audio_channels));
    if (first >= last) return S_OK;
    const auto data = std::span<const int16_t>(pcm).subspan(static_cast<size_t>(first - packet) * audio_channels,
                                                          static_cast<size_t>(last - first) * audio_channels);
    if (FAILED(status = writer.add_audio(data, output_start + first - clip_start))) return status;
    written = last - clip_start;
    return S_OK;
}

HRESULT append_mp4(Mp4ClipReader& reader, Mp4Writer& writer, ClipRange range, int64_t offset,
                   Image& frame, std::vector<int16_t>& pcm, std::stop_token stop, std::optional<Rect> crop) {
    auto status = reader.seek(range.start);
    if (FAILED(status)) return status;
    const bool audio = reader.info().audio;
    ClipSample sample, before;
    int64_t audio_written = 0;
    bool video_written = false;
    bool video_done = false;
    while (!stop.stop_requested()) {
        if (FAILED(status = reader.read(sample, audio))) return status;
        if (sample.kind == ClipSample::Kind::End) break;
        if (sample.kind == ClipSample::Kind::Audio) {
            if (FAILED(status = write_audio(reader, writer, sample, range, offset, pcm, audio_written))) return status;
            if (video_done && sample.time >= range.end) break;
            continue;
        }
        if (sample.kind != ClipSample::Kind::Video) continue;
        if (sample.time < range.start) { before = sample; continue; }
        if (!video_written && sample.time > range.start && before.sample) {
            if (FAILED(status = reader.image(before, frame, crop)) || FAILED(status = writer.add(frame, offset))) return status;
            before = {};
            video_written = true;
        }
        if (sample.time >= range.end) {
            video_done = true;
            if (!audio || audio_written >= audio_frame_at(range.end) - audio_frame_at(range.start)) break;
            continue;
        }
        if (FAILED(status = reader.image(sample, frame, crop)) ||
            FAILED(status = writer.add(frame, offset + (video_written ? sample.time - range.start : 0)))) return status;
        video_written = true;
    }
    if (stop.stop_requested()) return cancelled;
    if (!video_written && before.sample) {
        if (FAILED(status = reader.image(before, frame, crop)) || FAILED(status = writer.add(frame, offset))) return status;
        video_written = true;
    }
    return video_written ? S_OK : E_FAIL;
}

HRESULT trim_mp4(const std::filesystem::path& source, const std::filesystem::path& destination,
                 std::span<const ClipRange> ranges, std::stop_token stop, std::optional<Rect> crop) {
    Mp4ClipReader reader;
    auto status = reader.open(source, true);
    if (FAILED(status)) return status;
    const auto& info = reader.info();
    auto size = info.size;
    if (crop) {
        crop = clip_crop_rect(size, *crop, true);
        if (crop->empty()) return E_INVALIDARG;
        size = {crop->width(), crop->height()};
    }
    Mp4Writer writer;
    if (FAILED(status = writer.open(destination, size, info.fps, RecordingQuality::Original, info.audio, false))) return status;
    Image frame;
    std::vector<int16_t> pcm;
    int64_t offset = 0;
    for (auto range : ranges) {
        if (stop.stop_requested()) return cancelled;
        range.end = std::min(range.end, info.duration);
        if (range.start >= range.end) return E_INVALIDARG;
        if (FAILED(status = append_mp4(reader, writer, range, offset, frame, pcm, stop, crop))) return status;
        offset += range.duration();
    }
    return writer.finish(offset, false);
}
} // namespace

HRESULT export_clip(const std::filesystem::path& source, const std::filesystem::path& destination,
                    RecordingFormat format, std::span<const ClipRange> ranges, int64_t duration,
                    std::stop_token stop, std::optional<Rect> crop) {
    if (source.empty() || destination.empty() || source == destination || ranges.empty() ||
        ranges.size() > ClipTimeline::max_segments) return E_INVALIDARG;
    if (stop.stop_requested()) return cancelled;
    std::vector<ClipRange> merged;
    merged.reserve(ranges.size());
    for (const auto range : ranges) {
        const auto last_end = merged.empty() ? 0 : merged.back().end;
        if (range.start < last_end || range.end <= range.start || range.end > duration) return E_INVALIDARG;
        if (!merged.empty() && range.start == last_end) merged.back().end = range.end;
        else merged.push_back(range);
    }
    std::error_code error;
    if (std::filesystem::equivalent(source, destination, error)) return E_INVALIDARG;
    ClipStagingFile staging;
    auto status = staging.reserve(destination, format);
    if (FAILED(status)) return status;
    if (!crop && merged.size() == 1 && merged.front() == ClipRange{0, duration}) {
        BOOL cancel_copy = FALSE;
        const auto progress = [](LARGE_INTEGER, LARGE_INTEGER, LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD,
                                 HANDLE, HANDLE, LPVOID context) -> DWORD {
            return static_cast<const std::stop_token*>(context)->stop_requested() ? PROGRESS_CANCEL : PROGRESS_CONTINUE;
        };
        if (!CopyFileExW(source.c_str(), staging.path.c_str(), progress, &stop, &cancel_copy, 0))
            return HRESULT_FROM_WIN32(GetLastError());
    } else {
        status = format == RecordingFormat::Gif ? trim_gif(source, staging.path, merged, stop, crop)
                                               : trim_mp4(source, staging.path, merged, stop, crop);
        if (FAILED(status)) return status;
    }
    if (stop.stop_requested()) return cancelled;
    return MoveFileExW(staging.path.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)
        ? S_OK : HRESULT_FROM_WIN32(GetLastError());
}

} // namespace wsnip::win
