#pragma once

#include <windows.h>

namespace wsnip::win {
inline constexpr UINT tray_event = WM_APP + 1;
inline constexpr UINT overlay_done = WM_APP + 2;
inline constexpr UINT pin_closed = WM_APP + 3;
inline constexpr UINT instance_command = WM_APP + 5;
inline constexpr UINT pin_edit = WM_APP + 6;
inline constexpr UINT settings_closed = WM_APP + 7;
inline constexpr UINT long_shot_done = WM_APP + 8;
inline constexpr UINT recording_done = WM_APP + 9;
inline constexpr UINT pin_ocr = WM_APP + 10;
inline constexpr UINT pin_formula = WM_APP + 11;
inline constexpr UINT translation_settings = WM_APP + 12;
inline constexpr UINT pin_translate = WM_APP + 13;
inline constexpr UINT translation_profiles_changed = WM_APP + 14;
inline constexpr UINT clipboard_preference_changed = WM_APP + 16;
inline constexpr UINT selection_bubble_preference_changed = WM_APP + 17;
inline constexpr UINT shelf_trigger_changed = WM_APP + 18;
inline constexpr UINT show_release_check = WM_APP + 19;
inline constexpr UINT pin_glow_preference_changed = WM_APP + 20;
inline constexpr UINT release_check_finished = WM_APP + 21;
inline constexpr UINT capture_behavior_changed = WM_APP + 22;
inline constexpr UINT result_window_pin_changed = WM_APP + 23;
inline constexpr UINT appearance_changed = WM_APP + 27;
inline constexpr UINT recognition_settings = WM_APP + 28;
inline constexpr UINT tray_icon_preference_changed = WM_APP + 29;
inline constexpr UINT selection_speech_event = WM_APP + 30;
inline constexpr UINT pin_close_all = WM_APP + 31;
inline constexpr UINT pin_passthrough_changed = WM_APP + 32;
} // namespace wsnip::win
