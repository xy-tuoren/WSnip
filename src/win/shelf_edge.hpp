#pragma once

#include "win/graphics.hpp"

#include <vector>

namespace wsnip::win {

inline constexpr UINT shelf_edge_pointer = WM_APP + 72;
inline constexpr UINT_PTR shelf_edge_timer = 88;
inline constexpr int shelf_width_dip = 790;

Rect shelf_edge_band(Rect monitor, int dpi);

class ShelfEdge {
public:
    enum class Action { None, Open, Close };
    ~ShelfEdge();
    bool enable(HWND host, bool enabled);
    void display_changed();
    void watch_panel(HWND panel);
    void panel_closed();
    void pointer_changed(bool can_open);
    Action timer(bool can_open);
    void defer_close();

private:
    struct Location {
        size_t edge{}; // 0 outside the top bands, otherwise an index plus one
        bool near_panel{};
        bool operator==(const Location&) const = default;
    };

    static LRESULT CALLBACK mouse_hook(int code, WPARAM event, LPARAM data);
    static ShelfEdge* watcher_;
    Location locate(Point point) const;
    void sample(Point point, bool button_released = false);
    void cancel_timer();
    void schedule(Action action);

    HWND host_{};
    HHOOK hook_{};
    HWND panel_{};
    std::vector<Rect> bands_;
    Rect safe_;
    Location pointer_;
    Action pending_{Action::None};
    size_t armed_edge_{};
    ULONGLONG edge_entered_{};
    ULONGLONG due_{};
    bool posted_{};
    bool wait_to_leave_{};
};

} // namespace wsnip::win
