#include "win/recording_worker.hpp"

#include "core/gif_writer.hpp"
#include "win/desktop_duplication.hpp"
#include "win/mp4_writer.hpp"

#include <dwmapi.h>
#include <chrono>
#include <fstream>
#include <memory>
#include <optional>

namespace wsnip::win {
namespace {
using Clock = std::chrono::steady_clock;
using MediaTime = std::chrono::duration<int64_t, std::ratio<1, media_second>>;
using CaptureState = DesktopDuplication::State;

int64_t now_media_time() { return std::chrono::duration_cast<MediaTime>(Clock::now().time_since_epoch()).count(); }

// High-resolution pacing is scoped to recording. It leaves the system timer
// resolution and the idle tray thread alone.
class FrameTimer {
public:
    DWORD wait(HANDLE changed, Clock::duration remaining) const {
        if (remaining <= Clock::duration::zero()) return WAIT_TIMEOUT;
        LARGE_INTEGER deadline{};
        deadline.QuadPart = -std::chrono::ceil<MediaTime>(remaining).count();
        if (timer_ && SetWaitableTimer(timer_.get(), &deadline, 0, nullptr, nullptr, FALSE)) {
            const HANDLE ready[]{changed, timer_.get()};
            const auto signalled = WaitForMultipleObjects(2, ready, FALSE, INFINITE);
            return signalled == WAIT_OBJECT_0 + 1 ? WAIT_TIMEOUT : signalled;
        }
        const auto milliseconds = std::chrono::ceil<std::chrono::milliseconds>(remaining).count();
        return WaitForSingleObject(changed, static_cast<DWORD>(milliseconds));
    }
private:
    std::unique_ptr<void, decltype(&CloseHandle)> timer_{
        CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_MODIFY_STATE | SYNCHRONIZE),
        CloseHandle};
};

class Apartment {
public:
    Apartment() : status(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
    ~Apartment() { if (SUCCEEDED(status)) CoUninitialize(); }
    const HRESULT status;
};

class Encoder {
public:
    HRESULT open(const std::filesystem::path& file, Point size, int rate, RecordingOptions options) {
        size_ = size;
        if (options.format == RecordingFormat::Mp4) {
            mp4_.emplace();
            return mp4_->open(file, size, rate, options.quality);
        }
        output_.open(file, std::ios::binary | std::ios::trunc);
        if (!output_) return HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);
        gif_.emplace(output_, size);
        return gif_->valid() ? S_OK : HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);
    }

    HRESULT frame(Image image, int64_t time) {
        if (image.bounds() != Rect{0, 0, size_.x, size_.y}) image = scale_recording_frame(image, size_);
        if (image.empty()) return E_INVALIDARG;
        if (mp4_) return mp4_->add(image, time);
        return gif_->add(std::move(image), time) ? S_OK : HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);
    }

    HRESULT hold(int64_t time) { return mp4_ ? mp4_->hold(time) : S_OK; }

    HRESULT finish(int64_t time) {
        if (mp4_) return mp4_->finish(time);
        const bool encoded = gif_->finish(time);
        output_.close();
        return encoded && output_ ? S_OK : HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);
    }

private:
    Point size_;
    std::ofstream output_;
    std::optional<GifWriter> gif_;
    std::optional<Mp4Writer> mp4_;
};
} // namespace

RecordingWorker::~RecordingWorker() {
    cancel();
    join();
    if (changed_) CloseHandle(changed_);
}

void RecordingWorker::join() {
    if (thread_.joinable()) thread_.join();
}

bool RecordingWorker::start(HWND recipient, Rect region, RecordingOptions options, int display_rate, std::filesystem::path file) {
    changed_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!changed_) return false;
    try {
        thread_ = std::thread([=, this, path = std::move(file)] {
            HRESULT result = E_FAIL;
            try { result = run(recipient, region, options, display_rate, path); }
            catch (const std::bad_alloc&) { result = E_OUTOFMEMORY; }
            catch (...) {}
            PostMessageW(recipient, recording_stopped, static_cast<WPARAM>(result), 0);
        });
        return true;
    } catch (...) {
        return false;
    }
}

