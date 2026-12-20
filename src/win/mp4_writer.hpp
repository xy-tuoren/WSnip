#pragma once

#include "core/recording.hpp"
#include "win/graphics.hpp"

#include <mfidl.h>
#include <mfreadwrite.h>
#include <filesystem>

namespace wsnip::win {

class Mp4Writer {
public:
    Mp4Writer() = default;
    ~Mp4Writer();
    Mp4Writer(const Mp4Writer&) = delete;
    Mp4Writer& operator=(const Mp4Writer&) = delete;

    enum class Encoder { PreferHardware, LowLatencySoftware };
    HRESULT open(const std::filesystem::path& path, Point size, int fps, RecordingQuality quality,
                 bool audio = false, bool real_time = true, Encoder encoder = Encoder::PreferHardware,
                 bool secondary_audio = false);
    HRESULT add(const Image& image, int64_t time);
    HRESULT add_audio(std::span<const int16_t> pcm, int64_t start_frame, bool secondary = false);
    HRESULT hold(int64_t time);
    HRESULT finish(int64_t time, bool extend_last_frame = true);

private:
    HRESULT open_sink(const std::filesystem::path& path, int fps, RecordingQuality quality, bool audio, bool secondary_audio,
                      bool allow_hardware, bool real_time, bool low_latency = false);
    HRESULT write_pending(int64_t until);

    HMODULE platform_{};
    HMODULE readwrite_{};
    bool started_{};
    bool has_audio_{};
    bool has_secondary_audio_{};
    bool live_audio_{};
    bool allow_hardware_{};
    ComPtr<IMFSinkWriter> sink_;
    ComPtr<IMFMediaBuffer> pending_;
    Point size_;
    DWORD stream_{};
    DWORD audio_stream_{};
    DWORD secondary_audio_stream_{};
    int64_t time_{};
    int64_t frame_duration_{};
};

} // namespace wsnip::win
