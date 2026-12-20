#include "win/mp4_writer.hpp"
#include "core/audio_timeline.hpp"

#include <mfapi.h>
#include <mfidl.h>
#include <cstring>

namespace wsnip::win {
namespace {
HRESULT media_type(IMFMediaType& type, const GUID& subtype, Point size, UINT32 fps) {
    HRESULT status;
    if (FAILED(status = type.SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) ||
        FAILED(status = type.SetGUID(MF_MT_SUBTYPE, subtype)) ||
        FAILED(status = type.SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive)) ||
        FAILED(status = type.SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709)) ||
        FAILED(status = type.SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709)) ||
        FAILED(status = type.SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709)) ||
        FAILED(status = type.SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235)) ||
        FAILED(status = MFSetAttributeSize(&type, MF_MT_FRAME_SIZE, static_cast<UINT32>(size.x), static_cast<UINT32>(size.y))) ||
        FAILED(status = MFSetAttributeRatio(&type, MF_MT_FRAME_RATE, fps, 1))) return status;
    return MFSetAttributeRatio(&type, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
}

HRESULT audio_type(IMFMediaType& type, const GUID& subtype) {
    HRESULT status;
    if (FAILED(status = type.SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio)) ||
        FAILED(status = type.SetGUID(MF_MT_SUBTYPE, subtype)) ||
        FAILED(status = type.SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16)) ||
        FAILED(status = type.SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, audio_rate))) return status;
    return type.SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, audio_channels);
}

HRESULT connect_audio(IMFSinkWriter& sink, DWORD& stream) {
    ComPtr<IMFMediaType> compressed;
    ComPtr<IMFMediaType> raw;
    constexpr auto alignment = audio_channels * sizeof(int16_t);
    HRESULT status;
    if (FAILED(status = MFCreateMediaType(&compressed)) ||
        FAILED(status = audio_type(*compressed.Get(), MFAudioFormat_AAC)) ||
        FAILED(status = compressed->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 16000)) ||
        FAILED(status = compressed->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0)) ||
        FAILED(status = compressed->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x29)) ||
        FAILED(status = sink.AddStream(compressed.Get(), &stream)) ||
        FAILED(status = MFCreateMediaType(&raw)) ||
        FAILED(status = audio_type(*raw.Get(), MFAudioFormat_PCM)) ||
        FAILED(status = raw->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, alignment)) ||
        FAILED(status = raw->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, audio_rate * alignment))) return status;
    return sink.SetInputMediaType(stream, raw.Get(), nullptr);
}

HRESULT write_sample(IMFSinkWriter& sink, DWORD stream, IMFMediaBuffer& buffer, int64_t time, int64_t duration) {
    ComPtr<IMFSample> sample;
    HRESULT status;
    if (FAILED(status = MFCreateSample(&sample)) || FAILED(status = sample->AddBuffer(&buffer)) ||
        FAILED(status = sample->SetSampleTime(time)) || FAILED(status = sample->SetSampleDuration(duration))) return status;
    return sink.WriteSample(stream, sample.Get());
}
} // namespace

Mp4Writer::~Mp4Writer() {
    pending_.Reset();
    sink_.Reset();
    if (started_) MFShutdown();
    if (readwrite_) FreeLibrary(readwrite_);
    if (platform_) FreeLibrary(platform_);
}

HRESULT Mp4Writer::open(const std::filesystem::path& path, Point size, int fps, RecordingQuality quality,
                        bool audio, bool real_time, Encoder encoder, bool secondary_audio) {
    if (!nv12_bytes(size) || fps <= 0) return E_INVALIDARG;
    size_ = size;
    frame_duration_ = media_second / fps;
    // Windows N can run screenshots and GIFs without the Media Feature Pack.
    platform_ = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!platform_) return HRESULT_FROM_WIN32(GetLastError());
    readwrite_ = LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!readwrite_) return HRESULT_FROM_WIN32(GetLastError());
    const auto status = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (FAILED(status)) return status;
    started_ = true;
    const bool dual = audio && secondary_audio;
    if (encoder == Encoder::PreferHardware) {
        // Prefer a short H.264 queue while recording two interleaved
        // tracks. Preserve the default hardware path on unsupported drivers.
        if (real_time && audio) {
            const auto live = open_sink(path, fps, quality, audio, dual, true, real_time, true);
            if (SUCCEEDED(live)) return live;
        }
        const auto hardware = open_sink(path, fps, quality, audio, dual, true, real_time);
        if (SUCCEEDED(hardware)) return hardware;
    }
    return open_sink(path, fps, quality, audio, dual, false, real_time, encoder == Encoder::LowLatencySoftware);
}

