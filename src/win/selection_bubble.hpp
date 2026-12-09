#pragma once

#include "win/preferences.hpp"

#include <thread>

namespace wsnip::win {

inline constexpr UINT selection_bubble_pointer = WM_APP + 69;
inline constexpr UINT selection_bubble_ready = WM_APP + 70;
inline constexpr UINT selection_bubble_action = WM_APP + 71;
inline constexpr UINT_PTR selection_bubble_probe_timer = 87;

class SelectionBubble {
public:
    enum Action : UINT { Translate = 1, Settings, Disable };
    struct Source { HWND window{}; Point anchor{}; std::wstring text; };

    ~SelectionBubble();
    bool enable(HWND host, bool enabled);
    void pointer(WPARAM event, LPARAM coordinates, bool suppressed);
    void probe(bool suppressed);
    void finish(bool suppressed, const Preferences& prefs);
    bool owns(HWND window) const { return window && window == window_; }
    std::optional<Source> take();
    void dismiss();

private:
    struct Gesture { HWND window{}; POINT position{}; RECT bounds{}; ULONGLONG time{}; };
    static LRESULT CALLBACK mouse_hook(int, WPARAM, LPARAM);
    static void CALLBACK foreground_hook(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);
    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM);
    void show(const Preferences& prefs);
    void menu(POINT position);

    static SelectionBubble* listener_;
    HWND host_{}, window_{}, source_{}, focus_{};
    HHOOK mouse_{};
    HWINEVENTHOOK foreground_{};
    HFONT font_{};
    std::optional<Gesture> down_, click_, queued_;
    Point anchor_{};
    std::wstring pending_;
    std::wstring result_;
    bool disregard_result_{}, menu_open_{}, chinese_{};
    std::jthread worker_;
};

} // namespace wsnip::win
