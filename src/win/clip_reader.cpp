#include "win/clip_reader.hpp"

#include "core/clip_crop.hpp"

#include <mfapi.h>
#include <mferror.h>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace wsnip::win {
namespace {
class AttributeValue {
public:
    ~AttributeValue() { PropVariantClear(&value); }
    PROPVARIANT value{};
};

HRESULT subtype(IMFSourceReader& reader, DWORD stream, const GUID& major, const GUID& codec,
                ComPtr<IMFMediaType>& active) {
    ComPtr<IMFMediaType> requested;
    HRESULT status;
    if (FAILED(status = MFCreateMediaType(&requested)) || FAILED(status = requested->SetGUID(MF_MT_MAJOR_TYPE, major)) ||
        FAILED(status = requested->SetGUID(MF_MT_SUBTYPE, codec))) return status;
    if (major == MFMediaType_Audio) {
        if (FAILED(status = requested->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16)) ||
            FAILED(status = requested->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, audio_rate)) ||
            FAILED(status = requested->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, audio_channels))) return status;
    }
    if (FAILED(status = reader.SetCurrentMediaType(stream, nullptr, requested.Get()))) return status;
    return reader.GetCurrentMediaType(stream, &active);
}

int64_t metadata(IWICMetadataQueryReader& reader, const wchar_t* key, int64_t fallback) {
    AttributeValue item;
    if (FAILED(reader.GetMetadataByName(key, &item.value))) return fallback;
    switch (item.value.vt) {
    case VT_UI1: return item.value.bVal;
    case VT_UI2: return item.value.uiVal;
    case VT_UI4: return item.value.ulVal;
    default: return fallback;
    }
}
} // namespace

MediaRuntime::~MediaRuntime() {
    if (started_) MFShutdown();
    if (readwrite_) FreeLibrary(readwrite_);
    if (platform_) FreeLibrary(platform_);
}

HRESULT MediaRuntime::open(bool playback) {
    if (started_) return S_OK;
    platform_ = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!platform_) return HRESULT_FROM_WIN32(GetLastError());
    readwrite_ = LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!readwrite_) return HRESULT_FROM_WIN32(GetLastError());
    const auto status = MFStartup(MF_VERSION, playback ? MFSTARTUP_FULL : MFSTARTUP_LITE);
    started_ = SUCCEEDED(status);
    return status;
}

void Mp4ClipReader::refresh_video_layout(IMFMediaType& type, bool initial) {
    UINT32 w{}, h{};
    if (FAILED(MFGetAttributeSize(&type, MF_MT_FRAME_SIZE, &w, &h)) || !w || !h) return;
    coded_height_ = static_cast<int>(h);
    if (initial) info_.size = {static_cast<int>(w), static_cast<int>(h)};
    MFVideoArea aperture{};
    UINT32 blob_size{};
    if ((SUCCEEDED(type.GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&aperture), sizeof(aperture), &blob_size)) ||
         SUCCEEDED(type.GetBlob(MF_MT_GEOMETRIC_APERTURE, reinterpret_cast<UINT8*>(&aperture), sizeof(aperture), &blob_size))) &&
        blob_size == sizeof(aperture) && aperture.Area.cx > 0 && aperture.Area.cy > 0) {
        const int ox = std::max(0, static_cast<int>(aperture.OffsetX.value));
        const int oy = std::max(0, static_cast<int>(aperture.OffsetY.value));
        if (ox + aperture.Area.cx <= static_cast<LONG>(w) && oy + aperture.Area.cy <= static_cast<LONG>(h)) {
            aperture_origin_ = {ox, oy};
            if (initial) info_.size = {static_cast<int>(aperture.Area.cx), static_cast<int>(aperture.Area.cy)};
        }
    }
    UINT32 stride{};
    if (SUCCEEDED(type.GetUINT32(MF_MT_DEFAULT_STRIDE, &stride)) && stride != 0) {
        stride_ = static_cast<LONG>(stride);
    } else {
        LONG computed{};
        if (SUCCEEDED(MFGetStrideForBitmapInfoHeader(MFVideoFormat_RGB32.Data1, w, &computed))) stride_ = computed;
    }
}

