#pragma once

#include "win/canvas_shortcuts.hpp"
#include "win/capture_history.hpp"
#include "win/image_io.hpp"
#include "win/capture_watermark.hpp"
#include "win/translation_profiles.hpp"
#include "win/ui_theme.hpp"
#include "core/color_text.hpp"
#include "core/document.hpp"
#include "core/formula.hpp"
#include "core/hotkey_double_tap.hpp"
#include "core/ocr.hpp"
#include "core/recording.hpp"
#include "core/selection_action_bar.hpp"

namespace wsnip::win {

enum class Language { System, Chinese, English };
enum class AutoSnapMode { Off, WindowsOnly, WindowsAndControls };
enum class TranslateWindowPosition { FollowCursor, FixedPosition };
enum class OcrLanguage { Profile, Chinese, English };
enum class FullscreenAction { Copy, Save, CopyAndSave };
enum class QuickPreviewMode { Off, SavesAndDisplay, All };
enum class ShelfTrigger { Manual, Hover, Always };
enum class RecordingAudioTrackMode { Mixed, SeparateTracks };
enum class ResultWindowKind { Ocr, Formula, TextTranslation };
enum class Shortcut {
    Region, Pin, Fullscreen, Delay, LastRegion, TogglePins, Recording, Shelf, Translation, TranslateReplace,
    Ocr, ScreenshotTranslation, Scroll, Formula, Count,
};

struct Hotkey {
    UINT modifiers{};
    UINT key{};
    bool double_tap{};
    constexpr bool is_modifier_only() const { return key == DoubleTapCombo::modifier_only_vk; }
    bool operator==(const Hotkey&) const = default;
};

inline constexpr auto legacy_hotkey_count = static_cast<size_t>(Shortcut::Ocr);
inline constexpr UINT hotkey_modifiers = MOD_CONTROL | MOD_ALT | MOD_SHIFT;
inline constexpr UINT hotkey_double_tap_flag = 0x4000u;
using Hotkeys = std::array<Hotkey, static_cast<size_t>(Shortcut::Count)>;
inline constexpr Hotkeys default_hotkeys{
    Hotkey{MOD_CONTROL | MOD_ALT, 'A'}, Hotkey{MOD_CONTROL | MOD_ALT, 'T'},
    Hotkey{MOD_CONTROL | MOD_ALT, 'S'}, Hotkey{MOD_CONTROL | MOD_ALT, 'W'},
    Hotkey{MOD_CONTROL | MOD_ALT, 'F'}, Hotkey{MOD_CONTROL | MOD_ALT, 'P'},
    Hotkey{MOD_CONTROL | MOD_ALT, 'R'}, Hotkey{MOD_CONTROL | MOD_ALT, 'Q'},
    Hotkey{MOD_CONTROL | MOD_ALT, 'X'}, Hotkey{},
};

inline constexpr int default_pin_glow = 45;
inline constexpr int default_notification_tenths = 20;
inline constexpr int maximum_notification_tenths = 300;

struct Preferences {
    Appearance appearance{Appearance::System};
    SurfaceStyle surface_style{SurfaceStyle::Classic};
    Language language{Language::System};
    AutoSnapMode auto_snap_mode{AutoSnapMode::WindowsAndControls};
    bool show_tray_icon{true};
    bool has_seen_quick_tips{};
    bool hints{true};
    bool capture_history{true};
    int capture_history_limit{CaptureHistory::capacity};
    int notification_tenths{default_notification_tenths};
    bool adaptive_image_clipboard{true};
    bool recording_cursor{true};
    RecordingAudioTrackMode recording_audio_tracks{RecordingAudioTrackMode::Mixed};
    ColorFormat inspection_color_format{ColorFormat::Hex};
    RecordingFormat recording_format{RecordingFormat::Gif};
    std::wstring preferred_speech_voice;
    bool save_at_100_percent{};
    OcrPresentation ocr_presentation{OcrPresentation::Automatic};
    OcrAutoReview ocr_auto_review;
    OcrLanguage ocr_language{OcrLanguage::Profile};
    std::wstring default_ocr_engine;
    std::wstring default_formula_engine;
    FormulaWrap formula_wrap{FormulaWrap::DisplayDollar};
    TranslationProfiles translation_profiles;
    bool screenshot_translation_review{};
    bool merge_translation_line_breaks{};
    TranslateWindowPosition translate_window_position{TranslateWindowPosition::FollowCursor};
    int translation_target{}; // 0 = Auto, 1-based explicit language, stable in exported settings
    int input_translation_target{}; // 0 = Auto, 1..N = explicit language, reverse_last_translation_target = Reverse last translation
    std::wstring translation_style, input_translation_style;
    bool selection_bubble{};
    std::vector<SelectionActionKind> selection_actions{default_selection_actions()};
    SelectionSearchEngine selection_search_engine{SelectionSearchEngine::Bing};
    SelectionBubblePosition selection_bubble_position{SelectionBubblePosition::Above};
    bool selection_bubble_compact{};
    ShelfTrigger shelf_trigger{ShelfTrigger::Manual};
    bool shelf_includes_recent{true};
    int delay_seconds{3};
    FullscreenAction fullscreen_action{FullscreenAction::Copy};
    QuickPreviewMode quick_preview{QuickPreviewMode::SavesAndDisplay};
    ImageFormat format{ImageFormat::PNG};
    std::filesystem::path folder;
    std::wstring image_template{default_image_template};
    std::wstring watermark{L"WSnip"};
    WatermarkPreset watermark_preset;
    int capture_radius_percent{};
    int pin_glow_percent{default_pin_glow};
    bool hotkeys_enabled{true};
    Hotkeys hotkeys{default_hotkeys};
    CanvasKeys canvas_keys{default_canvas_keys};

    void load();
    bool save() const;
    bool remember_inspection_color_format(ColorFormat value);
    bool remember_recording_format(RecordingFormat value);
    int translation_target_choice() const;
    bool remember_translation_target(int picker_choice, std::wstring style = {});
    bool auto_snap_enabled() const { return auto_snap_mode != AutoSnapMode::Off; }
    bool chinese() const;
    const wchar_t* label(const wchar_t* zh, const wchar_t* en) const { return chinese() ? zh : en; }
};

bool launches_at_sign_in();
bool set_launch_at_sign_in(bool enabled);
std::filesystem::path local_dictionary_path();
bool store_local_dictionary_path(const std::filesystem::path& path);
bool apply_appearance(HWND host, Preferences& prefs, Appearance value);
bool checks_for_updates_on_open();
bool set_checks_for_updates_on_open(bool enabled);
bool result_window_pinned(ResultWindowKind kind);
bool set_result_window_pinned(ResultWindowKind kind, bool pinned);
inline constexpr int default_result_editor_size = 14;
inline constexpr int min_result_editor_size = 11;
constexpr int max_result_editor_size(ResultWindowKind kind) { return kind == ResultWindowKind::TextTranslation ? 22 : 24; }
int result_editor_font_size(ResultWindowKind kind);
bool set_result_editor_font_size(ResultWindowKind kind, int size);
uint32_t annotation_default_color();
bool set_annotation_default_color(uint32_t color);
int annotation_default_thickness();
bool set_annotation_default_thickness(int thickness);
bool annotation_default_capsule();
bool set_annotation_default_capsule(bool capsule);
ArrowStyle annotation_default_arrow_style();
bool set_annotation_default_arrow_style(ArrowStyle style);
ShapeStyle annotation_default_shape_style();
bool set_annotation_default_shape_style(ShapeStyle style);
bool annotation_default_dashed();
bool set_annotation_default_dashed(bool dashed);

} // namespace wsnip::win
