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

    HRESULT open(const std::filesystem::path& path, Point size, int fps, RecordingQuality quality);
    HRESULT add(const Image& image, int64_t time);
    HRESULT hold(int64_t time);
    HRESULT finish(int64_t time);

private:
    HRESULT open_sink(const std::filesystem::path& path, int fps, RecordingQuality quality, bool allow_hardware);
    HRESULT write_pending(int64_t until);

    HMODULE platform_{};
    HMODULE readwrite_{};
    bool started_{};
    ComPtr<IMFSinkWriter> sink_;
    ComPtr<IMFMediaBuffer> pending_;
    Point size_;
    DWORD stream_{};
    int64_t time_{};
    int64_t frame_duration_{};
};

} // namespace wsnip::win
