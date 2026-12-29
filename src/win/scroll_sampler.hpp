#pragma once

#include "core/scroll_stitcher.hpp"
#include "win/scroll_input_activity.hpp"

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace wsnip::win {

inline constexpr UINT scroll_sample_ready = WM_APP + 21;

#ifdef WSNIP_TEST_SCROLL_SAMPLES
// Simulates a temporary readback outage in the foreground fixture only.
inline std::atomic<bool> interrupt_scroll_samples{};
// The synthetic foreground fixture reports a short state history only on failure.
struct ScrollSampleEvent {
    ULONGLONG time;
    ScrollStep step;
    int position, length, units;
    bool pending_before, pending_after, returning, finishing, unavailable;
};
inline void (*observe_scroll_sample)(ScrollSampleEvent){};
#endif

struct ScrollUpdate {
    ScrollStep step{ScrollStep::Unchanged};
    ScrollPreview preview;
    int position{}; // Last aligned source viewport, even when the preview thumbnail is hidden.
    int viewport_length{};
    int content_length{}; // Appended length before adding any rows at the page ends.
    std::optional<ScrollEdge> reached_edge;
    bool can_undo{};
    bool capture_failed{};
    bool finished{};
    Image export_image;
};

class ScrollSampler {
public:
    ScrollSampler() = default;
    ~ScrollSampler();
    void start(HWND recipient, HWND source, Rect region, int preview_cross, int preview_length);
    void change_axis(ScrollAxis axis, int preview_cross, int preview_length);
    void observe_input(HRAWINPUT input) { if (activity_.observe(input)) wake_on_input(); }
    // Positive delta points toward the top or left. Modified gestures count only as activity.
    void observe_wheel(int delta, bool unmodified);
    void confirm_auto_edge(ScrollEdge edge, int position);
    void automatic(bool on) { activity_.automatic(on); if (on) wake_on_input(); }
    bool waiting_for_input() const { return waiting_.load(); }
    bool sampled_after(ULONGLONG wheel_time);
    void undo();
    void finish();
    void stop();
    std::optional<ScrollUpdate> take();

private:
    struct Spec { ScrollAxis axis; int cross; int length; };
    struct WheelBurst { ScrollEdge edge; ULONGLONG first, last; int units; bool restarted; };
    struct AutoEdge { ScrollEdge edge; int position; };
    void run(HWND recipient, Rect region, Spec spec);
    void publish(HWND recipient, ScrollUpdate update);
    void wake_on_input();

    ScrollInputActivity activity_;
    std::atomic<bool> waiting_{};
    std::mutex mutex_;
    std::condition_variable changed_;
    std::thread thread_;
    ULONGLONG sampled_at_{};
    std::optional<ScrollUpdate> pending_;
    std::optional<Spec> new_spec_;
    std::optional<WheelBurst> wheel_;
    std::optional<AutoEdge> auto_edge_;
    bool undo_{};
    bool finish_{};
    bool stop_{};
};

} // namespace wsnip::win
