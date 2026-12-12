#include "win/scroll_sampler.hpp"
#include "win/desktop_duplication.hpp"

#include <dwmapi.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <utility>
#ifdef WSNIP_QA_HORIZONTAL
#include "../../tests/scroll_article_fixture.hpp"
#include <cstdio>
#include <limits>

namespace {
using namespace wsnip;
// Only the generated 288x220 keyboard test page on the isolated guest.
// Record positions and mismatch counts. No pixels or sampled colors.
void compare_synthetic_view(const Image& image, Rect selected, int prior, bool gdi, bool fresh) {
    if (image.empty() || selected.width() != 288 || selected.height() != 220 || image.height() != 220 ||
        selected.top || selected.left < 0 || selected.left > 16 || selected.right > image.width()) return;
    static const auto article = transpose(scroll_fixture::article(560, 711, 9876));
    const int first = 16 - selected.left;
    if (first + 391 + image.width() > article.width()) return;
    int best = 10000, pos = -1;
    for (int i = 0; i <= 391; ++i) {
        int count = 0;
        for (int y = 25; y < 197 && count < best; y += 26) {
            const auto* reference = article.row(y + 150) + first + i;
            for (int x = 32; x < 258; x += 7) count += reference[x] != image.row(y)[x];
        }
        if (count < best) { best = count; pos = i; }
        if (!best) break;
    }
    int n = 0, outside = 0, xmin = 288, ymin = 220, xmax = -1, ymax = -1;
    for (int y = 0; y < 220; ++y) {
        const auto* reference = article.row(y + 150) + first + pos;
        for (int x = 0; x < image.width(); ++x) if (image.row(y)[x] != reference[x]) {
            const int q = x - selected.left;
            if (q < 0 || q >= 288) { ++outside; continue; }
            ++n;
            xmin = std::min(xmin, q); xmax = std::max(xmax, q);
            ymin = std::min(ymin, y); ymax = std::max(ymax, y);
        }
    }
    if (!n && !outside && pos == prior && !fresh) return;
    int edge = -1, edge_errors = 10000;
    if (n) for (int i = 0; i <= 391; ++i) {
        int errors = 0;
        for (int y = 216; y < 220 && errors < edge_errors; ++y) {
            const auto* reference = article.row(y + 150) + first + i;
            for (int x = selected.left + 5; x < selected.right - 5; ++x) errors += reference[x] != image.row(y)[x];
        }
        if (errors < edge_errors) { edge_errors = errors; edge = i; }
    }
    std::printf("Synth %d->%d gdi%d fresh%d n%d out%d [%d,%d,%d,%d] rim%d rem%d\n",
        prior, pos, gdi, fresh, n, outside, xmin, ymin, xmax, ymax, edge, edge_errors);
}
}
#endif