HRESULT Mp4ClipReader::open(const std::filesystem::path& file, bool decode_audio) {
    HRESULT status = runtime_.open();
    if (FAILED(status)) return status;
    ComPtr<IMFAttributes> attrs;
    if (FAILED(status = MFCreateAttributes(&attrs, 1)) ||
        FAILED(status = attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE)) ||
        FAILED(status = MFCreateSourceReaderFromURL(file.c_str(), attrs.Get(), &reader_))) return status;
    bool video_found = false;
    for (DWORD index = 0; index < 8; ++index) {
        ComPtr<IMFMediaType> type;
        if (FAILED(reader_->GetNativeMediaType(index, 0, &type))) break;
        GUID major{};
        if (FAILED(type->GetGUID(MF_MT_MAJOR_TYPE, &major))) continue;
        if (!video_found && major == MFMediaType_Video) { video_found = true; video_ = index; }
        else if (!info_.audio && major == MFMediaType_Audio) { info_.audio = true; audio_ = index; }
        else if (info_.audio && !info_.secondary_audio && major == MFMediaType_Audio) {
            info_.secondary_audio = true;
            secondary_audio_ = index;
        }
    }
    if (!video_found) return MF_E_INVALIDMEDIATYPE;
    if (FAILED(status = reader_->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE)) ||
        FAILED(status = reader_->SetStreamSelection(video_, TRUE))) return status;
    ComPtr<IMFMediaType> type;
    if (FAILED(status = subtype(*reader_.Get(), video_, MFMediaType_Video, MFVideoFormat_RGB32, type))) return status;
    UINT32 w{}, h{};
    if (FAILED(status = MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h))) return status;
    if (!w || !h || w > 8192 || h > 8192 || static_cast<uint64_t>(w) * h > Image::max_pixels) return E_INVALIDARG;
    aperture_origin_ = {};
    refresh_video_layout(*type.Get(), true);
    if (stride_ == 0) return E_FAIL;
    UINT32 rate{}, base{};
    if (SUCCEEDED(MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &rate, &base)) && base)
        info_.fps = static_cast<int>(std::clamp<uint64_t>((static_cast<uint64_t>(rate) + base / 2u) / base, 1, 120));
    AttributeValue duration;
    status = reader_->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &duration.value);
    if (FAILED(status)) return status;
    if (duration.value.vt != VT_UI8 || duration.value.uhVal.QuadPart == 0 ||
        duration.value.uhVal.QuadPart > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) return E_INVALIDARG;
    info_.duration = static_cast<int64_t>(duration.value.uhVal.QuadPart);
    if (decode_audio && info_.audio) {
        if (FAILED(status = reader_->SetStreamSelection(audio_, TRUE))) return status;
        if (FAILED(status = subtype(*reader_.Get(), audio_, MFMediaType_Audio, MFAudioFormat_PCM, type))) return status;
        if (info_.secondary_audio) {
            secondary_audio_end_ = false;
            if (FAILED(status = reader_->SetStreamSelection(secondary_audio_, TRUE))) return status;
            if (FAILED(status = subtype(*reader_.Get(), secondary_audio_, MFMediaType_Audio, MFAudioFormat_PCM, type))) return status;
        }
    }
    return S_OK;
}

HRESULT Mp4ClipReader::seek(int64_t time) {
    PROPVARIANT value{};
    value.vt = VT_I8;
    value.hVal.QuadPart = std::clamp<int64_t>(time, 0, info_.duration - 1);
    const auto status = reader_->SetCurrentPosition(GUID_NULL, value);
    if (SUCCEEDED(status)) {
        video_end_ = audio_end_ = false;
        secondary_audio_end_ = !info_.secondary_audio;
    }
    return status;
}

