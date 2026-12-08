#pragma once

#include "core/recording.hpp"

#include <windows.h>
#include <filesystem>
#include <mutex>
#include <thread>

namespace wsnip::win {

inline constexpr UINT recording_started = WM_APP + 22;
inline constexpr UINT recording_stopped = WM_APP + 23;

class RecordingWorker {
public:
    ~RecordingWorker();
    bool start(HWND recipient, Rect region, RecordingOptions options, int display_rate, std::filesystem::path file);
    void pause(bool paused);
    void finish();
    void cancel();
    void join();
    int64_t elapsed() const;

private:
    enum class State { Preparing, Capturing, Paused, Finishing, Cancelled };
    HRESULT run(HWND recipient, Rect region, RecordingOptions options, int display_rate, const std::filesystem::path& file);

    mutable std::mutex mutex_;
    HANDLE changed_{};
    std::thread thread_;
    State state_{State::Preparing};
    RecordingClock clock_;
    uint64_t generation_{};
};

} // namespace wsnip::win
