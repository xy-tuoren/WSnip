#include "win/scroll_sampler.hpp"
#include "win/screen.hpp"

#include <dwmapi.h>

#include <chrono>
#include <cstring>
#include <utility>

namespace wsnip::win {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

// Remember the on-screen viewport when undo is pressed. Do not re-append the
// same viewport while the user decides where to scroll next.
bool same_frame(const Image& a, const Image& b) {
    return !a.empty() && a.bounds() == b.bounds() &&
        std::memcmp(a.pixels().data(), b.pixels().data(), a.pixels().size_bytes()) == 0;
}
} // namespace

ScrollSampler::~ScrollSampler() { stop(); }

void ScrollSampler::start(HWND recipient, Rect region, int preview_cross, int preview_length) {
    thread_ = std::thread([=, this] {
        try { run(recipient, region, {ScrollAxis::Vertical, preview_cross, preview_length}); }
        catch (...) {
            ScrollUpdate failure;
            failure.capture_failed = failure.finished = true;
            publish(recipient, std::move(failure));
        }
    });
}

void ScrollSampler::change_axis(ScrollAxis axis, int preview_cross, int preview_length) {
    {
        std::lock_guard lock(mutex_);
        pending_.reset();
        new_spec_ = Spec{axis, preview_cross, preview_length};
    }
    changed_.notify_one();
}

void ScrollSampler::undo() {
    { std::lock_guard lock(mutex_); undo_ = true; }
    changed_.notify_one();
}

void ScrollSampler::finish() {
    { std::lock_guard lock(mutex_); finish_ = true; }
    changed_.notify_one();
}

void ScrollSampler::stop() {
    { std::lock_guard lock(mutex_); stop_ = true; }
    changed_.notify_one();
    if (thread_.joinable()) thread_.join();
}

std::optional<ScrollUpdate> ScrollSampler::take() {
    std::lock_guard lock(mutex_);
    return std::exchange(pending_, std::nullopt);
}

void ScrollSampler::publish(HWND recipient, ScrollUpdate update) {
    std::lock_guard lock(mutex_);
    if (stop_ || (new_spec_ && !update.finished)) return;
    const bool notify = !pending_;
    pending_ = std::move(update);
    if (notify) PostMessageW(recipient, scroll_sample_ready, 0, 0);
}

void ScrollSampler::run(HWND recipient, Rect region, Spec spec) {
    // The selection window has been destroyed on the UI thread. Wait for the
    // composition presenting that change before taking the first live frame.
    DwmFlush();
    ScreenGrabber grabber(region);
    if (!grabber.ready()) {
        ScrollUpdate failure;
        failure.capture_failed = failure.finished = true;
        publish(recipient, std::move(failure));
        return;
    }
    ScrollStitcher stitch(spec.axis);
    Image undo_frame;
    bool wait_for_scroll = false;
    bool preview_dirty = false;
    bool has_frame = false;
    bool awaiting_confirmation = false;
    auto step = ScrollStep::Unchanged;
    auto next_sample = Clock::now();
    auto next_preview = next_sample;
    auto changed_at = next_sample;
    int failures = 0;
    for (;;) {
        bool undo = false, export_now = false;
        std::optional<Spec> change;
        {
            std::unique_lock lock(mutex_);
            changed_.wait_until(lock, next_sample, [&] { return stop_ || finish_ || undo_ || new_spec_; });
            if (stop_) return;
            export_now = finish_;
            undo = std::exchange(undo_, false);
            change = std::exchange(new_spec_, std::nullopt);
        }
        if (change) {
            spec = *change;
            stitch = ScrollStitcher(spec.axis);
            undo_frame = {};
            wait_for_scroll = false;
            has_frame = false;
            awaiting_confirmation = true;
            next_preview = Clock::now();
        }
        if (export_now) {
            ScrollUpdate result;
            result.finished = true;
            if (!has_frame && grabber.sample()) stitch.ingest(grabber.image());
            result.export_image = stitch.finish();
            publish(recipient, std::move(result));
            return;
        }
        if (undo && stitch.undo()) {
            wait_for_scroll = true;
            undo_frame = {};
            preview_dirty = true;
            step = ScrollStep::Revisited;
            next_preview = Clock::now();
        }
        bool frame_missing = false;
        if (grabber.sample()) {
            auto frame = grabber.image();
            if (wait_for_scroll) {
                if (undo_frame.empty()) undo_frame = std::move(frame);
                else if (!same_frame(frame, undo_frame)) {
                    wait_for_scroll = false;
                    undo_frame = {};
                }
            }
            if (!wait_for_scroll) {
                const auto sampled = stitch.ingest(std::move(frame));
                if (sampled != ScrollStep::Unchanged) {
                    if (sampled == ScrollStep::Started) has_frame = true;
                    if (sampled != step || sampled == ScrollStep::Extended || sampled == ScrollStep::Revisited || awaiting_confirmation) {
                        step = sampled;
                        preview_dirty = true;
                        changed_at = Clock::now();
                    }
                }
                if (failures >= 3) {
                    if (sampled == ScrollStep::Unchanged) step = ScrollStep::Revisited;
                    preview_dirty = true;
                }
                awaiting_confirmation = false;
            }
            failures = 0;
        } else {
            failures = std::min(failures + 1, 3);
            frame_missing = failures >= 3;
            if (frame_missing && (step != ScrollStep::LostOverlap || awaiting_confirmation)) {
                step = ScrollStep::LostOverlap;
                preview_dirty = true;
            }
        }
        const auto now = Clock::now();
        if (preview_dirty && now >= next_preview) {
            ScrollUpdate update;
            update.step = step;
            update.preview = stitch.preview(spec.cross, spec.length);
            update.can_undo = stitch.can_undo();
            update.capture_failed = frame_missing;
            publish(recipient, std::move(update));
            next_preview = now + 80ms;
            preview_dirty = false;
        }
        const auto interval = now - changed_at < 650ms ? 32ms : 65ms;
        next_sample = now + interval;
    }
}

} // namespace wsnip::win
