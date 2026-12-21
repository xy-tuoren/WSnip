#include "win/recording_worker.hpp"
#include "win/recording_compositor.hpp"

#include "core/gif_writer.hpp"
#include "win/audio_capture.hpp"
#include "win/desktop_duplication.hpp"
#include "win/hdr_recording_capture.hpp"
#include "win/mp4_writer.hpp"

#include <dwmapi.h>
#include <chrono>
#include <cstring>
#include <fstream>
#include <memory>
#include <optional>

namespace wsnip::win {
namespace {
using Clock = std::chrono::steady_clock;
using MediaTime = std::chrono::duration<int64_t, std::ratio<1, media_second>>;
using CaptureState = DesktopDuplication::State;
enum class FrameSource { Duplication, Gdi, Hdr };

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
            const bool dual = options.audio == RecordingAudio::Both && options.separate_audio_tracks;
            return mp4_->open(file, size, rate, options.quality, options.audio != RecordingAudio::None,
                              true, Mp4Writer::Encoder::PreferHardware, dual);
        }
        output_.open(file, std::ios::binary | std::ios::trunc);
        if (!output_) return HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);
        gif_.emplace(output_, size);
        return gif_->valid() ? S_OK : HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);
    }

    HRESULT frame(const Image& image, int64_t time) {
        if (image.empty() || image.bounds() != Rect{0, 0, size_.x, size_.y}) return E_INVALIDARG;
        if (mp4_) return mp4_->add(image, time);
        return gif_->add(image, time) ? S_OK : HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);
    }

    HRESULT hold(int64_t time) { return mp4_ ? mp4_->hold(time) : S_OK; }

    HRESULT audio(std::span<const int16_t> samples, int64_t frame, bool secondary = false) {
        return mp4_->add_audio(samples, frame, secondary);
    }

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

// Keep the last uncomposited frame so an overlay can move or disappear on a
// static desktop. Never draw into that frame or feed a composite back into it.
class ClipFrames {
public:
    ClipFrames(Rect region, Point output, int dpi, bool show_cursor)
        : region_(region), source_(recording_pixel_extent({region.width(), region.height()}, output)), size_(output), dpi_(dpi),
          show_cursor_(show_cursor) {}

    FrameReadback sdr_target() const { return {size_, clean_.empty() ? nullptr : &clean_}; }

    HRESULT send(Encoder& encoder, Image captured, FrameSource source, const DuplicationPointer& pointer,
                 std::shared_ptr<const RecordingOverlay> overlay, int64_t time) {
        bool new_image = !captured.empty();
        const bool software_cursor = source != FrameSource::Duplication;
        const bool backend_changed = new_image && software_cursor != software_cursor_;
        if (new_image) {
            software_cursor_ = software_cursor;
            auto next = captured.width() == size_.x && captured.height() == size_.y
                ? std::move(captured) : scale_recording_frame(captured, size_);
            if (next.empty()) return E_FAIL;
            // SDR sources already filter duplicates before returning pixels.
            // WGC can supply unchanged pixels and still needs this check.
            new_image = source != FrameSource::Hdr || backend_changed || clean_.empty() ||
                std::memcmp(clean_.pixels().data(), next.pixels().data(), next.pixels().size_bytes()) != 0;
            if (new_image) clean_ = std::move(next);
        }
        if (clean_.empty()) return E_FAIL;
        if (show_cursor_ && software_cursor_) gdi_pointer_.sample(region_);
        const bool cursor = show_cursor_ && (software_cursor_ ? gdi_pointer_.visible() : pointer.visible && pointer.shape.valid() &&
            !intersect({0, 0, source_.x, source_.y}, {pointer.origin.x, pointer.origin.y,
                pointer.origin.x + pointer.shape.size.x, pointer.origin.y + pointer.shape.size.y}).empty());
        const auto cursor_revision = software_cursor_ ? gdi_pointer_.revision() : pointer.revision;
        const bool cursor_changed = cursor != last_cursor_ || (cursor && (backend_changed || last_cursor_revision_ != cursor_revision));
        const bool overlay_visible = overlay && overlay->visible(time);
        const bool redraw = overlay_visible && (last_overlay_ != overlay || !last_visible_ || overlay->evolves(last_time_, time));
        if (!new_image && !cursor_changed && !redraw && overlay_visible == last_visible_) return encoder.hold(time);
        if (redraw && !compositor_.render(*overlay, source_, size_, dpi_, time, false)) return E_FAIL;
        last_overlay_ = std::move(overlay);
        last_time_ = time;
        last_visible_ = overlay_visible;
        last_cursor_ = cursor;
        last_cursor_revision_ = cursor_revision;
        if (!cursor && !overlay_visible) return encoder.frame(clean_, time);
        output_ = clean_;
        if (overlay_visible && !compositor_.blend(output_)) return E_FAIL;
        // A visible DXGI pointer is supplied separately. An embedded pointer
        // is already in clean_ and must not be drawn a second time.
        if (cursor) {
            if (software_cursor_) gdi_pointer_.draw(output_, source_);
            else pointer.shape.draw(output_, pointer.origin, source_);
        }
        return encoder.frame(output_, time);
    }

private:
    Rect region_;
    Point source_, size_;
    int dpi_;
    bool show_cursor_;
    Image clean_, output_;
    GdiRecordingPointer gdi_pointer_;
    RecordingCompositor compositor_;
    std::shared_ptr<const RecordingOverlay> last_overlay_;
    int64_t last_time_{};
    uint64_t last_cursor_revision_{};
    bool software_cursor_{}, last_cursor_{}, last_visible_{};
};

