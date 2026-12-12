#pragma once

#include <windows.h>

#include <atomic>

namespace wsnip::win {
// Only the capture worker reads active(). Registration, input dispatch and teardown belong to the UI thread.
class ScrollInputActivity {
public:
    void start(HWND target, HWND source);
    void stop();
    bool observe(HRAWINPUT input);
    void reset() { last_.store(0); last_wheel_.store(0); }
    void note_wheel(ULONGLONG now) { last_wheel_.store(now); last_.store(now); }
    void automatic(bool on) { automatic_.store(on); }
    bool wheel_or_auto(ULONGLONG now, ULONGLONG window) const {
        const auto last = last_wheel_.load();
        return automatic_.load() || (last && (now < last || now - last < window));
    }
    bool active() const;

private:
    HWND source_{};
    bool registered_{};
    std::atomic<ULONGLONG> last_{};
    std::atomic<ULONGLONG> last_wheel_{};
    std::atomic<bool> automatic_{};
};
} // namespace wsnip::win