void RecordingWorker::pause(bool paused) {
    {
        std::lock_guard lock(mutex_);
        if (paused && state_ == State::Capturing) {
            clock_.pause(now_media_time());
            state_ = State::Paused;
            ++generation_;
        } else if (!paused && state_ == State::Paused) {
            clock_.resume(now_media_time());
            state_ = State::Capturing;
            ++generation_;
        }
    }
    if (changed_) SetEvent(changed_);
}

void RecordingWorker::finish() {
    {
        std::lock_guard lock(mutex_);
        if (state_ != State::Capturing && state_ != State::Paused) return;
        clock_.pause(now_media_time());
        state_ = State::Finishing;
        ++generation_;
    }
    if (changed_) SetEvent(changed_);
}

void RecordingWorker::cancel() {
    {
        std::lock_guard lock(mutex_);
        state_ = State::Cancelled;
        ++generation_;
    }
    if (changed_) SetEvent(changed_);
}

int64_t RecordingWorker::elapsed() const {
    std::lock_guard lock(mutex_);
    return clock_.at(now_media_time());
}

HRESULT RecordingWorker::run(HWND recipient, Rect region, RecordingOptions options, int display_rate, const std::filesystem::path& file) {
    Apartment com;
    if (FAILED(com.status)) return com.status;
    const auto size = recording_size({region.width(), region.height()}, options);
    const int rate = recording_rate(options, display_rate);
    const auto interval = std::chrono::nanoseconds(1'000'000'000 / rate);
    Encoder encoder;
    auto status = encoder.open(file, size, rate, options);
    if (FAILED(status)) return status;
    DwmFlush();
    RegionCaptureSource source(region);
    Image first;
    if (source.sample(first, true) != CaptureState::Changed || first.empty()) return E_FAIL;
    {
        std::lock_guard lock(mutex_);
        if (state_ == State::Cancelled) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        clock_.resume(now_media_time());
        state_ = State::Capturing;
    }
    if (FAILED(status = encoder.frame(std::move(first), 0))) return status;
    PostMessageW(recipient, recording_started, 0, 0);

    FrameTimer timer;
    auto next_frame = Clock::now() + interval;
    int failures = 0;
    uint64_t captured_generation = 0;
    for (;;) {
        int64_t timestamp;
        uint64_t generation;
        State state;
        {
            std::lock_guard lock(mutex_);
            state = state_;
            timestamp = clock_.at(now_media_time());
            generation = generation_;
        }
        if (state == State::Cancelled) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        if (state == State::Finishing) return encoder.finish(timestamp);
        if (state == State::Paused) {
            if (WaitForSingleObject(changed_, INFINITE) == WAIT_FAILED) return HRESULT_FROM_WIN32(GetLastError());
            next_frame = Clock::now();
            continue;
        }
        const auto waiting = next_frame - Clock::now();
        if (waiting > Clock::duration::zero()) {
            if (timer.wait(changed_, waiting) == WAIT_FAILED) return HRESULT_FROM_WIN32(GetLastError());
            continue;
        }
        const auto sampled_at = Clock::now();
        Image frame;
        const auto captured = source.sample(frame, generation != captured_generation);
        next_frame = std::max(next_frame + interval, sampled_at);
        {
            std::lock_guard lock(mutex_);
            // Do not commit a frame that raced with pause, resume or stop.
            if (generation_ != generation) continue;
        }
        switch (captured) {
        case CaptureState::Changed:
            failures = 0;
            captured_generation = generation;
            status = encoder.frame(std::move(frame), timestamp);
            break;
        case CaptureState::Unchanged:
            failures = 0;
            status = encoder.hold(timestamp);
            break;
        case CaptureState::Unavailable:
            if (++failures >= rate) return E_FAIL;
            status = encoder.hold(timestamp);
            break;
        }
        if (FAILED(status)) return status;
    }
}

} // namespace wsnip::win