HRESULT Mp4ClipReader::read(ClipSample& next, bool with_audio) {
    next = {};
    const bool all_audio_end = audio_end_ && secondary_audio_end_;
    if (video_end_ && (!with_audio || all_audio_end)) { next.kind = ClipSample::Kind::End; return S_OK; }
    DWORD selection = static_cast<DWORD>(MF_SOURCE_READER_ANY_STREAM);
    if (!with_audio || all_audio_end) selection = video_;
    else if (video_end_) {
        if (!audio_end_ && secondary_audio_end_) selection = audio_;
        else if (audio_end_ && !secondary_audio_end_) selection = secondary_audio_;
    }
    DWORD stream{}, flags{};
    auto status = reader_->ReadSample(selection, 0, &stream, &flags, &next.time, &next.sample);
    if (FAILED(status)) return status;
    if (flags & MF_SOURCE_READERF_ERROR) return E_FAIL;
    if (stream == video_ && (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)) {
        ComPtr<IMFMediaType> updated;
        if (SUCCEEDED(reader_->GetCurrentMediaType(video_, &updated)) && updated) {
            refresh_video_layout(*updated.Get(), false);
        }
    }
    if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
        if (stream == video_ || stream == static_cast<DWORD>(-1)) video_end_ = true;
        if (stream == audio_ || stream == static_cast<DWORD>(-1)) audio_end_ = true;
        if (info_.secondary_audio && (stream == secondary_audio_ || stream == static_cast<DWORD>(-1))) secondary_audio_end_ = true;
    }
    if (next.sample) {
        next.kind = stream == video_ ? ClipSample::Kind::Video : ClipSample::Kind::Audio;
        next.secondary_audio = info_.secondary_audio && stream == secondary_audio_;
    } else if (video_end_ && (!with_audio || (audio_end_ && secondary_audio_end_))) {
        next.kind = ClipSample::Kind::End;
    }
    return S_OK;
}

HRESULT Mp4ClipReader::image_at(int64_t time, Image& frame, std::stop_token stop, std::optional<Rect> crop) {
    constexpr auto cancelled = HRESULT_FROM_WIN32(ERROR_CANCELLED);
    if (stop.stop_requested()) return cancelled;
    if (!reader_ || info_.duration <= 0) return E_UNEXPECTED;
    time = std::clamp<int64_t>(time, 0, info_.duration - 1);
    auto status = seek(time);
    if (FAILED(status)) return status;
    ClipSample held, next;
    while (!stop.stop_requested()) {
        if (FAILED(status = read(next))) return status;
        if (next.kind == ClipSample::Kind::End) break;
        if (next.kind != ClipSample::Kind::Video) continue;
        if (next.time >= time) return image(next.time == time || !held.sample ? next : held, frame, crop);
        held = std::move(next);
    }
    if (stop.stop_requested()) return cancelled;
    return held.sample ? image(held, frame, crop) : E_FAIL;
}

