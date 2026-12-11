#include "win/mp4_remux.hpp"

#include <mfapi.h>
#include <mferror.h>
#include <cstdio>

namespace wsnip::win {
namespace {
HRESULT log_status(const char* stage, HRESULT status) {
    if (FAILED(status)) std::fprintf(stderr, "remux %s: 0x%08lx\n", stage, static_cast<unsigned long>(status));
    return status;
}

HRESULT decline(const char* reason) {
    std::fprintf(stderr, "remux decline: %s\n", reason);
    return S_FALSE;
}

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

bool load_tracks(IMFSourceReader& reader, Track& video, Track& audio) {
    for (DWORD index = 0; ; ++index) {
        ComPtr<IMFMediaType> type;
        const auto status = reader.GetNativeMediaType(index, 0, &type);
        if (status == MF_E_INVALIDSTREAMNUMBER) break;
        if (FAILED(log_status("native media type", status))) return false;
        GUID major{}, codec{};
        if (FAILED(type->GetGUID(MF_MT_MAJOR_TYPE, &major)) || FAILED(type->GetGUID(MF_MT_SUBTYPE, &codec))) return false;
        if (major == MFMediaType_Video && codec == MFVideoFormat_H264 && !video.type) {
            UINT32 header_size{};
            if (FAILED(log_status("H264 sequence header", type->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &header_size))) || !header_size) return false;
            video.input = index;
            video.type = std::move(type);
        } else if (major == MFMediaType_Audio && codec == MFAudioFormat_AAC && !audio.type) {
            audio.input = index;
            audio.type = std::move(type);
        } else return false;
    }
    if (!video.type || FAILED(log_status("deselect all", reader.SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE)))) return false;
    for (auto* track : {&video, &audio}) {
        if (!track->type) { track->done = true; continue; }
        if (FAILED(log_status("set input native type", reader.SetCurrentMediaType(track->input, nullptr, track->type.Get()))) ||
            FAILED(log_status("select track", reader.SetStreamSelection(track->input, TRUE)))) return false;
    }
    return true;
}

HRESULT seek(IMFSourceReader& reader, int64_t time) {
    PROPVARIANT position{};
    position.vt = VT_I8;
    position.hVal.QuadPart = time;
    return reader.SetCurrentPosition(GUID_NULL, position);
}

bool audio_ends_at(IMFSourceReader& reader, const Track& video, const Track& audio, int64_t end, std::stop_token stop) {
    // Check before writing the staging file, otherwise an unaligned last
    // audio packet would make a long cut remux and then encode again.
    if (FAILED(reader.SetStreamSelection(video.input, FALSE)) || FAILED(seek(reader, end))) return false;
    for (int attempt = 0; attempt < 12 && !stop.stop_requested(); ++attempt) {
        ComPtr<IMFSample> sample;
        DWORD flags{};
        LONGLONG time{};
        if (FAILED(reader.ReadSample(audio.input, 0, nullptr, &flags, &time, &sample))) return false;
        if (!sample) {
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) return false;
            continue;
        }
        if (time >= end - rounding_tick)
            return time - end <= rounding_tick && SUCCEEDED(reader.SetStreamSelection(video.input, TRUE));
        int64_t duration{};
        if (FAILED(sample->GetSampleDuration(&duration)) || duration <= 0) return false;
        if (time < 0) continue;
        const auto delta = end - time;
        if (duration >= delta - rounding_tick)
            return duration - delta <= rounding_tick && SUCCEEDED(reader.SetStreamSelection(video.input, TRUE));
    }
    return false;
}

bool open_sink(const std::filesystem::path& staging, Track& video, Track& audio, ComPtr<IMFSinkWriter>& sink) {
    ComPtr<IMFByteStream> file;
    ComPtr<IMFAttributes> attributes;
    if (FAILED(log_status("create staging byte stream", MFCreateFile(MF_ACCESSMODE_READWRITE, MF_OPENMODE_DELETE_IF_EXIST, MF_FILEFLAGS_NONE, staging.c_str(), &file))) ||
        FAILED(MFCreateAttributes(&attributes, 3)) ||
        FAILED(attributes->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4)) ||
        FAILED(attributes->SetUINT32(MF_READWRITE_DISABLE_CONVERTERS, TRUE)) ||
        FAILED(attributes->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE)) ||
        FAILED(log_status("create sink", MFCreateSinkWriterFromURL(nullptr, file.Get(), attributes.Get(), &sink)))) return false;
    for (auto* track : {&video, &audio}) {
        if (!track->type) continue;
        if (FAILED(log_status("add sink stream", sink->AddStream(track->type.Get(), &track->output))) ||
            FAILED(log_status("set sink track type", sink->SetInputMediaType(track->output, track->type.Get(), nullptr)))) return false;
    }
    return SUCCEEDED(log_status("begin sink", sink->BeginWriting()));
}

