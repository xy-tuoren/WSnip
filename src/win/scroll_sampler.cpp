#include "win/scroll_sampler.hpp"
#include "win/scroll_export.hpp"
#include "win/desktop_duplication.hpp"

#include <dwmapi.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <utility>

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
    changed_.notify_one();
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
    std::optional<ULONGLONG> pending_repaint;
    std::optional<ULONGLONG> manual_refresh_until;
    ULONGLONG verify_pause_until{};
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
        bool visual{};
    };
    std::optional<EdgePush> push;
    std::optional<ULONGLONG> export_deadline;
    std::optional<AutoEdge> auto_request;
    const auto cancel_push = [&] {
        push.reset();
        stitch.cancel_edge_push();
    };
    const auto qualifying_push = [&] { return push && (push->visual || push->units >= edge_wheel_units); };
    const auto note_wheel = [&](std::optional<WheelBurst> wheel) {
        if (!wheel) return;
        // A capture warning does not invalidate the last aligned viewport.
        // Keep its mark across failed reads. Confirmation below still needs
        // a successful forced read and the original export deadline applies.
        manual_refresh_until = wheel->last + edge_settle_ms;
        if (wait_for_scroll) { cancel_push(); return; }
        if (!push || push->visual || push->edge != wheel->edge || wheel->restarted || wheel->first - push->last >= edge_burst_ms) {
            if (stitch.begin_edge_push(wheel->edge)) {
                push = EdgePush{wheel->edge, wheel->last + edge_settle_ms, wheel->last, wheel->units};
            } else push.reset();
        } else {
            // Inertial ticks can precede the actual push by almost a whole
            // burst. Allow the target to start repainting from the moment
            // the gesture qualifies, including after a confirmed move.
            const auto accumulate = [&](int& units) {
                const bool crossed = units < edge_wheel_units && units + wheel->units >= edge_wheel_units;
                units = std::min(WHEEL_DELTA, units + wheel->units);
                if (crossed) push->next_check = wheel->last + edge_settle_ms;
            };
            accumulate(push->units);
            if (push->after_movement) {
                accumulate(*push->after_movement);
                // The previous mark may belong to the start of a long scroll,
                // or already be stale. Save the new edge BEFORE the first
                // stretched frame can overwrite the movement counter. Keep
                // the original mark for ticks within a single inertial push.
                const bool still = Clock::now() - changed_at >= std::chrono::milliseconds(edge_quiet_ms);
                if (*push->after_movement >= edge_wheel_units && (!stitch.edge_push_pending() || still) &&
                    stitch.edge_mark(push->edge) && stitch.renew_edge_push(push->edge)) {
                    push->after_movement.reset();
                    push->next_check = wheel->last + edge_settle_ms;
                }
            }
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
            if (has_frame && !preview_dirty && !failures && !finishing && !push && !auto_request && !pending_repaint &&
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
                // A new detent may arrive during the normal 32/65 ms delay.
                // Coalesce high-rate input while the first repaint is due.
                changed_.wait_until(lock, next_sample, [&] {
                    return requested() || (wheel_ && !manual_refresh_until && !pending_repaint);
                });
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
            pending_repaint.reset();
            manual_refresh_until.reset();
            verify_pause_until = 0;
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
        const auto retry = std::exchange(pending_repaint, std::nullopt);
        const bool recheck = resumed || retry || (active_at_start && !was_active && step == ScrollStep::LostOverlap);
        was_active = active_at_start;
        const bool force = recheck || resized || !has_frame || verify_export_edge || (failures && qualifying_push()) ||
                           (wait_for_scroll && undo_frame.empty());
        FrameReadback request;
        if (!force && !wait_for_scroll && !failures && !push && !auto_request && !awaiting_confirmation) {
            const auto reference = stitch.capture_reference(selected);
            request.previous = reference.image;
            request.transposed = reference.transposed;
        }
        auto sample = !export_now || !has_frame || verify_export_edge || retry
            ? source->sample(frame, force, nullptr, request)
            : FrameState::Unchanged;
#ifdef WSNIP_TEST_SCROLL_SAMPLES
        if (interrupt_scroll_samples) sample = FrameState::Unavailable;
#endif
        // The wheel hook runs before the target repaints. A gesture
        // delivered during readback must protect this image, not the
        // next one. A DWM resample below can also span another gesture.
        const auto drain_wheel = [&] {
            if (export_now) return;
            std::lock_guard lock(mutex_);
            if (!new_spec_ && !undo_) note_wheel(std::exchange(wheel_, std::nullopt));
        };
        drain_wheel();
        const bool active = active_at_start || activity_.active() || push || verify_export_edge || retry;
        if (manual_refresh_until && before_capture >= *manual_refresh_until) manual_refresh_until.reset();
        // After undo the screen is still showing the discarded viewport.
        // Compare against that image until the target actually scrolls, so
        // an unchanged read cannot consume the first refresh of the gesture.
        const auto needs_resample = [&] {
            if (!wait_for_scroll) return stitch.needs_border_resample(frame, selected, manual_refresh_until.has_value());
            return manual_refresh_until && !undo_frame.empty() && selected == frame.bounds() && !same_frame(frame, undo_frame);
        };
        if (sample == FrameState::Changed && has_frame && active && needs_resample()) {
            // Both DXGI and a GDI fallback can see the outline and
            // the article in different compositions. A forced read
            // can also switch backends while a repaint is pending.
            const bool verify_gap = manual_refresh_until && step == ScrollStep::LostOverlap &&
                                    !stitch.edge_push_pending() && !finishing && !retry;
            frame = {};
            if (manual_refresh_until) verify_pause_until = GetTickCount64() + edge_quiet_ms;
            manual_refresh_until.reset();
            DwmFlush();
            sample = source->sample(frame, true);
            drain_wheel();
            // While recording a detached fragment there is no aligned
            // viewport to detect a torn frame. Two consecutive reads can
            // share the same unfinished paint. Force one more read, unless
            // a newer wheel event has already started another movement.
            if (verify_gap && !manual_refresh_until && sample == FrameState::Changed) {
                pending_repaint = GetTickCount64() + edge_quiet_ms;
                next_sample = Clock::now() + 4ms;
                continue;
            }
            if (sample == FrameState::Changed && stitch.mixed_scroll_positions(frame, selected)) {
                // A partial refresh cannot confirm a stationary page.
                // A slow compositor can hold it across several checks.
                // Keep an outward push within its original rebound and
                // export deadlines. A plain resample still gets one retry.
                const auto now = GetTickCount64();
                const auto until = retry.value_or(now + edge_recheck_ms);
                const bool rebound = qualifying_push() && now - push->last < edge_rebound_timeout_ms;
                const bool waiting_for_edge = (rebound || (auto_request && now < until)) &&
                    (!export_deadline || now < *export_deadline);
                if ((!retry && !finishing) || waiting_for_edge) {
                    pending_repaint = until;
                    next_sample = Clock::now() + (now < until ? 16ms : 32ms);
                    continue;
                }
                sample = FrameState::Unchanged;
                cancel_push();
                auto_request.reset();
            }
        }
        const auto previously_reached = stitch.reached_edge();
        const auto previous_size = stitch.output_size();
        const auto previous_fragments = stitch.fragment_revision();
        const int previous_position = stitch.position();
        const bool was_lost = step == ScrollStep::LostOverlap;
        if (sample == FrameState::Changed && active && !wait_for_scroll && stitch.uncertain_edge_frame(frame, selected)) {
            // A partly drawn view can invalidate the mark before the
            // article has even started to return. A real sticky panel
            // must still be admitted after one short confirmation window.
            const auto now = GetTickCount64();
            const auto until = retry.value_or(now + edge_quiet_ms);
            if (now < until && (!export_deadline || now < *export_deadline)) {
                pending_repaint = until;
                next_sample = Clock::now() + 16ms;
                continue;
            }
        }
#ifdef WSNIP_TEST_SCROLL_SAMPLES
        const auto pending_before = stitch.edge_push_pending();
        const int wheel_units = push ? push->units : 0;
#endif
        if (sample == FrameState::Changed) {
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
        // A keyboard or drag can make the control stretch and return
        // without any wheel events. Only a stationary terminal scrollbar
        // can start this check. Actual wheel gestures always take priority.
        const auto now_input = GetTickCount64();
        if (activity_.wheel_or_auto(now_input, edge_burst_ms)) {
            if (push && push->visual) cancel_push();
        } else if (!push && !auto_request && !failures && !wait_for_scroll && step == ScrollStep::Revisited &&
                   stitch.position() != previous_position) {
            if (const auto edge = stitch.begin_visual_rebound())
                push = EdgePush{*edge, now_input + edge_settle_ms, now_input, 0, {}, true};
        }
        // A long gesture can reach the page edge, then keep pushing against it.
        // Count only new input after the last confirmed move. A rebound must
        // preserve the original capture instead of marking the overshoot.
        if (push && !push->visual && stitch.position() != previous_position) {
            if ((push->edge == ScrollEdge::End) == (stitch.position() > previous_position))
                push->after_movement = 0;
            else push->after_movement.reset();
        }
        if (push && !stitch.edge_push_pending() && !(push->after_movement && stitch.edge_mark(push->edge))) push.reset();
        if (!failures && step == ScrollStep::LostOverlap && qualifying_push() && stitch.edge_push_pending()) {
            // One mixed or blank read must not end the gesture at the
            // stretched position. Wait only for a short forced reread,
            // within the original export and wheel deadlines.
            const auto now = GetTickCount64();
            const auto until = was_lost && retry ? *retry : now + edge_recheck_ms;
            if (now < until && (!export_deadline || now < *export_deadline)) {
                pending_repaint = until;
                next_sample = Clock::now() + 16ms;
                continue;
            }
            cancel_push();
        }
        if (!failures && (!export_now || verify_export_edge)) {
            if (auto_request && stitch.position() == auto_request->position) {
                if (const auto mark = stitch.edge_mark(auto_request->edge)) stitch.confirm_edge(*mark);
            }
            // A split repaint can consume most of the export window. Count
            // the actual return frame now, instead of waiting for a timer
            // to start the two checks after the viewport is already back.
            const bool returned = finishing && qualifying_push() && stitch.edge_return_pending();
            if (push_ready() || returned) {
                const auto now = GetTickCount64();
                if (push->after_movement.value_or(0) >= edge_wheel_units && now - push->last >= edge_quiet_ms &&
                    stitch.edge_mark(push->edge) && stitch.renew_edge_push(push->edge))
                    push->after_movement.reset();
                const auto check = stitch.check_edge_push();
                const bool continue_burst = check == ScrollStitcher::EdgeCheck::Stale && push->after_movement &&
                    now - push->last < edge_burst_ms && stitch.edge_mark(push->edge);
                if (check == ScrollStitcher::EdgeCheck::Waiting || continue_burst) {
                    auto delay = edge_recheck_ms;
                    if (returned && export_deadline && *export_deadline > now) {
                        // Leave time for a separate forced read and its DWM
                        // resample. Never extend the original export deadline.
                        delay = std::clamp<ULONGLONG>((*export_deadline - now) / 2, 32, edge_recheck_ms);
                    }
                    push->next_check = now + delay;
                } else push.reset();
            }
            auto_request.reset();
        }
        preview_dirty |= stitch.reached_edge() != previously_reached || previous_size != stitch.output_size() ||
                         previous_fragments != stitch.fragment_revision();
#ifdef WSNIP_TEST_SCROLL_SAMPLES
        if (observe_scroll_sample && (sample != FrameState::Unchanged || wheel || finishing ||
                                     pending_before != stitch.edge_push_pending()))
            observe_scroll_sample({before_capture, step, stitch.position(), stitch.content_length(), wheel_units,
                                   pending_before, stitch.edge_push_pending(), stitch.edge_return_pending(),
                                   finishing, sample == FrameState::Unavailable});
#endif
        if (finishing && !qualifying_push()) {
            ScrollUpdate result;
            result.finished = true;
            source.reset();
            frame = {};
            undo_frame = {};
            result.export_image = export_scroll(stitch);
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
        // Two unsettled steps can display the same pause message. A read
        // of the old viewport or a partial first repaint cannot confirm
        // the new wheel input. Aligned previews are acknowledged at once.
        const bool confirming_pause = step == ScrollStep::LostOverlap &&
                                      (manual_refresh_until || before_capture < verify_pause_until);
        if (has_frame && !preview_dirty && !failures && !confirming_pause) {
            std::lock_guard lock(mutex_);
            sampled_at_ = before_capture;
        }
        // Input can precede the application's first repaint. Sample again
        // promptly after waking, even if the first read was unchanged.
        if (resumed) changed_at = now;
        const bool idle_start = has_frame && stitch.needs_idle_capture() && !push && !auto_request &&
                                !finishing && !failures && !activity_.active();
        const auto interval = (manual_refresh_until || confirming_pause) ? 12ms :
            (now - changed_at < 650ms ? 32ms : (idle_start ? 160ms : 65ms));
        next_sample = now + interval;
    }
}

} // namespace wsnip::win
