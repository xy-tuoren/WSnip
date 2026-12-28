#pragma once

#include "core/selection_action_bar.hpp"
#include "win/preferences.hpp"
#include "win/translation_selection.hpp"

#include <atomic>
#include <future>

#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace wsnip::win {

inline constexpr UINT selection_bubble_pointer = WM_APP + 69;
inline constexpr UINT selection_bubble_ready = WM_APP + 70;
inline constexpr UINT selection_bubble_action = WM_APP + 71;
inline constexpr UINT_PTR selection_bubble_probe_timer = 87;

class SelectionBubble {
public:
    enum Action : UINT {
        Translate = 1, Settings = 2, Disable = 3, Customize = 4, CopyAppend = 5, CopySingleLine = 6,
        TogglePosition = 7, ToggleCompact = 8, FirstSlot = 100
    };
    struct Source {
        HWND window{};
        Point anchor{};
        std::wstring text;
        SelectionResolvedAction action{ResolvedActionKind::Standard, SelectionActionKind::Translate, {}, 0, {}};
        std::wstring source_process;
        SelectionCopyMode copy_mode{SelectionCopyMode::Plain};
        DWORD verified_clipboard_sequence{};
    };

    ~SelectionBubble();
    bool enable(HWND host, bool enabled);
    void pointer(WPARAM event, LPARAM coordinates, bool suppressed);
    void probe(bool suppressed);
    void finish(bool suppressed, const Preferences& prefs);
    bool owns(HWND window) const { return window && window == window_; }
    std::optional<Source> take(WPARAM action_id = Translate);
    void dismiss();

    static std::optional<SelectionLocalPath> revalidate_local_path(std::wstring_view raw_path, HWND source_window = nullptr);

private:
    struct Gesture : SelectionGesture { ULONGLONG time{}; };
    void preflight(const Gesture& gesture);
    struct SlotGeometry {
        Rect frame;
        int total_width{};
        int total_height{};
        std::vector<Rect> slots;
        std::vector<int> divider_xs;
    };

    static LRESULT CALLBACK mouse_hook(int, WPARAM, LPARAM);
    static LRESULT CALLBACK keyboard_hook(int, WPARAM, LPARAM);
    static void CALLBACK foreground_hook(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);
    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK button_message(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    SlotGeometry layout_bar(int dpi) const;
    void show(const Preferences& prefs);
    void expand_from_compact();
    void activate_keyboard_focus();
    void move_keyboard_focus(int delta);
    void activate_slot(UINT cmd_id);
    void copy_menu(int slot_index);
    void menu(POINT position, int clicked_slot = -1);
    void paint_bar(HDC dc);
    void draw_slot(const DRAWITEMSTRUCT& button);
    bool schedule_hide(UINT delay);
    bool single_circle_mode() const;

    static SelectionBubble* listener_;
    HWND host_{}, window_{}, tooltip_{}, source_{}, focus_{};
    std::vector<HWND> slot_buttons_;
    HHOOK mouse_{};
    HHOOK keyboard_{};
    HWINEVENTHOOK foreground_{};
    Graphics graphics_;
    ComPtr<ID2D1DCRenderTarget> renderer_;
    Appearance appearance_{};
    SurfaceStyle surface_style_{SurfaceStyle::Classic};
    SelectionSearchEngine search_engine_{SelectionSearchEngine::Bing};
    SelectionBubblePosition position_{SelectionBubblePosition::Above};
    bool compact_preference_{};
    bool collapsed_{};
    size_t primary_slot_index_{};
    Rect compact_frame_{};
    Rect expanded_frame_{};
    std::vector<Rect> full_slots_;
    int dpi_{96};
    ULONGLONG hide_deadline_{};
    std::optional<Gesture> down_, click_, queued_;
    int click_count_{};
    ULONGLONG ctrl_tap_at_{};
    bool ctrl_down_clean_{};
    bool keyboard_nav_{};
    Point anchor_{};
    std::wstring pending_;
    GestureSelection result_;
    DWORD verified_sequence_{};
    std::optional<SelectionGesture> inspecting_;
    std::atomic_bool reading_before_{};
    std::future<SelectionSample> before_;
    std::jthread before_worker_;
    std::optional<SelectionLocalPath> result_path_;
    std::vector<SelectionResolvedAction> actions_;
    std::vector<int> divider_xs_;
    WPARAM deferred_action_{Translate};
    int hovered_slot_{-1};
    bool disregard_result_{}, menu_open_{}, copy_menu_open_{}, hovered_{}, chinese_{};
    std::jthread worker_;
};

} // namespace wsnip::win
