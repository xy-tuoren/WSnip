#pragma once

#include "core/recording.hpp"
#include "win/graphics.hpp"

#include <mfidl.h>
#include <mfreadwrite.h>
#include <filesystem>
#include <memory>
#include <stop_token>

namespace wsnip::win {

struct ClipInfo {
    Point size;
    int64_t duration{};
    int fps{30};
    bool audio{};
    bool secondary_audio{};
};

class MediaRuntime {
public:
    ~MediaRuntime();
    MediaRuntime() = default;
    MediaRuntime(const MediaRuntime&) = delete;
    MediaRuntime& operator=(const MediaRuntime&) = delete;
    HRESULT open(bool playback = false);

private:
    HMODULE platform_{};
    HMODULE readwrite_{};
    bool started_{};
};

struct ClipSample {
    enum class Kind { Skip, Video, Audio, End };
    Kind kind{};
    bool secondary_audio{};
    int64_t time{};
    ComPtr<IMFSample> sample;
};

class Mp4ClipReader {
public:
    HRESULT open(const std::filesystem::path& file, bool decode_audio);
    HRESULT seek(int64_t time);
    HRESULT read(ClipSample& next, bool with_audio = false);
    HRESULT image(const ClipSample& sample, Image& frame, std::optional<Rect> crop = {}) const;
    HRESULT image_at(int64_t time, Image& frame, std::stop_token stop = {}, std::optional<Rect> crop = {});
    HRESULT audio(const ClipSample& sample, std::vector<int16_t>& pcm) const;
    const ClipInfo& info() const { return info_; }

private:
    void refresh_video_layout(IMFMediaType& type, bool initial);
    MediaRuntime runtime_;
    ComPtr<IMFSourceReader> reader_;
    ClipInfo info_;
    DWORD video_{static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM)};
    DWORD audio_{static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM)};
    DWORD secondary_audio_{static_cast<DWORD>(-1)};
    LONG stride_{};
    int coded_height_{};
    Point aperture_origin_{};
    bool video_end_{};
    bool audio_end_{};
    bool secondary_audio_end_{true};
};

// WSnip writes opaque GIFs with retained, local-palette delta tiles. Only
// the reconstructed frame and its timing index are retained while seeking.
class GifClipReader {
public:
    HRESULT open(const std::filesystem::path& file, std::stop_token stop = {});
    bool frame_at(int64_t time, std::stop_token stop = {}) { return frame(frame_index(time), stop); }
    bool frame(size_t index, std::stop_token stop = {});
    size_t frame_index(int64_t time) const;
    int64_t start(size_t index) const { return (*times_)[index]; }
    size_t count() const { return times_ ? times_->size() - 1 : 0; }
    std::shared_ptr<const std::vector<int64_t>> frame_times() const { return times_; }
    const ClipInfo& info() const { return info_; }
    const Image& image() const { return image_; }

private:
    bool draw(size_t index);
    ComPtr<IWICBitmapDecoder> decoder_;
    ComPtr<IWICImagingFactory> wic_;
    ClipInfo info_;
    std::shared_ptr<const std::vector<int64_t>> times_;
    std::vector<uint32_t> tile_pixels_;
    Image image_;
    int64_t current_{-1};
};

HRESULT read_clip_frame(const std::filesystem::path& path, RecordingFormat format, int64_t time,
                        Image& frame, std::stop_token stop = {}, std::optional<Rect> crop = {});

} // namespace wsnip::win