HRESULT Mp4ClipReader::image(const ClipSample& sample, Image& frame, std::optional<Rect> crop) const {
    const Rect bounds{0, 0, info_.size.x, info_.size.y};
    const auto area = crop.value_or(bounds);
    if (area.empty() || intersect(bounds, area) != area) return E_INVALIDARG;
    ComPtr<IMFMediaBuffer> buffer;
    DWORD buffer_count{};
    HRESULT status = E_FAIL;
    if (SUCCEEDED(sample.sample->GetBufferCount(&buffer_count)) && buffer_count == 1) {
        status = sample.sample->GetBufferByIndex(0, &buffer);
    }
    if (FAILED(status) || !buffer) {
        status = sample.sample->ConvertToContiguousBuffer(&buffer);
    }
    if (FAILED(status)) return status;
    if (frame.width() != area.width() || frame.height() != area.height()) frame = Image(area.width(), area.height());
    if (frame.empty()) return E_OUTOFMEMORY;
    const auto copy = [&](const BYTE* scan, LONG stride) {
        for (int y = 0; y < frame.height(); ++y) {
            const auto offset = static_cast<ptrdiff_t>(aperture_origin_.y + area.top + y) * stride +
                                4 * (aperture_origin_.x + area.left);
            std::memcpy(frame.row(y), scan + offset, static_cast<size_t>(frame.width()) * 4);
        }
        frame.make_opaque();
    };
    const int required_width = aperture_origin_.x + info_.size.x;
    const int rows_in_buffer = std::max(coded_height_, aperture_origin_.y + info_.size.y);
    ComPtr<IMF2DBuffer> rows;
    BYTE* bytes{};
    LONG stride{};
    if (SUCCEEDED(buffer.As(&rows)) && SUCCEEDED(rows->Lock2D(&bytes, &stride))) {
        if (std::abs(static_cast<int64_t>(stride)) >= 4ll * required_width) copy(bytes, stride);
        else status = E_FAIL;
        rows->Unlock2D();
        return status;
    }
    DWORD length{};
    if (FAILED(status = buffer->Lock(&bytes, nullptr, &length))) return status;
    LONG effective_stride = stride_;
    if (rows_in_buffer > 0 && length % static_cast<DWORD>(rows_in_buffer) == 0) {
        const LONG inferred = static_cast<LONG>(length / static_cast<DWORD>(rows_in_buffer));
        if (inferred >= 4 * required_width && (inferred % 4) == 0 && inferred > std::abs(effective_stride)) {
            effective_stride = effective_stride < 0 ? -inferred : inferred;
        }
    }
    const auto abs_stride = std::abs(static_cast<int64_t>(effective_stride));
    const auto offset = abs_stride * (rows_in_buffer - 1);
    if (abs_stride < 4ll * required_width || length < offset + 4ll * required_width) status = E_FAIL;
    else copy(bytes + (effective_stride < 0 ? offset : 0), effective_stride);
    buffer->Unlock();
    return status;
}

HRESULT Mp4ClipReader::audio(const ClipSample& sample, std::vector<int16_t>& pcm) const {
    ComPtr<IMFMediaBuffer> buffer;
    auto status = sample.sample->ConvertToContiguousBuffer(&buffer);
    if (FAILED(status)) return status;
    DWORD length{};
    if (FAILED(status = buffer->GetCurrentLength(&length))) return status;
    if (length > 1024 * 1024 || length % (sizeof(int16_t) * audio_channels)) return E_FAIL;
    pcm.resize(length / sizeof(int16_t));
    BYTE* bytes{};
    if (FAILED(status = buffer->Lock(&bytes, nullptr, nullptr))) return status;
    if (length) std::memcpy(pcm.data(), bytes, length);
    return buffer->Unlock();
}

