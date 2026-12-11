#include "win/scroll_sampler.hpp"
#include "win/desktop_duplication.hpp"

#include <dwmapi.h>

#include <chrono>
#include <cstring>
#include <utility>

namespace wsnip::win {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using FrameState = DesktopDuplication::State;

// Remember the on-screen viewport when undo is pressed. Do not re-append the
// same viewport while the user decides where to scroll next.
bool same_frame(const Image& a, const Image& b) {
    return !a.empty() && a.bounds() == b.bounds() &&
        std::memcmp(a.pixels().data(), b.pixels().data(), a.pixels().size_bytes()) == 0;
}

struct VisibleBand {
    HWND root;
    Rect selection, bounds;
    bool reached{};
};

BOOL CALLBACK limit_to_visible_window(HWND window, LPARAM parameter) {
    auto& band = *reinterpret_cast<VisibleBand*>(parameter);
    if (window == band.root) { band.reached = true; return FALSE; }
    if (!IsWindowVisible(window) || IsIconic(window)) return TRUE;
    RECT area{};
    if (!GetWindowRect(window, &area)) return TRUE;
    const auto cover = intersect(band.bounds, rect(area));
    if (cover.empty()) return TRUE;
    DWORD process{}, affinity{}, cloaked{};
    GetWindowThreadProcessId(window, &process);
    if ((process == GetCurrentProcessId() && GetWindowDisplayAffinity(window, &affinity) && affinity == WDA_EXCLUDEFROMCAPTURE) ||
        (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)) return TRUE;
    if (cover.bottom <= band.selection.top) band.bounds.top = cover.bottom;
    else if (cover.top >= band.selection.bottom) band.bounds.bottom = cover.top;
    else { band.bounds = band.selection; return FALSE; }
    return TRUE;
}

HWND context_client(Rect region, int dpi) {
    if (dpi <= 0 || region.height() * 96ll >= 400ll * dpi) return nullptr;
    const auto center = handle_point(region, Handle::None);
    const HWND window = WindowFromPoint({center.x, center.y});
    if (!window || window == GetDesktopWindow() || window == GetShellWindow()) return nullptr;
    return window;
}

Rect visible_context(HWND client, Rect region, int dpi) {
    if (!client || !IsWindowVisible(client)) return region;
    RECT area{};
    if (!GetClientRect(client, &area)) return region;
    SetLastError(ERROR_SUCCESS);
    if (!MapWindowPoints(client, HWND_DESKTOP, reinterpret_cast<POINT*>(&area), 2) && GetLastError()) return region;
    const auto monitor = monitor_bounds(handle_point(region, Handle::None));
    const Rect bounds = intersect(monitor, rect(area));
    VisibleBand band{GetAncestor(client, GA_ROOT), region, scroll_context_capture(region, bounds, dpi)};
    if (band.bounds == region || !band.root) return region;
    EnumWindows(limit_to_visible_window, reinterpret_cast<LPARAM>(&band));
    return band.reached ? band.bounds : region;
}
} // namespace

ScrollSampler::~ScrollSampler() { stop(); }

void ScrollSampler::start(HWND recipient, HWND source, Rect region, int preview_cross, int preview_length) {
    activity_.start(recipient, source);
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
    activity_.reset();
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
    activity_.stop();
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
    const int dpi = capture_dpi(region);
    const auto client = context_client(region, dpi);
    Rect capture;
    std::optional<RegionCaptureSource> source;
    ScrollStitcher stitch(spec.axis);
    Image undo_frame;
    bool wait_for_scroll = false;
    bool preview_dirty = false;
    bool has_frame = false;
    bool awaiting_confirmation = false;
    bool was_active = false;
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
        const auto desired = spec.axis == ScrollAxis::Vertical ? visible_context(client, region, dpi) : region;
        const bool resized = desired != capture;
        if (resized) {
            capture = desired;
            source.emplace(capture, RegionCaptureSource::Mode::WithoutCursor);
        }
        const auto selected = region.offset(-capture.left, -capture.top);
        if (export_now) {
            ScrollUpdate result;
            result.finished = true;
            Image frame;
            if (!has_frame && source->sample(frame, true) == FrameState::Changed) stitch.ingest_capture(std::move(frame), selected);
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
        Image frame;
        const bool active_at_start = activity_.active();
        // DXGI may already have delivered the restored pixels while idle. Recheck once on the next gesture.
        const bool recheck = active_at_start && !was_active && step == ScrollStep::LostOverlap;
        was_active = active_at_start;
        const auto sample = source->sample(frame, recheck || resized || !has_frame || (wait_for_scroll && undo_frame.empty()));
        if (sample == FrameState::Changed) {
            // Input can arrive while the desktop texture is being read back.
            const bool active = active_at_start || activity_.active();
            if (wait_for_scroll && (active || undo_frame.empty())) {
                auto view = frame.crop(selected);
                if (undo_frame.empty()) undo_frame = std::move(view);
                else if (!same_frame(view, undo_frame)) {
                    wait_for_scroll = false;
                    undo_frame = {};
                }
            }
            const auto observed = wait_for_scroll ? std::nullopt : stitch.observe_capture(std::move(frame), selected, active);
            if (observed) {
                auto sampled = *observed;
                // Some context matches report a stationary, verified viewport after an ambiguous frame.
                if (sampled == ScrollStep::Unchanged && step == ScrollStep::LostOverlap) sampled = ScrollStep::Revisited;
                if (sampled != ScrollStep::Unchanged) {
                    if (sampled == ScrollStep::Started) has_frame = true;
                    if (sampled != step || sampled == ScrollStep::Extended || sampled == ScrollStep::Revisited || awaiting_confirmation) {
                        step = sampled;
                        preview_dirty = true;
                        changed_at = Clock::now();
                    }
                }
                awaiting_confirmation = false;
            }
            if (failures >= 3) preview_dirty = true; // Screen readable again, even if alignment is still unknown.
            failures = 0;
        } else if (sample == FrameState::Unavailable) {
            if (failures < 3 && ++failures == 3) preview_dirty = true;
        }
        const auto now = Clock::now();
        if (preview_dirty && now >= next_preview) {
            ScrollUpdate update;
            update.step = step;
            update.position = stitch.position();
            update.preview = stitch.preview(spec.cross, spec.length);
            update.can_undo = stitch.can_undo();
            update.capture_failed = failures >= 3;
            publish(recipient, std::move(update));
            next_preview = now + 80ms;
            preview_dirty = false;
        }
        const auto interval = now - changed_at < 650ms ? 32ms : 65ms;
        next_sample = now + interval;
    }
}

} // namespace wsnip::win