namespace wsnip::win {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using FrameState = DesktopDuplication::State;
constexpr ULONGLONG edge_burst_ms = 600;
constexpr ULONGLONG edge_settle_ms = 350;
constexpr ULONGLONG edge_quiet_ms = 100;
constexpr ULONGLONG edge_recheck_ms = 150;
constexpr ULONGLONG edge_rebound_timeout_ms = 1'500;
constexpr ULONGLONG edge_export_wait_ms = 800;
constexpr int edge_wheel_units = 3 * WHEEL_DELTA / 5; // 24 points in the Mac behavior, with 40 points per detent.

// Remember the on-screen viewport when undo is pressed. Do not re-append the
// same viewport while the user decides where to scroll next.
bool same_frame(const Image& a, const Image& b) {
    return !a.empty() && a.bounds() == b.bounds() &&
        std::memcmp(a.pixels().data(), b.pixels().data(), a.pixels().size_bytes()) == 0;
}

struct VisibleBand {
    HWND root;
    Rect selection, bounds;
    ScrollAxis axis;
    bool reached{};
};

BOOL CALLBACK limit_to_visible_window(HWND window, LPARAM parameter) {
    auto& band = *reinterpret_cast<VisibleBand*>(parameter);
    if (window == band.root) { band.reached = true; return FALSE; }
    if (!IsWindowVisible(window) || IsIconic(window)) return TRUE;
    RECT area{};
    if (!GetWindowRect(window, &area)) return TRUE;
    const auto cover = intersect(band.bounds, scroll_axes(rect(area), band.axis));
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

HWND context_client(Rect region) {
    const auto center = handle_point(region, Handle::None);
    const HWND window = WindowFromPoint({center.x, center.y});
    if (!window || window == GetDesktopWindow() || window == GetShellWindow()) return nullptr;
    return window;
}

ScrollCapturePlan visible_context(HWND client, Rect region, int dpi, ScrollAxis axis) {
    if (!client || !IsWindowVisible(client)) return {region, region};
    RECT area{};
    if (!GetClientRect(client, &area)) return {region, region};
    SetLastError(ERROR_SUCCESS);
    if (!MapWindowPoints(client, HWND_DESKTOP, reinterpret_cast<POINT*>(&area), 2) && GetLastError()) return {region, region};
    const auto monitor = monitor_bounds(handle_point(region, Handle::None));
    const Rect bounds = intersect(monitor, rect(area));
    const auto plan = scroll_capture_plan(region, bounds, dpi, axis);
    const auto capture = plan.extent;
    if (capture == region) return {region, region};
    VisibleBand band{GetAncestor(client, GA_ROOT), scroll_axes(region, axis), scroll_axes(capture, axis), axis};
    if (!band.root) return {region, region};
    EnumWindows(limit_to_visible_window, reinterpret_cast<LPARAM>(&band));
    if (!band.reached) return {region, region};
    const auto visible = scroll_axes(band.bounds, axis);
    return {visible, intersect(visible, plan.alignment)};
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
        wheel_.reset();
        auto_edge_.reset();
        new_spec_ = Spec{axis, preview_cross, preview_length};
    }
    changed_.notify_one();
}

void ScrollSampler::wake_on_input() {
    // Activity is atomic. Pair the notification with the wait mutex so
    // the first gesture cannot arrive between testing and blocking.
    if (!waiting_.load()) return;
    std::lock_guard lock(mutex_);
    changed_.notify_one();
}

void ScrollSampler::observe_wheel(int delta, bool unmodified) {
    if (!delta) return;
    const auto now = GetTickCount64();
    activity_.note_wheel(now);
    if (!unmodified) { wake_on_input(); return; }
    const auto edge = delta > 0 ? ScrollEdge::Start : ScrollEdge::End;
    const int units = std::min(std::abs(delta), WHEEL_DELTA);
    std::lock_guard lock(mutex_);
    if (!wheel_ || wheel_->edge != edge || now - wheel_->last >= edge_burst_ms)
        wheel_ = WheelBurst{edge, now, now, units, wheel_.has_value()};
    else {
        wheel_->units = std::min(WHEEL_DELTA, wheel_->units + units);
        wheel_->last = now;
    }
    if (waiting_) changed_.notify_one();
}

void ScrollSampler::confirm_auto_edge(ScrollEdge edge, int position) {
    std::lock_guard lock(mutex_);
    auto_edge_ = AutoEdge{edge, position};
    if (waiting_) changed_.notify_one();
}

void ScrollSampler::undo() {
    {
        std::lock_guard lock(mutex_);
        wheel_.reset();
        auto_edge_.reset();
        undo_ = true;
    }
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

bool ScrollSampler::sampled_after(ULONGLONG wheel_time) {
    std::lock_guard lock(mutex_);
    return sampled_at_ > wheel_time && !pending_ && !new_spec_;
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
    const auto client = context_client(region);
    ScrollCapturePlan plan;
    std::optional<RegionCaptureSource> source;
    ScrollStitcher stitch(spec.axis);
    Image undo_frame;
    bool wait_for_scroll = false;
    bool preview_dirty = false;
    bool has_frame = false;
    bool awaiting_confirmation = false;
    bool was_active = false;
    bool finishing = false;
    auto step = ScrollStep::Unchanged;
    auto next_sample = Clock::now();
    auto next_preview = next_sample;
    auto changed_at = next_sample;
    int failures = 0;
    struct EdgePush {
        ScrollEdge edge;
        ULONGLONG next_check, last;
        int units;
        std::optional<int> after_movement{};
    };
    std::optional<EdgePush> push;
    std::optional<ULONGLONG> export_deadline;
    std::optional<AutoEdge> auto_request;
    const auto cancel_push = [&] {
        push.reset();
        stitch.cancel_edge_push();
    };
    const auto qualifying_push = [&] { return push && push->units >= edge_wheel_units; };
    const auto note_wheel = [&](std::optional<WheelBurst> wheel) {
        if (!wheel) return;
        if (wait_for_scroll || failures) { cancel_push(); return; }
        if (!push || push->edge != wheel->edge || wheel->restarted || wheel->first - push->last >= edge_burst_ms) {
            if (stitch.begin_edge_push(wheel->edge)) {
                push = EdgePush{wheel->edge, wheel->first + edge_settle_ms, wheel->last, wheel->units};
            } else push.reset();
        } else {
            push->units = std::min(WHEEL_DELTA, push->units + wheel->units);
            if (push->after_movement)
                *push->after_movement = std::min(WHEEL_DELTA, *push->after_movement + wheel->units);
            push->last = wheel->last;
        }
    };
    for (;;) {
        bool undo = false, resumed = false;
        std::optional<Spec> change;
        std::optional<WheelBurst> wheel;
        {
            std::unique_lock lock(mutex_);
            const auto requested = [&] { return stop_ || undo_ || new_spec_ || (finish_ && !finishing); };
            // While waiting for the very first movement, keep one idle
            // candidate in case the article finishes loading. Once scrolling
            // has started the core ignores idle frames, so avoid both the
            // window enumeration and the GPU/GDI readback until new input.
            if (has_frame && !preview_dirty && !failures && !finishing && !push && !auto_request &&
                (!wait_for_scroll || !undo_frame.empty()) && !activity_.active()) {
                const auto wake = [&] { return requested() || wheel_ || auto_edge_ || activity_.active(); };
                waiting_.store(true);
                if (stitch.needs_idle_capture()) {
                    resumed = changed_.wait_until(lock, next_sample, wake);
                } else {
                    changed_.wait(lock, wake);
                    resumed = true;
                }
                waiting_.store(false);
            } else {
                changed_.wait_until(lock, next_sample, requested);
            }
            if (stop_) return;
            finishing = finish_;
            undo = std::exchange(undo_, false);
            change = std::exchange(new_spec_, std::nullopt);
            wheel = std::exchange(wheel_, std::nullopt);
            if (auto_edge_) auto_request = std::exchange(auto_edge_, std::nullopt);
        }
        if (change) {
            spec = *change;
            stitch = ScrollStitcher(spec.axis);
            undo_frame = {};
            wait_for_scroll = false;
            has_frame = false;
            awaiting_confirmation = true;
            next_preview = Clock::now();
            step = ScrollStep::Unchanged;
        }
        const auto desired = visible_context(client, region, dpi, spec.axis);
        const bool resized = desired != plan;
        if (resized) {
            if (desired.extent != plan.extent)
                source.emplace(desired.extent, RegionCaptureSource::Mode::WithoutCursor);
            plan = desired;
            stitch.reset_context();
            preview_dirty |= has_frame;
        }
        const auto selected = region.offset(-plan.extent.left, -plan.extent.top);
        const auto alignment = plan.alignment.offset(-plan.extent.left, -plan.extent.top);
        if (undo && stitch.undo()) {
            wait_for_scroll = true;
            undo_frame = {};
            preview_dirty = true;
            step = ScrollStep::Revisited;
            next_preview = Clock::now();
        }
        if (change || resized || undo) {
            cancel_push();
            auto_request.reset();
        } else note_wheel(wheel);
        const auto before_capture = GetTickCount64();
        if (finishing && !export_deadline) export_deadline = before_capture + edge_export_wait_ms;
        if (push && (before_capture - push->last >= (qualifying_push() ? edge_rebound_timeout_ms : edge_burst_ms) ||
                     (export_deadline && before_capture >= *export_deadline))) cancel_push();
        const auto push_ready = [&] { return qualifying_push() && before_capture >= push->next_check; };
        // Finishing gives an outward gesture a bounded window to settle.
        const bool export_now = finishing && !qualifying_push();
        const bool verify_export_edge = finishing && (auto_request || push_ready());
        Image frame;
        const bool active_at_start = activity_.active();
        // DXGI may already have delivered the restored pixels while idle. Recheck once on the next gesture.
        const bool recheck = resumed || (active_at_start && !was_active && step == ScrollStep::LostOverlap);
        was_active = active_at_start;
        auto sample = !export_now || !has_frame || verify_export_edge
            ? source->sample(frame, recheck || resized || !has_frame || verify_export_edge || (wait_for_scroll && undo_frame.empty()))
            : FrameState::Unchanged;
#ifdef WSNIP_QA_HORIZONTAL
        if (sample == FrameState::Changed)
            compare_synthetic_view(frame, selected, stitch.position(), source->last_from_gdi(), false);
#endif
        if (sample == FrameState::Changed && !source->last_from_gdi() && has_frame && !wait_for_scroll &&
            (active_at_start || activity_.active() || push || verify_export_edge) &&
            stitch.needs_border_resample(frame, selected)) {
            // A capture-excluded outline can refresh in a separate composition.
            // Read once after that composition, before changing any page state.
            frame = {};
            DwmFlush();
            sample = source->sample(frame, true);
#ifdef WSNIP_QA_HORIZONTAL
            if (sample == FrameState::Changed)
                compare_synthetic_view(frame, selected, stitch.position(), source->last_from_gdi(), true);
#endif
        }
        // The wheel hook observes input before delivery. Drain again before using
        // this sample so the mark belongs to the viewport before that input.
        if (!export_now) {
            std::lock_guard lock(mutex_);
            if (!new_spec_ && !undo_) note_wheel(std::exchange(wheel_, std::nullopt));
        }
        const auto previously_reached = stitch.reached_edge();
        const auto previous_size = stitch.output_size();
        const int previous_position = stitch.position();
        if (sample == FrameState::Changed) {
            // Input can arrive while the desktop texture is being read back.
            const bool active = active_at_start || activity_.active() || push.has_value() || verify_export_edge;
            if (wait_for_scroll && (active || undo_frame.empty())) {
                auto view = frame.crop(selected);
                if (undo_frame.empty()) undo_frame = std::move(view);
                else if (!same_frame(view, undo_frame)) {
                    wait_for_scroll = false;
                    undo_frame = {};
                }
            }
            const auto observed = wait_for_scroll ? std::nullopt : stitch.observe_capture(std::move(frame), selected, active, alignment);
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
        // A long gesture can reach the page edge, then keep pushing against it.
        // Count only new input after the last confirmed move. A rebound must
        // preserve the original capture instead of marking the overshoot.
        if (push && stitch.position() != previous_position) {
            if ((push->edge == ScrollEdge::End) == (stitch.position() > previous_position))
                push->after_movement = 0;
            else push->after_movement.reset();
        }
        if (push && !stitch.edge_push_pending() && !(push->after_movement && stitch.edge_mark(push->edge))) push.reset();
        if (!failures && (!export_now || verify_export_edge)) {
            if (auto_request && stitch.position() == auto_request->position) {
                if (const auto mark = stitch.edge_mark(auto_request->edge)) stitch.confirm_edge(*mark);
            }
            if (push_ready()) {
                const auto now = GetTickCount64();
                if (push->after_movement.value_or(0) >= edge_wheel_units && now - push->last >= edge_quiet_ms &&
                    stitch.edge_mark(push->edge) && stitch.begin_edge_push(push->edge))
                    push->after_movement.reset();
                const auto check = stitch.check_edge_push();
                const bool continue_burst = check == ScrollStitcher::EdgeCheck::Stale && push->after_movement &&
                    now - push->last < edge_burst_ms && stitch.edge_mark(push->edge);
                if (check == ScrollStitcher::EdgeCheck::Waiting || continue_burst)
                    push->next_check = now + edge_recheck_ms;
                else push.reset();
            }
            auto_request.reset();
        }
        preview_dirty |= stitch.reached_edge() != previously_reached || previous_size != stitch.output_size();
        if (finishing && !qualifying_push()) {
            ScrollUpdate result;
            result.finished = true;
            result.export_image = stitch.finish();
            publish(recipient, std::move(result));
            return;
        }
        const auto now = Clock::now();
        if (preview_dirty && now >= next_preview) {
            ScrollUpdate update;
            update.step = step;
            update.position = stitch.position();
            update.viewport_length = stitch.viewport_length();
            update.content_length = stitch.content_length();
            update.reached_edge = stitch.reached_edge();
            update.preview = stitch.preview(spec.cross, spec.length);
            update.can_undo = stitch.can_undo();
            update.capture_failed = failures >= 3;
            publish(recipient, std::move(update));
            next_preview = now + 80ms;
            preview_dirty = false;
        }
        // A frame already being captured when the wheel was sent is stale.
        // Wait for any changed preview to reach the UI before acknowledging it.
        if (has_frame && !preview_dirty && !failures) {
            std::lock_guard lock(mutex_);
            sampled_at_ = before_capture;
        }
        // Input can precede the application's first repaint. Sample again
        // promptly after waking, even if the first read was unchanged.
        if (resumed) changed_at = now;
        const bool idle_start = has_frame && stitch.needs_idle_capture() && !push && !auto_request &&
                                !finishing && !failures && !activity_.active();
        const auto interval = now - changed_at < 650ms ? 32ms : (idle_start ? 160ms : 65ms);
        next_sample = now + interval;
    }
}

} // namespace wsnip::win
