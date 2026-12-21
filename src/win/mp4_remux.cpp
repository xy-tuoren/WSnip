#include "win/mp4_remux.hpp"

#include <mfapi.h>
#include <mferror.h>
#include <vector>

namespace wsnip::win {
namespace {
constexpr auto cancelled = HRESULT_FROM_WIN32(ERROR_CANCELLED);
// The source rounds track times to 100 ns. Adjacent packets can differ by
// one tick when sample time and duration were converted separately.
constexpr int64_t rounding_tick = 1;

struct Track {
    DWORD input{};
    DWORD output{};
    ComPtr<IMFMediaType> type;
    int64_t covered_until{};
    bool written{};
    bool done{};
};

bool load_tracks(IMFSourceReader& reader, Track& video, std::vector<Track>& audios) {
    for (DWORD index = 0; ; ++index) {
        ComPtr<IMFMediaType> type;
        const auto status = reader.GetNativeMediaType(index, 0, &type);
        if (status == MF_E_INVALIDSTREAMNUMBER) break;
        if (FAILED(status)) return false;
        GUID major{}, codec{};
        if (FAILED(type->GetGUID(MF_MT_MAJOR_TYPE, &major)) || FAILED(type->GetGUID(MF_MT_SUBTYPE, &codec))) return false;
        if (major == MFMediaType_Video && codec == MFVideoFormat_H264 && !video.type) {
            UINT32 header_size{};
            if (FAILED(type->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &header_size)) || !header_size) return false;
            video.input = index;
            video.type = std::move(type);
        } else if (major == MFMediaType_Audio && codec == MFAudioFormat_AAC && audios.size() < 2) {
            Track track;
            track.input = index;
            track.type = std::move(type);
            audios.push_back(std::move(track));
        } else return false;
    }
    if (!video.type || FAILED(reader.SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE))) return false;
    if (FAILED(reader.SetCurrentMediaType(video.input, nullptr, video.type.Get())) ||
        FAILED(reader.SetStreamSelection(video.input, TRUE))) return false;
    for (auto& audio : audios) {
        if (FAILED(reader.SetCurrentMediaType(audio.input, nullptr, audio.type.Get())) ||
            FAILED(reader.SetStreamSelection(audio.input, TRUE))) return false;
    }
    return true;
}

HRESULT seek(IMFSourceReader& reader, int64_t time) {
    PROPVARIANT position{};
    position.vt = VT_I8;
    position.hVal.QuadPart = time;
    return reader.SetCurrentPosition(GUID_NULL, position);
}

bool audio_ends_at(IMFSourceReader& reader, const Track& video, const std::vector<Track>& audios, int64_t end, std::stop_token stop) {
    // Check before writing the staging file, otherwise an unaligned last
    // audio packet would make a long cut remux and then encode again.
    if (FAILED(reader.SetStreamSelection(video.input, FALSE))) return false;
    for (const auto& audio : audios) {
        if (FAILED(reader.SetStreamSelection(audio.input, FALSE))) return false;
    }
    for (const auto& audio : audios) {
        if (FAILED(reader.SetStreamSelection(audio.input, TRUE)) || FAILED(seek(reader, end))) return false;
        bool aligned = false;
        for (int attempt = 0; attempt < 12 && !stop.stop_requested(); ++attempt) {
            ComPtr<IMFSample> sample;
            DWORD flags{};
            LONGLONG time{};
            if (FAILED(reader.ReadSample(audio.input, 0, nullptr, &flags, &time, &sample))) return false;
            if (!sample) {
                if (flags & MF_SOURCE_READERF_ENDOFSTREAM) return false;
                continue;
            }
            if (time >= end - rounding_tick) {
                aligned = (time - end <= rounding_tick);
                break;
            }
            int64_t duration{};
            if (FAILED(sample->GetSampleDuration(&duration)) || duration <= 0) return false;
            if (time < 0) continue;
            const auto delta = end - time;
            if (duration >= delta - rounding_tick) {
                aligned = (duration - delta <= rounding_tick);
                break;
            }
        }
        if (!aligned || FAILED(reader.SetStreamSelection(audio.input, FALSE))) return false;
    }
    if (FAILED(reader.SetStreamSelection(video.input, TRUE))) return false;
    for (const auto& audio : audios) {
        if (FAILED(reader.SetStreamSelection(audio.input, TRUE))) return false;
    }
    return true;
}

bool open_sink(const std::filesystem::path& staging, Track& video, std::vector<Track>& audios, ComPtr<IMFSinkWriter>& sink) {
    ComPtr<IMFByteStream> file;
    ComPtr<IMFAttributes> attributes;
    if (FAILED(MFCreateFile(MF_ACCESSMODE_READWRITE, MF_OPENMODE_DELETE_IF_EXIST, MF_FILEFLAGS_NONE, staging.c_str(), &file)) ||
        FAILED(MFCreateAttributes(&attributes, 3)) ||
        FAILED(attributes->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4)) ||
        FAILED(attributes->SetUINT32(MF_READWRITE_DISABLE_CONVERTERS, TRUE)) ||
        FAILED(attributes->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE)) ||
        FAILED(MFCreateSinkWriterFromURL(nullptr, file.Get(), attributes.Get(), &sink))) return false;
    if (FAILED(sink->AddStream(video.type.Get(), &video.output)) ||
        FAILED(sink->SetInputMediaType(video.output, video.type.Get(), nullptr))) return false;
    for (auto& audio : audios) {
        if (FAILED(sink->AddStream(audio.type.Get(), &audio.output)) ||
            FAILED(sink->SetInputMediaType(audio.output, audio.type.Get(), nullptr))) return false;
    }
    return SUCCEEDED(sink->BeginWriting());
}

