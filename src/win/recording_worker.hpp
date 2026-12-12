#pragma once

#include "core/recording_overlay.hpp"

#include <windows.h>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <thread>

namespace wsnip::win {

inline constexpr UINT recording_started = WM_APP + 22;
inline constexpr UINT recording_stopped = WM_APP + 23;

class RecordingWorker {
public:
    ~RecordingWorker();
    bool start(HWND recipient, Rect region, RecordingOptions options, int display_rate, int dpi, std::filesystem::path file);
    void set_overlay(std::shared_ptr<const RecordingOverlay> overlay);
    void pause(bool paused);
    void finish();
    void cancel();
    void join();
    int64_t elapsed() const;
    RecordingAudio interrupted_audio() const { return interrupted_audio_.load(std::memory_order_relaxed); }

private:
    enum class State { Preparing, Capturing, Paused, Finishing, Cancelled };
    HRESULT run(HWND recipient, Rect region, RecordingOptions options, int display_rate, int dpi, const std::filesystem::path& file);

    mutable std::mutex mutex_;
    HANDLE changed_{};
    std::thread thread_;
    State state_{State::Preparing};
    RecordingClock clock_;
    std::shared_ptr<const RecordingOverlay> overlay_;
    uint64_t generation_{};
    std::atomic<RecordingAudio> interrupted_audio_{RecordingAudio::None};
};

} // namespace wsnip::win
