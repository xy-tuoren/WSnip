#include "win/mp4_writer.hpp"

#include <mfapi.h>
#include <mfidl.h>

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
} // namespace

Mp4Writer::~Mp4Writer() {
    pending_.Reset();
    sink_.Reset();
    if (started_) MFShutdown();
    if (readwrite_) FreeLibrary(readwrite_);
    if (platform_) FreeLibrary(platform_);
}

HRESULT Mp4Writer::open(const std::filesystem::path& path, Point size, int fps, RecordingQuality quality) {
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
    const auto hardware = open_sink(path, fps, quality, true);
    return SUCCEEDED(hardware) ? hardware : open_sink(path, fps, quality, false);
}

HRESULT Mp4Writer::open_sink(const std::filesystem::path& path, int fps, RecordingQuality quality, bool allow_hardware) {
    ComPtr<IMFByteStream> file;
    ComPtr<IMFAttributes> attributes;
    ComPtr<IMFSinkWriter> sink;
    ComPtr<IMFMediaType> video;
    ComPtr<IMFMediaType> input;
    HRESULT status;
    if (FAILED(status = MFCreateFile(MF_ACCESSMODE_READWRITE, MF_OPENMODE_DELETE_IF_EXIST, MF_FILEFLAGS_NONE,
                                    path.c_str(), &file)) ||
        FAILED(status = MFCreateAttributes(&attributes, 2)) ||
        FAILED(status = attributes->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4)) ||
        FAILED(status = attributes->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, allow_hardware)) ||
        FAILED(status = MFCreateSinkWriterFromURL(nullptr, file.Get(), attributes.Get(), &sink)) ||
        FAILED(status = MFCreateMediaType(&video)) ||
        FAILED(status = media_type(*video.Get(), MFVideoFormat_H264, size_, fps)) ||
        FAILED(status = video->SetUINT32(MF_MT_AVG_BITRATE, recording_bitrate(size_, fps, quality))) ||
        FAILED(status = sink->AddStream(video.Get(), &stream_)) ||
        FAILED(status = MFCreateMediaType(&input)) ||
        FAILED(status = media_type(*input.Get(), MFVideoFormat_NV12, size_, fps)) ||
        FAILED(status = input->SetUINT32(MF_MT_DEFAULT_STRIDE, static_cast<UINT32>(size_.x))) ||
        FAILED(status = sink->SetInputMediaType(stream_, input.Get(), nullptr)) ||
        FAILED(status = sink->BeginWriting())) return status;
    sink_ = std::move(sink);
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

HRESULT Mp4Writer::hold(int64_t time) {
    // A stationary desktop can reuse its immutable encoder buffer. Emit a
    // periodic sample so long holds remain seekable.
    return time - time_ >= media_second ? write_pending(time) : S_OK;
}

HRESULT Mp4Writer::write_pending(int64_t until) {
    if (!pending_) return S_OK;
    ComPtr<IMFSample> sample;
    HRESULT status;
    if (FAILED(status = MFCreateSample(&sample)) || FAILED(status = sample->AddBuffer(pending_.Get())) ||
        FAILED(status = sample->SetSampleTime(time_)) ||
        FAILED(status = sample->SetSampleDuration(std::max<int64_t>(1, until - time_))) ||
        FAILED(status = sink_->WriteSample(stream_, sample.Get()))) return status;
    time_ = until;
    return S_OK;
}

HRESULT Mp4Writer::finish(int64_t time) {
    if (!pending_ || !sink_) return E_UNEXPECTED;
    const auto status = write_pending(std::max(time_ + frame_duration_, time));
    return FAILED(status) ? status : sink_->Finalize();
}

} // namespace wsnip::win