class SoundTrack {
public:
    HRESULT open(RecordingOptions options) {
        if (options.format != RecordingFormat::Mp4 || options.audio == RecordingAudio::None) return S_OK;
        timeline_.emplace();
        if (options.audio == RecordingAudio::Both && options.separate_audio_tracks) {
            mic_timeline_.emplace();
        } else if (options.audio == RecordingAudio::Both) {
            // Preserve headroom when live-mixing system audio + microphone onto one AAC track.
            timeline_->set_output_scale(0.55f);
        }
        return capture_.open(options.audio);
    }

    HRESULT resume(Encoder& encoder, int64_t start, int64_t offset) {
        if (!timeline_ || (capture_.running() && start_ == start)) return S_OK;
        const auto status = pause(encoder, offset);
        if (FAILED(status)) return status;
        start_ = start;
        offset_ = offset;
        return capture_.start();
    }

    RecordingAudio interrupted() const { return capture_.interrupted(); }

    HRESULT sample(Encoder& encoder, int64_t end) {
        if (!capture_.running()) return S_OK;
        const auto status = capture_.mix(*timeline_, mic_timeline_ ? &*mic_timeline_ : nullptr,
                                         start_, offset_, end + media_second / 10, false);
        if (FAILED(status)) return status;
        // Let each endpoint deliver its buffered packets before committing the mix.
        return flush(encoder, end - media_second * 8 / 100);
    }

    HRESULT pause(Encoder& encoder, int64_t end) {
        if (!capture_.running()) return S_OK;
        auto status = capture_.mix(*timeline_, mic_timeline_ ? &*mic_timeline_ : nullptr,
                                   start_, offset_, end, true);
        capture_.stop();
        if (SUCCEEDED(status)) status = flush(encoder, end);
        timeline_->clear_pending();
        if (mic_timeline_) mic_timeline_->clear_pending();
        return status;
    }

private:
    HRESULT flush_track(Encoder& encoder, AudioTimeline& track, int64_t end, bool secondary) {
        std::array<int16_t, 1920 * audio_channels> block;
        const auto until = audio_frame_at(end);
        while (track.cursor() < until) {
            const auto first = track.cursor();
            const auto count = track.read(until, block);
            const auto status = encoder.audio(std::span<const int16_t>(block).first(count), first, secondary);
            if (FAILED(status)) return status;
        }
        return S_OK;
    }

    HRESULT flush(Encoder& encoder, int64_t end) {
        auto status = flush_track(encoder, *timeline_, end, false);
        if (SUCCEEDED(status) && mic_timeline_) status = flush_track(encoder, *mic_timeline_, end, true);
        return status;
    }

    RecordingAudioCapture capture_;
    std::optional<AudioTimeline> timeline_;
    std::optional<AudioTimeline> mic_timeline_;
    int64_t start_{};
    int64_t offset_{};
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

bool RecordingWorker::start(HWND recipient, Rect region, RecordingOptions options, int display_rate, int dpi, std::filesystem::path file) {
    changed_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!changed_) return false;
    try {
        thread_ = std::thread([=, this, path = std::move(file)] {
            HRESULT result = E_FAIL;
            try { result = run(recipient, region, options, display_rate, dpi, path); }
            catch (const std::bad_alloc&) { result = E_OUTOFMEMORY; }
            catch (...) {}
            PostMessageW(recipient, recording_stopped, static_cast<WPARAM>(result), 0);
        });
        return true;
    } catch (...) {
        return false;
    }
}

void RecordingWorker::set_overlay(std::shared_ptr<const RecordingOverlay> overlay) {
    std::lock_guard lock(mutex_);
    overlay_.swap(overlay);
}

