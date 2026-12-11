#include "win/scroll_sampler.hpp"
#include "win/desktop_duplication.hpp"

#include <cstdio>
#include <dwmapi.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace wsnip::win {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using FrameState = DesktopDuplication::State;
constexpr ULONGLONG edge_settle_ms = 350;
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
    const auto known_affinity = process == GetCurrentProcessId() && GetWindowDisplayAffinity(window, &affinity);
    if (!known_affinity || affinity != WDA_EXCLUDEFROMCAPTURE) {
        wchar_t kind[96]{};
        GetClassNameW(window, kind, static_cast<int>(std::size(kind)));
        static thread_local int reports = 0;
        if (reports++ < 8) std::fprintf(stderr, "Scroll context clipped by class=%ls affinity_ok=%d affinity=%lu overlap_h=%d\n",
                                        kind, known_affinity, affinity, cover.height());
    }
    if ((known_affinity && affinity == WDA_EXCLUDEFROMCAPTURE) ||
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
        wheel_.reset();
        auto_edge_.reset();
        new_spec_ = Spec{axis, preview_cross, preview_length};
    }
    changed_.notify_one();
}

void ScrollSampler::observe_wheel(int delta, bool vertical) {
    if (!delta) return;
    const auto now = GetTickCount64();
    activity_.note_wheel(now);
    if (!vertical) return;
    const auto edge = delta > 0 ? ScrollEdge::Start : ScrollEdge::End;
    const int units = std::min(std::abs(delta), WHEEL_DELTA);
    std::lock_guard lock(mutex_);
    if (!wheel_ || wheel_->edge != edge || now - wheel_->last >= edge_settle_ms)
        wheel_ = WheelBurst{edge, now, now, units, wheel_.has_value()};
    else {
        wheel_->units = std::min(WHEEL_DELTA, wheel_->units + units);
        wheel_->last = now;
    }
}

void ScrollSampler::confirm_auto_edge(ScrollEdge edge, int position) {
    std::lock_guard lock(mutex_);
    auto_edge_ = AutoEdge{edge, position};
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
    std::fprintf(stderr, "Scroll context selected=%dx%d dpi=%d client=%d\n", region.width(), region.height(), dpi, client != nullptr);
    const bool gdi_only = GetEnvironmentVariableW(L"WSNIP_TEST_SCROLL_GDI", nullptr, 0) != 0;
    std::optional<ScreenGrabber> reference;
    int traced_frames = 0;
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
    struct EdgePush { ScrollStitcher::EdgeMark mark; ULONGLONG since, last; int units; };
    std::optional<EdgePush> push;
    std::optional<AutoEdge> auto_request;
    const auto note_wheel = [&](std::optional<WheelBurst> wheel) {
        if (!wheel) return;
        const auto mark = stitch.edge_mark(wheel->edge);
        if (!mark || wait_for_scroll || failures) { push.reset(); return; }
        if (!push || push->mark != *mark || wheel->restarted || wheel->first - push->last >= edge_settle_ms) {
            push = EdgePush{*mark, wheel->first, wheel->last, wheel->units};
        } else {
            push->units = std::min(WHEEL_DELTA, push->units + wheel->units);
            push->last = wheel->last;
        }
    };
    for (;;) {
        bool undo = false, export_now = false;
        std::optional<Spec> change;
        std::optional<WheelBurst> wheel;
        {
            std::unique_lock lock(mutex_);
            changed_.wait_until(lock, next_sample, [&] { return stop_ || finish_ || undo_ || new_spec_; });
            if (stop_) return;
            export_now = finish_;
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
        const auto desired = spec.axis == ScrollAxis::Vertical ? visible_context(client, region, dpi) : region;
        const bool resized = desired != capture;
        if (resized) {
            std::fprintf(stderr, "Sampling band=%dx%d above=%d below=%d\n", desired.width(), desired.height(),
                         region.top - desired.top, desired.bottom - region.bottom);
            capture = desired;
            source.emplace(capture, gdi_only ? RegionCaptureSource::Mode::Gdi : RegionCaptureSource::Mode::WithoutCursor);
            if (!gdi_only) reference.emplace(capture);
            stitch.reset_context();
            preview_dirty |= has_frame;
        }
        const auto selected = region.offset(-capture.left, -capture.top);
        if (undo && stitch.undo()) {
            wait_for_scroll = true;
            undo_frame = {};
            preview_dirty = true;
            step = ScrollStep::Revisited;
            next_preview = Clock::now();
        }
        if (change || resized || undo) {
            push.reset();
            auto_request.reset();
        } else note_wheel(wheel);
        const auto push_ready = [&] {
            return push && push->units >= edge_wheel_units && GetTickCount64() - push->since >= edge_settle_ms;
        };
        const bool verify_export_edge = export_now && (push_ready() || auto_request);
        Image frame;
        const bool active_at_start = activity_.active();
        // DXGI may already have delivered the restored pixels while idle. Recheck once on the next gesture.
        const bool recheck = active_at_start && !was_active && step == ScrollStep::LostOverlap;
        was_active = active_at_start;
        const auto sample = !export_now || !has_frame || verify_export_edge
            ? source->sample(frame, recheck || resized || !has_frame || verify_export_edge || (wait_for_scroll && undo_frame.empty()))
            : FrameState::Unchanged;
        // The wheel hook observes input before delivery. Drain again before using
        // this sample so the mark belongs to the viewport before that input.
        if (!export_now) {
            std::lock_guard lock(mutex_);
            if (!new_spec_ && !undo_) note_wheel(std::exchange(wheel_, std::nullopt));
        }
        const auto previously_reached = stitch.reached_edge();
        if (sample == FrameState::Changed) {
            // Report only aggregate differences against the synthetic test page.
            if (reference && !source->last_from_gdi() && traced_frames < 14 && reference->sample()) {
                ++traced_frames;
                const auto gdi_frame = reference->image();
                int differing = 0, first_row = frame.height(), last_row = -1, first_col = frame.width(), last_col = -1;
                for (int y = 0; y < frame.height(); ++y) {
                    for (int x = 0; x < frame.width(); ++x) {
                        if (frame.row(y)[x] == gdi_frame.row(y)[x]) continue;
                        ++differing;
                        first_row = std::min(first_row, y);
                        last_row = y;
                        first_col = std::min(first_col, x);
                        last_col = std::max(last_col, x);
                    }
                }
                std::fprintf(stderr, "Scroll DXGI vs GDI: active=%d differing=%d x=%d..%d y=%d..%d\n",
                             active_at_start, differing, first_col, last_col, first_row, last_row);
            }
            // Input can arrive while the desktop texture is being read back.
            const bool active = active_at_start || activity_.active() || verify_export_edge;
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
                    std::fprintf(stderr, "Scroll step=%d active=%d source=%s position=%d length=%d\n", static_cast<int>(sampled),
                                 active, source->last_from_gdi() ? "GDI" : "DXGI", stitch.position(), stitch.content_length());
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
        if (push && stitch.edge_mark(push->mark.edge) != push->mark) push.reset();
        if (!failures && (spec.axis == ScrollAxis::Vertical) && (!export_now || verify_export_edge)) {
            if (auto_request && stitch.position() == auto_request->position) {
                if (const auto mark = stitch.edge_mark(auto_request->edge)) stitch.confirm_edge(*mark);
            }
            if (push_ready()) {
                stitch.confirm_edge(push->mark);
                push.reset();
            }
            auto_request.reset();
        }
        preview_dirty |= stitch.reached_edge() != previously_reached;
        if (export_now) {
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
            update.content_length = stitch.content_length();
            update.reached_edge = stitch.reached_edge();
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
