#pragma once

#include "core/scroll_stitcher.hpp"
#include "win/scroll_input_activity.hpp"

#include <windows.h>

#include <condition_variable>
#include <mutex>
#include <thread>

namespace wsnip::win {

inline constexpr UINT scroll_sample_ready = WM_APP + 21;

struct ScrollUpdate {
    ScrollStep step{ScrollStep::Unchanged};
    ScrollPreview preview;
    int position{}; // Last aligned source viewport, even when the preview thumbnail is hidden.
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
    void observe_input(HRAWINPUT input) { activity_.observe(input); }
    void automatic(bool on) { activity_.automatic(on); }
    void undo();
    void finish();
    void stop();
    std::optional<ScrollUpdate> take();

private:
    struct Spec { ScrollAxis axis; int cross; int length; };
    void run(HWND recipient, Rect region, Spec spec);
    void publish(HWND recipient, ScrollUpdate update);

    ScrollInputActivity activity_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::thread thread_;
    std::optional<ScrollUpdate> pending_;
    std::optional<Spec> new_spec_;
    bool undo_{};
    bool finish_{};
    bool stop_{};
};

} // namespace wsnip::win
