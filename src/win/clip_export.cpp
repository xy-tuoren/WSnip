#include "win/clip_export.hpp"

#include "core/audio_timeline.hpp"
#include "core/clip_audio_tempo.hpp"
#include "core/clip_crop.hpp"
#include "win/clip_gif_export.hpp"
#include "win/mp4_remux.hpp"
#include "win/mp4_writer.hpp"

namespace wsnip::win {
namespace {
constexpr auto cancelled = HRESULT_FROM_WIN32(ERROR_CANCELLED);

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

class SegmentAudio {
public:
    SegmentAudio(ClipRange range, int64_t offset, ClipSpeed speed, bool secondary = false)
        : start_(audio_frame_at(range.start)), end_(audio_frame_at(range.end)), received_(start_),
          output_start_(audio_frame_at(clip_output_time(offset, speed))), secondary_(secondary) {
        const auto length = audio_frame_at(clip_output_time(offset + range.duration(), speed)) - output_start_;
        if (speed == ClipSpeed::Normal) end_ = std::min(end_, start_ + length);
        else tempo_.emplace(speed, end_ - start_, length);
    }

    bool complete() const { return received_ >= end_; }

    HRESULT write(Mp4Writer& writer, int64_t packet, std::span<const int16_t> pcm, std::stop_token stop) {
        const auto first = std::max(packet, received_);
        const auto last = std::min(end_, packet + static_cast<int64_t>(pcm.size() / audio_channels));
        if (first >= last) return S_OK;
        const auto data = pcm.subspan(static_cast<size_t>(first - packet) * audio_channels,
                                      static_cast<size_t>(last - first) * audio_channels);
        received_ = last;
        if (!tempo_) return writer.add_audio(data, output_start_ + first - start_, secondary_);
        tempo_->append(first - start_, data);
        return drain(writer, stop);
    }

    HRESULT finish(Mp4Writer& writer, std::stop_token stop) {
        if (!tempo_) return S_OK;
        tempo_->finish_input();
        return drain(writer, stop);
    }

private:
    HRESULT drain(Mp4Writer& writer, std::stop_token stop) {
        while (!stop.stop_requested()) {
            const auto position = output_start_ + tempo_->position();
            const auto data = tempo_->next();
            if (data.empty()) return S_OK;
            if (const auto status = writer.add_audio(data, position, secondary_); FAILED(status)) return status;
        }
        return cancelled;
    }