bool write_sample(IMFSinkWriter& sink, Track& track, IMFSample& sample, int64_t time, ClipRange keep, bool audio) {
    int64_t duration{};
    if (FAILED(sample.GetSampleDuration(&duration)) || duration <= 0 || time > INT64_MAX - duration) return false;
    const auto until = time + duration;
    if (until <= keep.start) return true;

    UINT64 dts{};
    const bool has_dts = SUCCEEDED(sample.GetUINT64(MFSampleExtension_DecodeTimestamp, &dts));
    if (!track.written && !audio) {
        UINT32 clean{};
        // An independent frame already on screen can start a shorter hold.
        if (time > keep.start || FAILED(sample.GetUINT32(MFSampleExtension_CleanPoint, &clean)) || !clean) return false;
    }
    if (audio && (time < keep.start - rounding_tick || until - keep.end > rounding_tick)) return false;
    const auto start = std::max(keep.start, time);
    const auto end = std::min(keep.end, until);
    if (start - track.covered_until > rounding_tick || track.covered_until - start > rounding_tick || end <= start) return false;
    if (FAILED(sample.SetSampleTime(start - keep.start)) || FAILED(sample.SetSampleDuration(end - start)) ||
        (has_dts && FAILED(sample.SetUINT64(MFSampleExtension_DecodeTimestamp, static_cast<UINT64>(start - keep.start)))) ||
        FAILED(sink.WriteSample(track.output, &sample))) return false;
    track.written = true;
    track.covered_until = end;
    return true;
}

bool finish_track(IMFSourceReader& reader, Track& track, int64_t end) {
    track.done = true;
    return track.written && end - track.covered_until <= rounding_tick &&
           SUCCEEDED(reader.SetStreamSelection(track.input, FALSE));
}
} // namespace

HRESULT try_remux_mp4(const std::filesystem::path& source, const std::filesystem::path& staging,
                      ClipRange range, std::stop_token stop) {
    if (stop.stop_requested()) return cancelled;
    if (range.start < 0 || range.end <= range.start) return S_FALSE;
    MediaRuntime media;
    if (FAILED(media.open())) return S_FALSE;
    ComPtr<IMFSourceReader> reader;
    if (FAILED(MFCreateSourceReaderFromURL(source.c_str(), nullptr, &reader))) return S_FALSE;
    Track video;
    std::vector<Track> audios;
    if (!load_tracks(*reader.Get(), video, audios)) return S_FALSE;
    if (!audios.empty() && !audio_ends_at(*reader.Get(), video, audios, range.end, stop))
        return stop.stop_requested() ? cancelled : S_FALSE;
    if (FAILED(seek(*reader.Get(), range.start))) return S_FALSE;
    ComPtr<IMFSinkWriter> sink;
    if (!open_sink(staging, video, audios, sink)) return S_FALSE;
    video.covered_until = range.start;
    for (auto& audio : audios) audio.covered_until = range.start;
    const auto all_done = [&] {
        if (!video.done) return false;
        for (const auto& audio : audios) if (!audio.done) return false;
        return true;
    };
    while (!all_done()) {
        if (stop.stop_requested()) return cancelled;
        ComPtr<IMFSample> sample;
        DWORD index{}, flags{};
        LONGLONG time{};
        if (FAILED(reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_ANY_STREAM), 0, &index, &flags, &time, &sample))) return S_FALSE;
        constexpr DWORD unsupported = MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED |
                                      MF_SOURCE_READERF_NATIVEMEDIATYPECHANGED | MF_SOURCE_READERF_STREAMTICK;
        if (flags & unsupported) return S_FALSE;
        Track* target = nullptr;
        bool sound = false;
        if (index == video.input) target = &video;
        else {
            for (auto& audio : audios) {
                if (index == audio.input) { target = &audio; sound = true; break; }
            }
        }
        if (!target || target->done) return S_FALSE;
        // Check the first sample past the cut as well. A reordered frame
        // can appear here before an earlier frame that needs it to decode.
        UINT64 dts{};
        if (sample && SUCCEEDED(sample->GetUINT64(MFSampleExtension_DecodeTimestamp, &dts)) &&
            dts != static_cast<UINT64>(time)) return S_FALSE;
        // Suppress a rounding-tick fragment of the next AAC frame.
        const bool past_end = sample && time >= range.end - (sound ? rounding_tick : 0);
        if (sample && !past_end && !write_sample(*sink.Get(), *target, *sample.Get(), time, range, sound)) return S_FALSE;
        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM || past_end) &&
            !finish_track(*reader.Get(), *target, range.end)) return S_FALSE;
    }
    if (stop.stop_requested()) return cancelled;
    return SUCCEEDED(sink->Finalize()) ? S_OK : S_FALSE;
}

} // namespace wsnip::win