bool write_sample(IMFSinkWriter& sink, Track& track, IMFSample& sample, int64_t time, ClipRange keep, bool audio) {
    int64_t duration{};
    if (FAILED(log_status("read duration", sample.GetSampleDuration(&duration))) || duration <= 0 || time > INT64_MAX - duration) return false;
    const auto until = time + duration;
    if (until <= keep.start) return true;

    UINT64 dts{};
    const bool has_dts = SUCCEEDED(sample.GetUINT64(MFSampleExtension_DecodeTimestamp, &dts));
    if (!track.written && !audio) {
        UINT32 clean{};
        // An independent frame already on screen can start a shorter hold.
        if (time > keep.start || FAILED(log_status("read clean point", sample.GetUINT32(MFSampleExtension_CleanPoint, &clean))) || !clean) return false;
    }
    if (audio && (time < keep.start - rounding_tick || until - keep.end > rounding_tick)) return false;
    const auto start = std::max(keep.start, time);
    const auto end = std::min(keep.end, until);
    if (start - track.covered_until > rounding_tick || track.covered_until - start > rounding_tick || end <= start) return false;
    if (FAILED(log_status("set time", sample.SetSampleTime(start - keep.start))) || FAILED(log_status("set duration", sample.SetSampleDuration(end - start))) ||
        (has_dts && FAILED(sample.SetUINT64(MFSampleExtension_DecodeTimestamp, static_cast<UINT64>(start - keep.start)))) ||
        FAILED(log_status("write sample", sink.WriteSample(track.output, &sample)))) return false;
    track.written = true;
    track.covered_until = end;
    return true;
}

bool finish_track(IMFSourceReader& reader, Track& track, int64_t end) {
    track.done = true;
    return track.written && end - track.covered_until <= rounding_tick &&
           SUCCEEDED(log_status("deselect track", reader.SetStreamSelection(track.input, FALSE)));
}
} // namespace

HRESULT try_remux_mp4(const std::filesystem::path& source, const std::filesystem::path& staging,
                      ClipRange range, std::stop_token stop) {
    if (stop.stop_requested()) return cancelled;
    if (range.start < 0 || range.end <= range.start) return S_FALSE;
    MediaRuntime media;
    if (FAILED(log_status("initialize media", media.open()))) return decline("initialize media");
    ComPtr<IMFSourceReader> reader;
    if (FAILED(log_status("create source", MFCreateSourceReaderFromURL(source.c_str(), nullptr, &reader)))) return decline("create source");
    Track video, audio;
    if (!load_tracks(*reader.Get(), video, audio)) return decline("load tracks");
    if (audio.type && !audio_ends_at(*reader.Get(), video, audio, range.end, stop))
        return stop.stop_requested() ? cancelled : S_FALSE;
    if (FAILED(log_status("seek", seek(*reader.Get(), range.start)))) return decline("seek");
    std::fprintf(stderr, "remux requested range %lld..%lld\n", static_cast<long long>(range.start), static_cast<long long>(range.end));
    ComPtr<IMFSinkWriter> sink;
    if (!open_sink(staging, video, audio, sink)) return decline("open sink");
    video.covered_until = audio.covered_until = range.start;
    while (!video.done || !audio.done) {
        if (stop.stop_requested()) return cancelled;
        ComPtr<IMFSample> sample;
        DWORD index{}, flags{};
        LONGLONG time{};
        if (FAILED(log_status("read sample", reader->ReadSample(MF_SOURCE_READER_ANY_STREAM, 0, &index, &flags, &time, &sample)))) return decline("read sample");
        LONGLONG trace_time{}, trace_duration{};
        UINT32 trace_clean{};
        UINT64 trace_dts{};
        const auto pt = sample ? sample->GetSampleTime(&trace_time) : E_POINTER;
        const auto duration_status = sample ? sample->GetSampleDuration(&trace_duration) : E_POINTER;
        const auto dt = sample ? sample->GetUINT64(MFSampleExtension_DecodeTimestamp, &trace_dts) : E_POINTER;
        const auto cp = sample ? sample->GetUINT32(MFSampleExtension_CleanPoint, &trace_clean) : E_POINTER;
        std::fprintf(stderr, "remux sample stream=%lu flags=%#lx reader=%lld pts=%lld(%#lx) duration=%lld(%#lx) dts=%lld(%#lx) clean=%lu(%#lx)\n",
            static_cast<unsigned long>(index), static_cast<unsigned long>(flags), static_cast<long long>(time),
            static_cast<long long>(trace_time), static_cast<unsigned long>(pt), static_cast<long long>(trace_duration),
            static_cast<unsigned long>(duration_status), static_cast<long long>(trace_dts), static_cast<unsigned long>(dt),
            static_cast<unsigned long>(trace_clean), static_cast<unsigned long>(cp));
        constexpr DWORD unsupported = MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED |
                                      MF_SOURCE_READERF_NATIVEMEDIATYPECHANGED | MF_SOURCE_READERF_STREAMTICK;
        if (flags & unsupported) return decline("source flags");
        const bool sound = audio.type && index == audio.input;
        if (!sound && index != video.input) return decline("source stream");
        auto& track = sound ? audio : video;
        if (track.done) return decline("finished stream");
        // Check the first sample past the cut as well. A reordered frame
        // can appear here before an earlier frame that needs it to decode.
        UINT64 dts{};
        if (sample && SUCCEEDED(sample->GetUINT64(MFSampleExtension_DecodeTimestamp, &dts)) &&
            dts != static_cast<UINT64>(time)) return decline("DTS != PTS");
        // Suppress a rounding-tick fragment of the next AAC frame.
        const bool past_end = sample && time >= range.end - (sound ? rounding_tick : 0);
        if (sample && !past_end && !write_sample(*sink.Get(), track, *sample.Get(), time, range, sound)) return decline("write sample");
        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM || past_end) &&
            !finish_track(*reader.Get(), track, range.end)) return decline("finish track");
    }
    if (stop.stop_requested()) return cancelled;
    return SUCCEEDED(log_status("finalize sink", sink->Finalize())) ? S_OK : decline("finalize sink");
}

} // namespace wsnip::win
