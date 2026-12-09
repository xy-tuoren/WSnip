#pragma once

#include "win/preferences.hpp"
#include "win/screen.hpp"

namespace wsnip::win {

class Pin {
public:
    Pin(HWND host, Image image, const Preferences& preferences);
    ~Pin();
    bool open(Rect captured);
    HWND window() const { return hwnd_; }
    const Image& image() const { return image_; }
    bool passing_mouse() const { return passthrough_; }
    void set_passthrough(bool enabled);
    void show(bool visible);
    void apply(Image image, bool cropped);

private:
    enum class Drag { None, Move, Png };
    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM);
    LRESULT message(UINT msg, WPARAM wp, LPARAM lp);
    void paint();
    bool present_alpha();
    void update_window_style(bool reset_layer = false);
    void menu(Point screen);
    void zoom(int delta, Point location);
    void drag_to(Point cursor);
    void begin_png_drag();
    void refresh_bitmap();
    Rect capture_bounds() const;
    Rect image_bounds(Rect client) const;
    void notify_failure(const wchar_t* zh, const wchar_t* en);
    void close();

    HWND host_{};
    HWND hwnd_{};
    Image image_;
    const Preferences& prefs_;
    Graphics graphics_;
    WindowSurface surface_;
    bool alpha_{};
    bool passthrough_{};
    Drag drag_{Drag::None};
    bool border_{true};
    bool closed_{};
    Point anchor_{};
    Rect start_;
    Handle grip_{Handle::None};
    int opacity_{255};
};

} // namespace wsnip::win