HRESULT Mp4Writer::open_sink(const std::filesystem::path& path, int fps, RecordingQuality quality, bool audio, bool secondary_audio,
                             bool allow_hardware, bool real_time, bool low_latency) {
    ComPtr<IMFByteStream> file;
    ComPtr<IMFAttributes> attributes;
    ComPtr<IMFSinkWriter> sink;
    ComPtr<IMFMediaType> video;
    ComPtr<IMFMediaType> input;
    HRESULT status;
    if (FAILED(status = MFCreateFile(MF_ACCESSMODE_READWRITE, MF_OPENMODE_DELETE_IF_EXIST, MF_FILEFLAGS_NONE,
                                    path.c_str(), &file)) ||
        FAILED(status = MFCreateAttributes(&attributes, 4)) ||
        FAILED(status = attributes->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4)) ||
        FAILED(status = attributes->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, allow_hardware)) ||
        (!real_time && FAILED(status = attributes->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE))) ||
        (low_latency && FAILED(status = attributes->SetUINT32(MF_LOW_LATENCY, TRUE))) ||
        FAILED(status = MFCreateSinkWriterFromURL(nullptr, file.Get(), attributes.Get(), &sink)) ||
        FAILED(status = MFCreateMediaType(&video)) ||
        FAILED(status = media_type(*video.Get(), MFVideoFormat_H264, size_, fps)) ||
        FAILED(status = video->SetUINT32(MF_MT_AVG_BITRATE, recording_bitrate(size_, fps, quality))) ||
        FAILED(status = sink->AddStream(video.Get(), &stream_)) ||
        FAILED(status = MFCreateMediaType(&input)) ||
        FAILED(status = media_type(*input.Get(), MFVideoFormat_NV12, size_, fps)) ||
        FAILED(status = input->SetUINT32(MF_MT_DEFAULT_STRIDE, static_cast<UINT32>(size_.x))) ||
        FAILED(status = sink->SetInputMediaType(stream_, input.Get(), nullptr)) ||
        (audio && FAILED(status = connect_audio(*sink.Get(), audio_stream_))) ||
        (audio && secondary_audio && FAILED(status = connect_audio(*sink.Get(), secondary_audio_stream_))) ||
        FAILED(status = sink->BeginWriting())) return status;
    sink_ = std::move(sink);
    has_audio_ = audio;
    has_secondary_audio_ = audio && secondary_audio;
    live_audio_ = real_time && audio;
    allow_hardware_ = allow_hardware;
    return S_OK;
}

HRESULT Mp4Writer::add(const Image& image, int64_t time) {
    if (!sink_ || image.bounds() != Rect{0, 0, size_.x, size_.y}) return E_INVALIDARG;
    if (pending_ && time <= time_) return S_OK;
    auto status = write_pending(time);
    if (FAILED(status)) return status;
    const auto length = static_cast<DWORD>(nv12_bytes(size_));
    ComPtr<IMFMediaBuffer> buffer;
    if (FAILED(status = MFCreateMemoryBuffer(length, &buffer))) return status;
    BYTE* bytes{};
    if (FAILED(status = buffer->Lock(&bytes, nullptr, nullptr))) return status;
    const bool converted = encode_nv12(image, {bytes, length});
    status = buffer->Unlock();
    if (!converted || FAILED(status)) return converted ? status : E_INVALIDARG;
    if (FAILED(status = buffer->SetCurrentLength(length))) return status;
    pending_ = std::move(buffer);
    time_ = time;
    return S_OK;
}

HRESULT Mp4Writer::add_audio(std::span<const int16_t> pcm, int64_t start_frame, bool secondary) {
    if (!sink_ || !has_audio_ || (secondary && !has_secondary_audio_) || pcm.empty() ||
        pcm.size() % audio_channels || pcm.size_bytes() > (1 << 20) || start_frame < 0)
        return E_INVALIDARG;
    const auto length = static_cast<DWORD>(pcm.size_bytes());
    ComPtr<IMFMediaBuffer> buffer;
    HRESULT status = MFCreateMemoryBuffer(length, &buffer);
    if (FAILED(status)) return status;
    BYTE* bytes{};
    if (FAILED(status = buffer->Lock(&bytes, nullptr, nullptr))) return status;
    std::memcpy(bytes, pcm.data(), length);
    if (FAILED(status = buffer->Unlock()) || FAILED(status = buffer->SetCurrentLength(length))) return status;
    const auto start = audio_media_time(start_frame);
    const auto end = audio_media_time(start_frame + static_cast<int64_t>(pcm.size() / audio_channels));
    // The live sink throttles audio until the H.264 encoder produces
    // output. On an unchanged desktop both can wait for this same thread.
    // Advance the existing NV12 buffer from the audio clock, even during
    // a pause drain or a delayed capture. Offline edits own their timing.
    if (live_audio_ && start - time_ >= media_second / 4 && FAILED(status = write_pending(start))) return status;
    return write_sample(*sink_.Get(), secondary ? secondary_audio_stream_ : audio_stream_, *buffer.Get(), start, end - start);
}

HRESULT Mp4Writer::hold(int64_t time) {
    // A stationary desktop can reuse its immutable encoder buffer. Emit a
    // periodic sample so long holds remain seekable.
    return time - time_ >= media_second ? write_pending(time) : S_OK;
}

HRESULT Mp4Writer::write_pending(int64_t until) {
    if (!pending_) return S_OK;
    const auto status = write_sample(*sink_.Get(), stream_, *pending_.Get(), time_, std::max<int64_t>(1, until - time_));
    if (FAILED(status)) return status;
    time_ = until;
    return S_OK;
}

HRESULT Mp4Writer::finish(int64_t time, bool extend_last_frame) {
    if (!pending_ || !sink_) return E_UNEXPECTED;
    const auto end = std::max(time_ + (extend_last_frame ? frame_duration_ : 1), time);
    // Some H.264 encoders give the final sample a nominal frame duration.
    // Keep the held image on screen by placing one copy a frame before the end.
    // A difference under half a frame doesn't need another sample.
    const auto tail_frame = end - frame_duration_;
    if (allow_hardware_ && tail_frame > time_ && tail_frame - time_ >= frame_duration_ / 2) {
        const auto status = write_pending(tail_frame);
        if (FAILED(status)) return status;
    }
    const auto status = write_pending(end);
    return FAILED(status) ? status : sink_->Finalize();
}

} // namespace wsnip::win
