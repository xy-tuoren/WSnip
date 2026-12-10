#pragma once

#include "win/clip_reader.hpp"

#include <condition_variable>
#include <thread>

namespace wsnip::win {

inline constexpr UINT clip_previews_ready = WM_APP + 36;
inline constexpr size_t clip_thumbnail_count = 8;

struct ClipPreviews {
    std::optional<ClipInfo> info;
    std::shared_ptr<const std::vector<int64_t>> gif_frame_times;
    std::shared_ptr<const Image> frame;
    std::array<std::shared_ptr<const Image>, clip_thumbnail_count> thumbnails;
    HRESULT status{S_OK};
};

class ClipPreviewWorker {
public:
    ~ClipPreviewWorker() { stop(); }
    void start(HWND window, std::filesystem::path path, RecordingFormat format);
    void request(int64_t position);
    ClipPreviews latest();
    void stop();

private:
    HRESULT run(HWND window, const std::filesystem::path& path, RecordingFormat format, std::stop_token stop);
    HRESULT run_mp4(HWND window, const std::filesystem::path& path, std::stop_token stop);
    void notify(HWND window);
    std::jthread thread_;
    std::condition_variable_any changed_;
    std::mutex mutex_;
    ClipPreviews result_;
    std::optional<int64_t> position_;
    bool notified_{};
};

} // namespace wsnip::win