    int64_t start_;
    int64_t end_;
    int64_t received_;
    int64_t output_start_;
    bool secondary_{};
    std::optional<ClipAudioTempo> tempo_;
};

HRESULT append_mp4(Mp4ClipReader& reader, Mp4Writer& writer, ClipRange range, int64_t offset,
                   Image& frame, std::vector<int16_t>& pcm, std::stop_token stop, bool audio,
                   bool secondary_audio, const ClipExportOptions& options) {
    const auto start = clip_output_time(offset, options.speed);
    const auto end = clip_output_time(offset + range.duration(), options.speed);
    if (start == end) return S_OK;
    auto status = reader.seek(range.start);
    if (FAILED(status)) return status;
    ClipSample sample, before;
    std::optional<SegmentAudio> sound, sound2;
    if (audio) sound.emplace(range, offset, options.speed, false);
    if (secondary_audio) sound2.emplace(range, offset, options.speed, true);
    const auto all_audio_complete = [&] {
        return (!sound || sound->complete()) && (!sound2 || sound2->complete());
    };
    bool video_written = false;
    bool video_done = false;
    bool audio1_past = !sound;
    bool audio2_past = !sound2;
    while (!stop.stop_requested()) {
        if (FAILED(status = reader.read(sample, audio))) return status;
        if (sample.kind == ClipSample::Kind::End) break;
        if (sample.kind == ClipSample::Kind::Audio) {
            auto& target_sound = sample.secondary_audio ? sound2 : sound;
            auto& target_past = sample.secondary_audio ? audio2_past : audio1_past;
            if (!target_sound) continue;
            if (sample.time < range.end) {
                if (FAILED(status = reader.audio(sample, pcm)) ||
                    FAILED(status = target_sound->write(writer, audio_frame_at(sample.time), pcm, stop))) return status;
            } else {
                target_past = true;
            }
            if (video_done && (all_audio_complete() || (audio1_past && audio2_past))) break;
            continue;
        }
        if (sample.kind != ClipSample::Kind::Video) continue;
        if (sample.time < range.start) { before = sample; continue; }
        if (!video_written && sample.time > range.start && before.sample) {
            if (FAILED(status = reader.image(before, frame, options.crop)) || FAILED(status = writer.add(frame, start))) return status;
            before = {};
            video_written = true;
        }
        if (sample.time >= range.end) {
            video_done = true;
            if (all_audio_complete() || (audio1_past && audio2_past)) break;
            continue;
        }
        const auto time = video_written ? clip_output_time(offset + (sample.time - range.start), options.speed) : start;
        if (time >= end) continue;
        if (FAILED(status = reader.image(sample, frame, options.crop)) || FAILED(status = writer.add(frame, time))) return status;
        video_written = true;
    }
    if (stop.stop_requested()) return cancelled;
    if (!video_written && before.sample) {
        if (FAILED(status = reader.image(before, frame, options.crop)) || FAILED(status = writer.add(frame, start))) return status;
        video_written = true;
    }
    if (!video_written) return E_FAIL;
    if (sound && FAILED(status = sound->finish(writer, stop))) return status;
    return sound2 ? sound2->finish(writer, stop) : S_OK;
}

HRESULT trim_mp4(const std::filesystem::path& source, const std::filesystem::path& destination,
                 std::span<const ClipRange> ranges, std::stop_token stop, ClipExportOptions options) {
    Mp4ClipReader reader;
    auto status = reader.open(source, !options.mute_audio);
    if (FAILED(status)) return status;
    const auto& info = reader.info();
    auto size = info.size;
    if (options.crop) {
        options.crop = clip_crop_rect(size, *options.crop, true);
        if (options.crop->empty()) return E_INVALIDARG;
        size = {options.crop->width(), options.crop->height()};
    }
    const bool audio = info.audio && !options.mute_audio;
    const bool secondary_audio = info.secondary_audio && !options.mute_audio;
    const auto fps = static_cast<int>(std::clamp<int64_t>(clip_source_time(info.fps, options.speed), 1, 120));
    Mp4Writer writer;
    // A cut may contain a single held frame or end between frames. The software
    // encoder preserves the duration supplied to the final sample.
    if (FAILED(status = writer.open(destination, size, fps, RecordingQuality::Original, audio, false,
                                    Mp4Writer::Encoder::LowLatencySoftware, secondary_audio))) return status;
    Image frame;
    std::vector<int16_t> pcm;
    int64_t offset = 0;
    for (auto range : ranges) {
        if (stop.stop_requested()) return cancelled;
        range.end = std::min(range.end, info.duration);
        if (range.start >= range.end) return E_INVALIDARG;
        if (FAILED(status = append_mp4(reader, writer, range, offset, frame, pcm, stop, audio, secondary_audio, options))) return status;
        offset += range.duration();
    }
    return writer.finish(clip_output_time(offset, options.speed), false);
}
} // namespace

HRESULT export_clip(const std::filesystem::path& source, const std::filesystem::path& destination,
                    RecordingFormat format, std::span<const ClipRange> ranges, int64_t duration,
                    std::stop_token stop, ClipExportOptions options) {
    const auto output = options.output_format.value_or(format);
    if (source.empty() || destination.empty() || source == destination || ranges.empty() ||
        ranges.size() > ClipTimeline::max_segments || (format == RecordingFormat::Gif && output != format)) return E_INVALIDARG;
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
    auto status = staging.reserve(destination, output);
    if (FAILED(status)) return status;
    const bool can_copy = !options.crop && options.speed == ClipSpeed::Normal && output == format && !options.mute_audio &&
                          (!options.gif_quality || output != RecordingFormat::Gif) && merged.size() == 1;
    if (can_copy && merged.front() == ClipRange{0, duration}) {
        BOOL cancel_copy = FALSE;
        const auto progress = [](LARGE_INTEGER, LARGE_INTEGER, LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD,
                                 HANDLE, HANDLE, LPVOID context) -> DWORD {
            return static_cast<const std::stop_token*>(context)->stop_requested() ? PROGRESS_CANCEL : PROGRESS_CONTINUE;
        };
        if (!CopyFileExW(source.c_str(), staging.path.c_str(), progress, &stop, &cancel_copy, 0))
            return HRESULT_FROM_WIN32(GetLastError());
    } else if (output == RecordingFormat::Gif) {
        status = export_clip_gif(source, staging.path, format, merged, stop, options);
    } else {
        status = can_copy ? try_remux_mp4(source, staging.path, merged.front(), stop) : S_FALSE;
        if (status == S_FALSE) status = trim_mp4(source, staging.path, merged, stop, options);
    }
    if (FAILED(status)) return status;
    if (stop.stop_requested()) return cancelled;
    return MoveFileExW(staging.path.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)
        ? S_OK : HRESULT_FROM_WIN32(GetLastError());
}

} // namespace wsnip::win
