#pragma once

#include "core/inspection_viewport.hpp"
#include "win/preferences.hpp"

#include <memory>

namespace wsnip::win {

// Synchronous notifications to the owning studio, which serializes full-size rendering with exports.
inline constexpr UINT collage_view_requested = WM_APP + 184;
inline constexpr UINT collage_view_closed = WM_APP + 185;

class CollageViewer {
public:
    bool open(HWND owner, HWND trigger, const Preferences& prefs, const Graphics& graphics,
              std::optional<size_t> source, size_t count);
    void loading(std::wstring_view name);
    void display(std::shared_ptr<const Image> pixels);
    void close(bool restore_focus = true);
    bool route(MSG& message);
    HWND window() const { return window_; }
    std::optional<size_t> source() const { return source_; }
private:
    enum Button { Previous = 1, Next, Fit, Actual, Close };
    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM);
    LRESULT message(UINT, WPARAM, LPARAM);
    void layout();
    void fonts();
    void paint();
    void turn(int direction);
    void zoom(double scale, Point anchor);
    void update();
    void command(unsigned button);
    HWND window_{}, owner_{}, trigger_{}, status_{};
    HFONT font_{};
    const Preferences* prefs_{};
    const Graphics* graphics_{};
    std::optional<size_t> source_;
    size_t count_{};
    std::shared_ptr<const Image> pixels_;
    WindowSurface surface_;
    Palette palette_{};
    Rect uploaded_{};
    Point uploaded_size_{};
    InspectionViewport view_;
    std::optional<Point> drag_;
    int dpi_{96};
    bool failed_{};
};

} // namespace wsnip::win