void RecordingWorker::pause(bool paused) {
    {
        std::lock_guard lock(mutex_);
        if (paused && state_ == State::Capturing) {
            clock_.pause(recording_time());
            state_ = State::Paused;
            ++generation_;
        } else if (!paused && state_ == State::Paused) {
            clock_.resume(recording_time());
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
        clock_.pause(recording_time());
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
    return clock_.at(recording_time());
}

HRESULT RecordingWorker::run(HWND recipient, Rect region, RecordingOptions options, int display_rate, int dpi, const std::filesystem::path& file) {
    Apartment com;
    if (FAILED(com.status)) return com.status;
    const auto size = recording_size({region.width(), region.height()}, options);
    int rate = recording_rate(options, display_rate);
    // Avoid H.264 Level saturation on 4K/5K high-refresh displays when Display Native FPS is chosen.
    if (options.format == RecordingFormat::Mp4 && options.frames_per_second == 0 && std::max(size.x, size.y) > 2560) {
        rate = std::min(rate, 60);
    }
    const auto interval = std::chrono::nanoseconds(1'000'000'000 / rate);
    Encoder encoder;
    SoundTrack audio;
    auto status = audio.open(options);
    if (FAILED(status)) return status;
    if (FAILED(status = encoder.open(file, size, rate, options))) return status;
    DwmFlush();
    std::optional<HdrRecordingCapture> hdr;
    std::optional<RegionCaptureSource> sdr;
    ClipFrames frames(region, size, dpi, options.show_cursor);
    DuplicationPointer pointer;
    auto* pointer_updates = options.show_cursor ? &pointer : nullptr;
    // Desktop Duplication can bake the pointer into the pixels. GDI and the
    // HDR capture worker deliver cursor-free frames for the normal compositor.
    const auto read_sdr = [&](Image& frame, bool force) {
        if (!sdr) sdr.emplace(region, options.show_cursor ? RegionCaptureSource::Mode::Automatic : RegionCaptureSource::Mode::Gdi);
        return sdr->sample(frame, force, pointer_updates, frames.sdr_target());
    };
    const auto source = [&] {
        if (hdr) return FrameSource::Hdr;
        return sdr && sdr->last_from_gdi() ? FrameSource::Gdi : FrameSource::Duplication;
    };
    Image first;
    const auto displays = find_hdr_displays(region);
    const auto display = std::ranges::find_if(displays, [&](const auto& display) { return intersect(display.bounds, region) == region; });
    if (display != displays.end()) {
        hdr.emplace();
        if (!hdr->open(*display, region) || hdr->sample(first, 1500, changed_) != CaptureState::Changed) hdr.reset();
    }
    {
        std::lock_guard lock(mutex_);
        if (state_ == State::Cancelled) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
    }
    if ((!hdr && read_sdr(first, true) != CaptureState::Changed) || first.empty()) return E_FAIL;
    const auto started_at = recording_time();
    if (FAILED(status = audio.resume(encoder, started_at, 0))) return status;
    {
        std::lock_guard lock(mutex_);
        if (state_ == State::Cancelled) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        clock_.resume(started_at);
        state_ = State::Capturing;
    }
    if (FAILED(status = frames.send(encoder, std::move(first), source(), pointer, {}, 0))) return status;
    PostMessageW(recipient, recording_started, 0, 0);

    FrameTimer timer;
    auto next_frame = Clock::now() + interval;
    int failures = 0;
    uint64_t captured_generation = 0;
    for (;;) {
        int64_t timestamp;
        int64_t segment;
        int64_t segment_offset;
        uint64_t generation;
        State state;
        {
            std::lock_guard lock(mutex_);
            state = state_;
            timestamp = clock_.at(recording_time());
            segment = clock_.segment_start();
            segment_offset = clock_.at(segment);
            generation = generation_;
        }
        if (state == State::Cancelled) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        if (state == State::Finishing) {
            hdr.reset();
            if (FAILED(status = audio.pause(encoder, timestamp))) return status;
            return encoder.finish(timestamp);
        }
        if (state == State::Paused) {
            if (hdr) hdr->discard_pending();
            if (FAILED(status = audio.pause(encoder, timestamp))) return status;
            if (WaitForSingleObject(changed_, INFINITE) == WAIT_FAILED) return HRESULT_FROM_WIN32(GetLastError());
            next_frame = Clock::now();
            continue;
        }
        if (FAILED(status = audio.resume(encoder, segment, segment_offset))) return status;
        const auto waiting = next_frame - Clock::now();
        if (waiting > Clock::duration::zero()) {
            if (timer.wait(changed_, waiting) == WAIT_FAILED) return HRESULT_FROM_WIN32(GetLastError());
            continue;
        }
        const auto sampled_at = Clock::now();
        Image frame;
        auto captured = hdr ? hdr->sample(frame) : CaptureState::Unavailable;
        if (captured == CaptureState::Unavailable) {
            hdr.reset();
            captured = read_sdr(frame, generation != captured_generation);
        }
        next_frame = std::max(next_frame + interval, sampled_at);
        std::shared_ptr<const RecordingOverlay> overlay;
        {
            std::lock_guard lock(mutex_);
            // Do not commit a frame that raced with pause, resume or stop.
            if (generation_ != generation) continue;
            overlay = overlay_;
        }
        if (FAILED(status = audio.sample(encoder, timestamp))) return status;
        const auto interrupted = audio.interrupted();
        if (interrupted_audio() != interrupted) interrupted_audio_.store(interrupted, std::memory_order_relaxed);
        switch (captured) {
        case CaptureState::Changed:
            failures = 0;
            captured_generation = generation;
            break;
        case CaptureState::Unchanged:
            failures = 0;
            break;
        case CaptureState::Unavailable:
            if (++failures >= rate) return E_FAIL;
            break;
        }
        if (FAILED(status = frames.send(encoder, std::move(frame), source(), pointer,
                                        std::move(overlay), timestamp))) return status;
    }
}

} // namespace wsnip::win