HRESULT GifClipReader::open(const std::filesystem::path& file, std::stop_token stop) {
    wic_ = imaging_factory();
    if (!wic_) return E_FAIL;
    HRESULT status;
    if (FAILED(status = wic_->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder_))) return status;
    GUID format{};
    if (FAILED(status = decoder_->GetContainerFormat(&format))) return status;
    if (format != GUID_ContainerFormatGif) return E_INVALIDARG;
    UINT frames{};
    if (FAILED(status = decoder_->GetFrameCount(&frames))) return status;
    if (!frames || frames > 500'000) return E_INVALIDARG;
    ComPtr<IWICMetadataQueryReader> header;
    if (FAILED(status = decoder_->GetMetadataQueryReader(&header))) return status;
    const auto width = metadata(*header.Get(), L"/logscrdesc/Width", 0);
    const auto height = metadata(*header.Get(), L"/logscrdesc/Height", 0);
    if (width <= 0 || height <= 0 || width > 4096 || height > 4096) return E_INVALIDARG;
    info_.size = {static_cast<int>(width), static_cast<int>(height)};
    info_.fps = 16;
    auto times = std::make_shared<std::vector<int64_t>>();
    times->reserve(static_cast<size_t>(frames) + 1);
    times->push_back(0);
    for (UINT i = 0; i < frames; ++i) {
        if (stop.stop_requested()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        ComPtr<IWICBitmapFrameDecode> tile;
        ComPtr<IWICMetadataQueryReader> metadata_reader;
        if (FAILED(status = decoder_->GetFrame(i, &tile)) || FAILED(status = tile->GetMetadataQueryReader(&metadata_reader))) return status;
        // Capture writes disposal mode 1. Refuse other modes rather than
        // assembling delta tiles onto the wrong background.
        if (metadata(*metadata_reader.Get(), L"/grctlext/Disposal", 0) > 1) return E_INVALIDARG;
        const auto delay = std::max<int64_t>(1, metadata(*metadata_reader.Get(), L"/grctlext/Delay", 10));
        times->push_back(times->back() + delay * (media_second / 100));
    }
    info_.duration = times->back();
    times_ = std::move(times);
    image_ = Image(info_.size.x, info_.size.y);
    return frame(0, stop) ? S_OK : E_FAIL;
}

size_t GifClipReader::frame_index(int64_t time) const {
    if (!count()) return 0;
    time = std::clamp<int64_t>(time, 0, info_.duration - 1);
    return static_cast<size_t>(std::upper_bound(times_->begin(), times_->end(), time) - times_->begin() - 1);
}

bool GifClipReader::frame(size_t index, std::stop_token stop) {
    if (index >= count()) return false;
    if (current_ > static_cast<int64_t>(index)) {
        std::ranges::fill(image_.pixels(), 0xff000000u);
        current_ = -1;
    }
    while (current_ < static_cast<int64_t>(index)) {
        if (stop.stop_requested() || !draw(static_cast<size_t>(current_ + 1))) return false;
        ++current_;
    }
    return true;
}

bool GifClipReader::draw(size_t index) {
    ComPtr<IWICBitmapFrameDecode> tile;
    ComPtr<IWICMetadataQueryReader> tags;
    if (FAILED(decoder_->GetFrame(static_cast<UINT>(index), &tile)) || FAILED(tile->GetMetadataQueryReader(&tags))) return false;
    UINT w{}, h{};
    if (FAILED(tile->GetSize(&w, &h))) return false;
    const auto x = metadata(*tags.Get(), L"/imgdesc/Left", 0);
    const auto y = metadata(*tags.Get(), L"/imgdesc/Top", 0);
    if (!w || !h || x + w > info_.size.x || y + h > info_.size.y) return false;
    ComPtr<IWICFormatConverter> converter;
    tile_pixels_.resize(static_cast<size_t>(w) * h);
    if (FAILED(wic_->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(tile.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                      nullptr, 0, WICBitmapPaletteTypeCustom)) ||
        FAILED(converter->CopyPixels(nullptr, w * 4, w * h * 4, reinterpret_cast<BYTE*>(tile_pixels_.data())))) return false;
    for (UINT row = 0; row < h; ++row)
        std::copy_n(tile_pixels_.data() + static_cast<size_t>(row) * w, w, image_.row(static_cast<int>(y + row)) + x);
    return true;
}

HRESULT read_clip_frame(const std::filesystem::path& path, RecordingFormat format, int64_t time,
                        Image& frame, std::stop_token stop, std::optional<Rect> crop) {
    const auto cancelled = HRESULT_FROM_WIN32(ERROR_CANCELLED);
    if (stop.stop_requested()) return cancelled;
    if (format == RecordingFormat::Mp4) {
        Mp4ClipReader reader;
        const auto status = reader.open(path, false);
        if (FAILED(status)) return status;
        if (crop) crop = clip_crop_rect(reader.info().size, *crop, true);
        return reader.image_at(time, frame, stop, crop);
    }
    GifClipReader reader;
    const auto status = reader.open(path, stop);
    if (FAILED(status)) return status;
    if (crop) {
        crop = clip_crop_rect(reader.info().size, *crop, false);
        if (crop->empty()) return E_INVALIDARG;
    }
    if (!reader.frame_at(time, stop)) return stop.stop_requested() ? cancelled : E_FAIL;
    frame = crop ? reader.image().crop(*crop) : reader.image();
    return frame.empty() ? E_OUTOFMEMORY : S_OK;
}

} // namespace wsnip::win
