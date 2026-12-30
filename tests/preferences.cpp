#include "win/diagnostic_report.hpp"
#include "win/selection_app.hpp"
#include "win/service_json.hpp"
#include "win/translation_direction.hpp"
#include "win/hotkey_settings.hpp"
#include "win/launch_command.hpp"
#include "win/preferences_file.hpp"
#include "win/result_window_frame.hpp"
#include "win/shelf_edge.hpp"
#include "win/worker_process.hpp"

#include <objbase.h>

#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace wsnip::win;
using wsnip::ColorFormat;
using wsnip::FormulaWrap;
using wsnip::GifRecordingPreset;
using wsnip::RecordingDefaults;
using wsnip::RecordingFormat;
using wsnip::RecordingFrameRate;
using wsnip::RecordingQuality;

void selection_prompt_tests();

namespace {
void check(bool success, const char* message) {
    if (!success) throw std::runtime_error(message);
}

std::wstring unique_name() {
    GUID id{};
    wchar_t name[39]{};
    check(SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id, name, static_cast<int>(std::size(name))), "Create fixture ID");
    return L"WSnip-preferences-" + std::wstring(name);
}

struct Registry {
    std::wstring path = L"Software\\" + unique_name();
    HKEY key{};
    bool redirected{};
    ~Registry() {
        if (redirected) RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
        if (key) RegCloseKey(key);
        RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str());
    }
    void redirect() {
        check(RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &key, nullptr) == ERROR_SUCCESS,
            "Create isolated test registry");
        redirected = RegOverridePredefKey(HKEY_CURRENT_USER, key) == ERROR_SUCCESS;
        check(redirected, "Redirect the test process registry");
    }
};

void file_round_trip() {
    struct Directory { std::filesystem::path path; ~Directory() { std::error_code ignore; std::filesystem::remove_all(path, ignore); } } scratch{
        std::filesystem::temp_directory_path() / unique_name()};
    std::filesystem::create_directory(scratch.path);
    const auto file = scratch.path / L"backup.json";
    {
        RecentSaveFolders recent{};
        const auto preferred = scratch.path / L"Default";
        check(save_dialog_folder(preferred, recent) == preferred, "Save as starts at the default folder");
        for (const auto name : {L"four", L"three", L"two", L"one"}) {
            const auto path = scratch.path / name;
            std::filesystem::create_directory(path);
            record_save_folder(recent, path);
        }
        for (bool chinese : {true, false}) {
            const auto choices = save_folder_options(preferred, recent, chinese);
            check(choices.size() >= 4 && choices.size() <= 8 && choices.front().path == preferred &&
                  choices.front().symbol == SaveSymbol::Preferred && choices.back().symbol == SaveSymbol::Folder &&
                  choices.front().label.starts_with(chinese ? L"默认" : L"Default") &&
                  choices[choices.size() - 3].path == recent[0] && choices.back().path == recent[2],
                  "Offer a new default, available system folders and only the three latest additional folders");
            for (size_t i = 1; i + 3 < choices.size(); ++i)
                check(choices[i].symbol >= SaveSymbol::Desktop && choices[i].symbol <= SaveSymbol::Documents &&
                      choices[i].symbol > choices[i - 1].symbol,
                      "Keep each available system folder's own icon when a preceding location is unavailable");
        }
        std::filesystem::remove(recent.front());
        const auto choices = save_folder_options(recent[1], recent, false);
        check(save_dialog_folder(preferred, recent) == recent[1] && choices.front().path == recent[1] &&
              std::ranges::count(choices, recent[1], &SaveFolder::path) == 1 &&
              std::ranges::none_of(choices, [&](const auto& item) { return item.path == recent.front(); }) &&
              choices.back().path == recent.back(), "Skip deleted folders and avoid duplicating the quick-save target");
        for (const auto& path : recent) std::filesystem::remove(path);
    }
    Preferences source;
    source.appearance = Appearance::Dark;
    source.surface_style = SurfaceStyle::Glass;
    source.language = Language::Chinese;
    source.ocr_language = OcrLanguage::English;
    source.ocr_presentation = wsnip::OcrPresentation::Review;
    source.default_ocr_engine = L"custom";
    source.default_formula_engine = L"mathpix";
    source.formula_wrap = FormulaWrap::InlineDollar;
    source.screenshot_translation_review = true;
    source.merge_translation_line_breaks = true;
    source.translation_target = 4;
    source.ocr_auto_review = {0, 640, false, false};
    source.delay_seconds = 42;
    source.auto_snap_mode = AutoSnapMode::WindowsOnly;
    source.capture_tool_id = 3;
    source.annotations.redaction_color = 0xff123456u;
    source.show_tray_icon = false;
    source.has_seen_quick_tips = true;
    source.translate_window_position = TranslateWindowPosition::FixedPosition;
    source.selection_actions = {wsnip::SelectionActionKind::Translate, wsnip::SelectionActionKind::Explain,
                                wsnip::SelectionActionKind::Copy, wsnip::SelectionActionKind::Shelf,
                                wsnip::SelectionActionKind::Search, wsnip::SelectionActionKind::Pin};
    source.selection_search_engine = wsnip::SelectionSearchEngine::Google;
    source.selection_bubble_position = wsnip::SelectionBubblePosition::Below;
    source.selection_bubble_compact = true;
    source.annotations.stroke = {0xff127bc5, 8, true, wsnip::ArrowStyle::Double, wsnip::ShapeStyle::Filled, true, true};
    source.annotations.text_step = 12;
    source.annotations.mask_step = 6;
    source.annotations.select(wsnip::Tool::Ellipse);
    source.annotations.select(wsnip::Tool::Line);
    source.annotations.select(wsnip::Tool::Blur);
    source.shelf_includes_recent = false;
    source.recording_cursor = false;
    source.recording_audio_tracks = RecordingAudioTrackMode::SeparateTracks;
    source.preferred_speech_voice = L"Microsoft Huihui Desktop";
    source.save_at_100_percent = true;
    source.shelf_trigger = ShelfTrigger::Hover;
    source.capture_history_limit = 80;
    source.notification_tenths = 15;
    source.watermark = L"水印 \"Windows\" \\ 📷";
    source.watermark_preset = {WatermarkMode::Tiled, 71, 63, true};
    source.capture_radius_percent = 72;
    source.pin_glow_percent = 63;
    source.image_template = L"截图-{w}x{h}";
    source.hotkeys[0] = {MOD_ALT | MOD_SHIFT, VK_F23, false};
    source.hotkeys[static_cast<size_t>(Shortcut::TranslateReplace)] = {MOD_CONTROL, wsnip::DoubleTapCombo::modifier_only_vk, true};
    source.hotkeys[static_cast<size_t>(Shortcut::Ocr)] = {0, VK_F6, false};
    source.hotkeys[static_cast<size_t>(Shortcut::Formula)] = {MOD_CONTROL, 'C', true};
    source.hotkeys_enabled = false;
    const auto ocr_key = canvas_index(CanvasAction::Ocr);
    auto keys = default_canvas_keys;
    check(valid_canvas_keys(keys), "Default canvas keys are unique and assignable");
    check(bind_canvas_key(keys, CanvasAction::Ocr, 'F') == CanvasAction::MatchWindow &&
        keys[ocr_key] == 'F' && canvas_action(keys, 'T') == CanvasAction::MatchWindow,
        "An occupied canvas key swaps the two assignments");
    check(!bind_canvas_key(keys, CanvasAction::Ocr, '4') && keys[ocr_key] == 'F' && !canvas_action(keys, '4'),
        "Number keys retain their fixed tool shortcuts");
    check(!bind_canvas_key(keys, CanvasAction::Ocr, VK_OEM_COMMA) && keys[ocr_key] == VK_OEM_COMMA &&
        !canvas_action(keys, 'F'), "An unused punctuation key can replace a binding");
    bind_canvas_key(keys, CanvasAction::Caliper, 'J');
    source.canvas_keys = keys;
    source.format = ImageFormat::TIFF;
    source.folder = LR"(C:\private-source-folder)";
    for (const auto path : {LR"(C:\first)", LR"(C:\private-recent)", LR"(C:\two)", LR"(C:\three)", LR"(C:\four)",
                           LR"(c:\private-recent\.\)", LR"(C:\three\)", LR"(relative)"})
        record_save_folder(source.recent_save_folders, path);
    check(source.recent_save_folders == RecentSaveFolders{LR"(C:\three)", LR"(c:\private-recent)", LR"(C:\four)", LR"(C:\two)"} &&
          source.folder == LR"(C:\private-source-folder)", "Keep the last four distinct absolute folders without changing quick save");
    source.translation_profiles.entries.front().connection.endpoint = L"https://private-source.example/recognize";
    check(export_preferences_file(file, source), "Export portable preferences in UTF-8");
    Preferences target;
    target.folder = LR"(C:\current-screenshots)";
    record_save_folder(target.recent_save_folders, LR"(C:\current-recent)");
    target.default_ocr_engine = L"baidu";
    target.default_formula_engine = L"simpletex";
    target.translation_profiles.entries.front().connection.endpoint = L"https://current.example/models";
    check(import_preferences_file(file, target), "Read exported preferences");
    check(encode_preferences(target, PreferencesScope::Portable) == encode_preferences(source, PreferencesScope::Portable) &&
        target.watermark == source.watermark && target.watermark_preset == source.watermark_preset &&
        target.capture_radius_percent == 72 && target.pin_glow_percent == 63 && target.hotkeys == source.hotkeys &&
        !target.hotkeys_enabled && target.delay_seconds == 42 &&
        target.shelf_trigger == ShelfTrigger::Hover && target.canvas_keys == source.canvas_keys &&
        target.capture_history_limit == 80 && target.notification_tenths == 15 && target.ocr_auto_review == source.ocr_auto_review &&
        target.auto_snap_mode == AutoSnapMode::WindowsOnly && target.capture_tool_id == 3 && !target.show_tray_icon &&
        target.surface_style == SurfaceStyle::Glass && !target.has_seen_quick_tips &&
        target.annotations == source.annotations &&
        target.selection_actions == source.selection_actions && target.selection_search_engine == wsnip::SelectionSearchEngine::Google &&
        target.selection_bubble_position == wsnip::SelectionBubblePosition::Below && target.selection_bubble_compact &&
        !target.shelf_includes_recent &&
        target.recording_audio_tracks == RecordingAudioTrackMode::SeparateTracks && target.preferred_speech_voice.empty() &&
        target.translate_window_position == TranslateWindowPosition::FixedPosition &&
        target.formula_wrap == FormulaWrap::InlineDollar && target.screenshot_translation_review && target.merge_translation_line_breaks && target.translation_target == 4,
        "Portable preferences round trip native Unicode, formats, settings and hotkeys");
    check(target.folder == LR"(C:\current-screenshots)" && target.recent_save_folders.front() == LR"(C:\current-recent)" &&
          target.default_ocr_engine == L"baidu" &&
          target.default_formula_engine == L"simpletex" && target.translation_profiles.entries.front().connection.endpoint == L"https://current.example/models",
        "Backup preserves the destination's local folder and unrelated service configuration");
    const auto plain = encode_preferences(source, PreferencesScope::Portable);
    check(plain.find("private-source") == plain.npos && plain.find("folder") == plain.npos &&
          plain.find("private-recent") == plain.npos && plain.find("recentSaveFolder") == plain.npos &&
          plain.find("defaultOcrEngine") == plain.npos && plain.find("defaultFormulaEngine") == plain.npos &&
          plain.find("hasSeenQuickTips") == plain.npos && plain.find("preferredSpeechVoice") == plain.npos,
          "Portable data contains no machine paths, local onboarding state, or service opt-ins");
    const auto device_json = encode_preferences(source, PreferencesScope::Local);
    Preferences device_restored;
    check(!device_json.empty() && decode_preferences(device_json, PreferencesScope::Local, device_restored) &&
          device_restored.recent_save_folders == source.recent_save_folders &&
          device_restored.has_seen_quick_tips && device_restored.preferred_speech_voice == L"Microsoft Huihui Desktop",
          "Local preferences round trip recent folders, onboarding state and preferred speech voice");
    for (const auto& option : wsnip::capture_tool_choices) {
        auto variant = source;
        variant.capture_tool_id = option.id;
        variant.annotations.select(wsnip::Tool::SolidRedaction);
        const auto snapshot = encode_preferences(variant, PreferencesScope::Local);
        check(snapshot.find("\"annotationLastTool\":") == snapshot.npos && snapshot.find("\"annotationMaskTool\":") == snapshot.npos,
              "Keep extended IDs out of the fields validated by older releases");
        check(decode_preferences(snapshot, PreferencesScope::Local, device_restored) &&
              device_restored.capture_tool_id == option.id && device_restored.annotations == variant.annotations,
              "Store the capture tool separately from the editor tool and its solid mask color");
    }
    for (const auto code : {10, 99, -4}) {
        auto imported = plain;
        constexpr std::string_view field = "\"captureTool\": ";
        const auto pos = imported.find(field);
        check(pos != imported.npos, "Find the saved capture tool code");
        imported.replace(pos + field.size(), 1, std::to_string(code));
        Preferences fallback;
        check(decode_preferences(imported, PreferencesScope::Portable, fallback) &&
              fallback.capture_tool_id == wsnip::no_capture_tool && fallback.annotations == source.annotations,
              "A removed or unknown capture tool disables preselection without losing other preferences");
    }
    constexpr std::string_view shelf_field = "  \"shelfTrigger\": 1,\n";
    auto legacy = plain;
    legacy.erase(legacy.find(shelf_field), shelf_field.size());
    for (const auto* field : {"surfaceStyle", "autoSnapMode", "captureTool", "redactionColor", "showTrayIcon", "translateWindowPosition",
                              "selectionActions", "selectionSearchEngine", "selectionBubblePosition", "selectionBubbleCompact", "shelfIncludesRecent", "recordingAudioTracks",
                              "watermarkMode", "watermarkSizeLevel", "watermarkOpacity", "watermarkDate", "captureRadiusPercent", "pinGlowPercent",
                              "captureHistoryLimit", "notificationTenths", "ocrAutoLines", "ocrAutoCharacters", "ocrAutoTable",
                              "ocrAutoLargeRegion", "formulaWrap", "screenshotTranslationReview", "mergeTranslationLineBreaks", "translationTarget"}) {
        const auto start = legacy.find(std::string("  \"") + field + "\": ");
        legacy.erase(start, legacy.find('\n', start) - start + 1);
    }
    const auto extra = legacy.find(",\n  \"extraHotkeys\": ");
    const auto end = legacy.rfind("\n}");
    check(extra != legacy.npos && end != legacy.npos && extra < end, "Keep the additional shortcuts out of the legacy array");
    legacy.erase(extra, end - extra);
    target.hotkeys_enabled = true;
    target.canvas_keys = default_canvas_keys;
    bind_canvas_key(target.canvas_keys, CanvasAction::Ocr, 'Z');
    const auto current_canvas_keys = target.canvas_keys;
    target.hotkeys[static_cast<size_t>(Shortcut::Ocr)] = {MOD_ALT, 'E'};
    check(decode_preferences(legacy, PreferencesScope::Portable, target) && target.shelf_trigger == ShelfTrigger::Manual &&
        target.watermark_preset == WatermarkPreset{} && target.watermark == source.watermark && target.capture_radius_percent == 0 &&
        target.pin_glow_percent == default_pin_glow && target.capture_history_limit == 80 && target.notification_tenths == 15 &&
        target.ocr_auto_review == source.ocr_auto_review && target.formula_wrap == FormulaWrap::InlineDollar && target.screenshot_translation_review &&
        target.merge_translation_line_breaks && target.translation_target == 4,
        "Older backups preserve active capture and recognition settings");
    Preferences fresh;
    check(decode_preferences(legacy, PreferencesScope::Portable, fresh) && fresh.capture_history_limit == CaptureHistory::capacity &&
        fresh.notification_tenths == default_notification_tenths && fresh.ocr_auto_review == wsnip::OcrAutoReview{} &&
        fresh.auto_snap_mode == AutoSnapMode::WindowsAndControls && fresh.show_tray_icon &&
        fresh.capture_tool_id == wsnip::no_capture_tool && fresh.annotations.redaction_color == 0xff000000u &&
        fresh.surface_style == SurfaceStyle::Classic &&
        fresh.selection_actions == wsnip::default_selection_actions() && fresh.selection_search_engine == wsnip::SelectionSearchEngine::Bing &&
        fresh.selection_bubble_position == wsnip::SelectionBubblePosition::Above && !fresh.selection_bubble_compact &&
        fresh.shelf_includes_recent &&
        fresh.recording_audio_tracks == RecordingAudioTrackMode::Mixed &&
        fresh.translate_window_position == TranslateWindowPosition::FollowCursor &&
        fresh.formula_wrap == FormulaWrap::DisplayDollar && fresh.default_formula_engine.empty() && !fresh.screenshot_translation_review && !fresh.merge_translation_line_breaks && fresh.translation_target == 0,
        "On a fresh install a legacy backup uses the defaults");
    check(target.hotkeys_enabled && target.hotkeys[static_cast<size_t>(Shortcut::Ocr)] == Hotkey{MOD_ALT, 'E'} &&
          target.hotkeys[0] == source.hotkeys[0] && target.canvas_keys == current_canvas_keys,
        "Backups from earlier versions leave newly introduced shortcuts alone");
    struct SavedLanguage { int ordinal; const wchar_t* name; };
    for (const auto [stored, expected] : {SavedLanguage{0, nullptr}, {10, L"Portuguese"}, {11, L"Cantonese"}, {16, L"Arabic"}}) {
        auto backup = plain;
        const auto replace_ordinal = [&](std::string_view field, int value) {
            const auto pos = backup.find(field);
            check(pos != backup.npos, "Find the saved language field");
            backup.replace(pos + field.size(), 1, std::to_string(value));
        };
        replace_ordinal("\"translationTarget\": ", stored);
        replace_ordinal("\"inputTranslationTarget\": ", stored);
        Preferences restored;
        check(decode_preferences(backup, PreferencesScope::Portable, restored) && restored.translation_target == stored &&
              restored.input_translation_target == stored, "Import legacy and appended language ordinals in both settings");
        const auto menu = restored.translation_target_choice();
        if (expected) {
            check(menu == stored - 1 && std::wstring_view(translation_languages[menu].en) == expected,
                  "Resolve imported ordinals to the original explicit choice");
        } else check(menu == static_cast<int>(std::size(translation_languages)), "Keep Auto after all explicit choices");
    }
    for (const auto invalid : {"-1", "999", "2.5"}) {
        auto broken = plain;
        const std::string token = "\"translationTarget\": 4";
        broken.replace(broken.find(token) + token.size() - 1, 1, invalid);
        check(!decode_preferences(broken, PreferencesScope::Portable, target) && target.translation_target == 4,
              "Reject an invalid translation target without replacing the previous settings");
    }
    Preferences styled = source;
    styled.translation_style = L"丁寧な日本語";
    styled.input_translation_target = 2;
    styled.input_translation_style = L"Academic English";
    const auto styled_backup = encode_preferences(styled, PreferencesScope::Portable);
    Preferences decoded;
    check(decode_preferences(styled_backup, PreferencesScope::Portable, decoded) && decoded.translation_style == styled.translation_style &&
          decoded.input_translation_style == styled.input_translation_style, "Back up and restore custom translation styles");
    check(decode_preferences(plain, PreferencesScope::Portable, decoded) && decoded.translation_style.empty() && decoded.input_translation_style.empty(),
          "Import a backup specifying ordinary languages over previously customized targets");
    Preferences reverse_prefs = source;
    reverse_prefs.input_translation_target = reverse_last_translation_target;
    const auto reverse_backup = encode_preferences(reverse_prefs, PreferencesScope::Portable);
    Preferences reverse_decoded;
    check(!reverse_backup.empty() && decode_preferences(reverse_backup, PreferencesScope::Portable, reverse_decoded) &&
          reverse_decoded.input_translation_target == reverse_last_translation_target && reverse_decoded.input_translation_style.empty(),
          "Round trip the reverse-last-translation replacement mode");
    reverse_prefs.input_translation_style = L"Casual";
    check(encode_preferences(reverse_prefs, PreferencesScope::Portable).empty(),
          "Reject combining a custom style with reverse-last-translation mode");
    styled.translation_style = std::wstring(translation_style_limit + 1, L'a');
    check(encode_preferences(styled, PreferencesScope::Portable).empty(), "Reject an oversized custom target");
    check(language_for_style(L"地道学术英文") == 1 && language_for_style(L"粤语口语") == 10 && language_for_style(L"古文") == 11 &&
          std::wstring_view(translation_languages[language_for_style(L"Conversational Hebrew")].en) == L"Hebrew" &&
          language_for_style(L"自然口语") == 0, "Infer a concrete dialect or language from a custom target");
    check(translation_request_target(TranslationProtocol::DeepL, L"English", L"Academic English") == L"English" &&
          translation_request_target(TranslationProtocol::ChatCompletions, L"English", L"Academic English") == L"Academic English",
          "Use language codes with conventional translation and complete style requests with language models");
    for (const std::string_view field : {"\"captureRadiusPercent\": ", "\"pinGlowPercent\": "}) {
        const auto number_start = plain.find(field) + field.size();
        for (const std::string_view invalid : {"-1", "101", "70.5"}) {
            auto broken = plain;
            broken.replace(number_start, 2, invalid);
            check(!decode_preferences(broken, PreferencesScope::Portable, target) && target.capture_radius_percent == 0 &&
                  target.pin_glow_percent == default_pin_glow, "Invalid percentages leave the existing preferences intact");
        }
    }
    for (const std::string_view field : {"\"captureHistoryLimit\": ", "\"notificationTenths\": "}) {
        auto broken = plain;
        const auto number_start = broken.find(field) + field.size();
        broken.replace(number_start, 2, "301");
        check(!decode_preferences(broken, PreferencesScope::Portable, target) &&
            target.capture_history_limit == 80 && target.notification_tenths == 15,
            "Invalid capture behavior settings leave the active preferences intact");
    }
    for (const auto field : {"ocrAutoLines", "ocrAutoCharacters", "ocrAutoTable", "ocrAutoLargeRegion"}) {
        auto broken = plain;
        const auto prefix = std::string("  \"") + field + "\": ";
        const auto field_start = broken.find(prefix);
        check(field_start != broken.npos, "Export the OCR auto review property");
        const auto first = field_start + prefix.size();
        broken.replace(first, broken.find(',', first) - first, "10001");
        check(!decode_preferences(broken, PreferencesScope::Portable, target) && target.ocr_auto_review == source.ocr_auto_review,
              "Reject invalid OCR auto review values as an atomic import");
    }
    constexpr std::string_view canvas_field = "\"canvasKeys\": ";
    const auto canvas_start = plain.find(canvas_field) + canvas_field.size();
    const auto canvas_end = plain.find(']', canvas_start) + 1;
    for (const std::string_view invalid : {"null", "true", "[]", "[65.5]", "[999]"}) {
        auto broken = plain;
        broken.replace(canvas_start, canvas_end - canvas_start, invalid);
        check(!decode_preferences(broken, PreferencesScope::Portable, target) && target.canvas_keys == current_canvas_keys,
            "Reject invalid canvas keys without changing the current bindings");
    }
    auto old_canvas = plain;
    const auto inspection_start = old_canvas.find(",\n  \"inspectionKeys\": ");
    old_canvas.erase(inspection_start, old_canvas.rfind("\n}") - inspection_start);
    old_canvas.replace(canvas_start + 1, 2, std::to_string('O'));
    Preferences migrated;
    check(decode_preferences(old_canvas, PreferencesScope::Portable, migrated) &&
        canvas_action(migrated.canvas_keys, 'O') == CanvasAction::Copy &&
        valid_canvas_keys(migrated.canvas_keys) && migrated.canvas_keys[canvas_index(CanvasAction::ToggleMagnifier)] != 'O',
        "Older canvas backups retain custom keys when adding the pixel inspection actions");
    auto duplicate = plain;
    duplicate.replace(canvas_start + 1, 2, std::to_string(source.canvas_keys[canvas_index(CanvasAction::Save)]));
    check(!decode_preferences(duplicate, PreferencesScope::Portable, target) && target.canvas_keys == current_canvas_keys,
        "A duplicated key in imported preferences is rejected transactionally");
    auto invalid_opacity = plain;
    const auto opacity = invalid_opacity.find("\"watermarkOpacity\": 63") + std::string_view("\"watermarkOpacity\": ").size();
    invalid_opacity.replace(opacity, 2, "14");
    check(!decode_preferences(invalid_opacity, PreferencesScope::Portable, target) && target.watermark_preset == WatermarkPreset{},
        "An invalid watermark opacity cannot partially apply the preferences");
    for (const std::string_view invalid : {"null", "true", "-1", "3", "1.5", "\"1\""}) {
        auto broken = plain;
        broken.replace(broken.find(shelf_field) + shelf_field.find('1'), 1, invalid);
        check(!decode_preferences(broken, PreferencesScope::Portable, target) && target.shelf_trigger == ShelfTrigger::Manual,
            "Reject a present but invalid shelf mode without applying preferences");
    }
    auto malformed = plain;
    const auto version = malformed.find("\"version\": 1");
    malformed.replace(version, std::string_view("\"version\": 1").size(), "\"version\": 999");
    check(!decode_preferences(malformed, PreferencesScope::Portable, target), "Reject unknown settings versions");
    malformed = plain;
    malformed.replace(malformed.find("\"delaySeconds\": 42"), std::string_view("\"delaySeconds\": 42").size(), "\"delaySeconds\": 0");
    check(!decode_preferences(malformed, PreferencesScope::Portable, target) && target.delay_seconds == 42,
        "Malformed late fields cannot apply an earlier subset of preferences");
    check(!decode_preferences("{}", PreferencesScope::Portable, target) &&
          !decode_preferences(std::string(preferences_file_limit + 1, ' '), PreferencesScope::Portable, target) &&
          !decode_preferences("{\"format\":\"WSnip preferences\"", PreferencesScope::Portable, target),
        "Reject foreign, oversized and truncated documents");
    source.watermark.assign(121, L'x');
    check(!export_preferences_file(file, source), "Don't replace a good backup with invalid preferences");
    check(import_preferences_file(file, target) && target.watermark != source.watermark, "A failed write retains the existing backup");
    source.watermark = L"更新";
    check(export_preferences_file(file, source) && import_preferences_file(file, target) && target.watermark == source.watermark,
        "Replace the previous backup atomically with a valid export");
    check(std::distance(std::filesystem::directory_iterator(scratch.path), std::filesystem::directory_iterator{}) == 1,
        "The export leaves no temporary files");
}

void format_preferences() {
    std::array<BYTE, 256> state{};
    state[VK_CAPITAL] = 1; // A toggled key is not a held key.
    state[VK_SHIFT] = state[VK_RSHIFT] = 0x80;
    check(plain_canvas_shift(state), "A single Shift tap works with Caps Lock on");
    for (const auto key : {VK_LSHIFT, VK_F24, VK_TAB, VK_MENU, VK_CONTROL, VK_LBUTTON}) {
        state[key] = 0x80;
        check(!plain_canvas_shift(state), "A previously held key suppresses the Shift color shortcut");
        state[key] = 0;
    }
    Preferences prefs;
    prefs.load();
    prefs.delay_seconds = 38;
    prefs.recording_defaults = {GifRecordingPreset::Crisp, RecordingQuality::Original, RecordingFrameRate::Display};
    check(prefs.remember_inspection_color_format(ColorFormat::Hsl) && prefs.remember_recording_format(RecordingFormat::Gif),
          "Save picker choices with the current tray settings");
    Preferences loaded;
    loaded.load();
    check(loaded.recording_defaults == prefs.recording_defaults, "Reopen independent GIF, MP4 and rate defaults");
    check(loaded.inspection_color_format == ColorFormat::Hsl && loaded.recording_format == RecordingFormat::Gif && loaded.delay_seconds == 38,
          "Reopen both format choices after loading the registry");
    for (const auto scope : {PreferencesScope::Local, PreferencesScope::Portable}) {
        for (const auto color : {ColorFormat::Hex, ColorFormat::Rgb, ColorFormat::Hsl, ColorFormat::Hsv}) {
            for (const auto recording : {RecordingFormat::Gif, RecordingFormat::Mp4}) {
                prefs.inspection_color_format = color;
                prefs.recording_format = recording;
                check(decode_preferences(encode_preferences(prefs, scope), scope, loaded) && loaded.inspection_color_format == color &&
                      loaded.recording_format == recording, "Round-trip each color and recording format");
            }
        }
        for (int gif = 0; gif < 3; ++gif) {
            for (int mp4 = 0; mp4 < 3; ++mp4) {
                for (int rate = 0; rate < 3; ++rate) {
                    prefs.recording_defaults = {static_cast<GifRecordingPreset>(gif), static_cast<RecordingQuality>(mp4),
                                                static_cast<RecordingFrameRate>(rate)};
                    loaded.recording_defaults = {};
                    check(decode_preferences(encode_preferences(prefs, scope), scope, loaded) &&
                          loaded.recording_defaults == prefs.recording_defaults, "Round-trip every recording setting combination");
                }
            }
        }
        const auto encoded = encode_preferences(prefs, scope);
        auto older = encoded;
        for (const std::string_view field : {"inspectionColorFormat", "recordingFormat", "gifRecordingPreset", "mp4Quality", "mp4Rate"}) {
            const auto key = std::string("  \"") + std::string(field) + "\": ";
            const auto start = older.find(key);
            check(start != older.npos, "Include the format in the settings file");
            older.erase(start, older.find('\n', start) + 1 - start);
            const auto value = encoded.find(key) + key.size();
            for (const auto invalid : {"-1", "4", "0.5", "false", "null", "\"1\""}) {
                auto broken = encoded;
                broken.replace(value, 1, invalid);
                const auto previous = encode_preferences(loaded, scope);
                check(!decode_preferences(broken, scope, loaded) && encode_preferences(loaded, scope) == previous,
                      "Invalid or mistyped format rejects the entire import");
            }
            if (field == "recordingFormat") {
                auto broken = encoded;
                broken.replace(value, 1, "2");
                check(!decode_preferences(broken, scope, loaded), "Recording has exactly two formats");
            } else if (field != "inspectionColorFormat") {
                auto broken = encoded;
                broken.replace(value, 1, "3");
                check(!decode_preferences(broken, scope, loaded), "Only the three settings presets are portable");
            }
        }
        loaded.inspection_color_format = ColorFormat::Rgb;
        loaded.recording_format = RecordingFormat::Gif;
        loaded.recording_defaults = prefs.recording_defaults;
        check(decode_preferences(older, scope, loaded), "Read settings from before picker memory");
        check(loaded.recording_defaults == (scope == PreferencesScope::Local ? RecordingDefaults{} : prefs.recording_defaults),
              "Legacy profiles initialize defaults and old portable backups preserve the destination defaults");
        check(loaded.inspection_color_format == (scope == PreferencesScope::Local ? ColorFormat::Hex : ColorFormat::Rgb) &&
              loaded.recording_format == (scope == PreferencesScope::Local ? RecordingFormat::Mp4 : RecordingFormat::Gif),
              "Migrate old installations and preserve destination choices on portable import");
    }
    prefs.load();
    prefs.watermark.assign(watermark_text_limit + 1, L'x'); // Force a rejected snapshot.
    check(!prefs.remember_inspection_color_format(ColorFormat::Rgb) && !prefs.remember_recording_format(RecordingFormat::Mp4) &&
          prefs.inspection_color_format == ColorFormat::Hsl && prefs.recording_format == RecordingFormat::Gif,
          "Roll back both picker choices when saving fails");
    loaded.load();
    check(loaded.inspection_color_format == ColorFormat::Hsl && loaded.recording_format == RecordingFormat::Gif && loaded.delay_seconds == 38,
          "A failed picker write preserves the prior registry record and unrelated settings");
}

void registry_round_trip() {
    Preferences first_install;
    first_install.load();
    check(first_install.recording_format == RecordingFormat::Gif && first_install.inspection_color_format == ColorFormat::Hex,
          "A fresh profile opens on GIF and HEX");
    HKEY legacy{};
    check(RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\WSnip", 0, nullptr, 0, KEY_SET_VALUE, nullptr, &legacy, nullptr) == ERROR_SUCCESS,
        "Create the prior registry shape");
    const DWORD old_width = 11, old_color = 0xff998844, old_arrow = 2;
    for (const auto& [name, value] : {std::pair{L"AnnotationThickness", old_width}, std::pair{L"AnnotationColor", old_color},
                                     std::pair{L"AnnotationArrowStyle", old_arrow}})
        check(RegSetValueExW(legacy, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value)) == ERROR_SUCCESS,
              "Write pre-migration annotation values");
    const DWORD delay = 16;
    const wchar_t folder[] = LR"(C:\previous-folder)";
    const auto write_delay = RegSetValueExW(legacy, L"DelaySeconds", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&delay), sizeof(delay));
    const auto write_folder = RegSetValueExW(legacy, L"SaveFolder", 0, REG_SZ, reinterpret_cast<const BYTE*>(folder), sizeof(folder));
    RegCloseKey(legacy);
    check(write_delay == ERROR_SUCCESS && write_folder == ERROR_SUCCESS, "Store legacy values");
    check(!checks_for_updates_on_open(), "Automatic release checks are off in a fresh profile");
    check(set_checks_for_updates_on_open(true) && checks_for_updates_on_open(), "Store the update opt-in locally");
    Preferences prefs;
    prefs.load();
    check(prefs.delay_seconds == 16 && prefs.folder == folder && prefs.canvas_keys == default_canvas_keys &&
          prefs.recording_format == RecordingFormat::Mp4, "An existing installation keeps its legacy recording default on upgrade");
    check(prefs.annotations.stroke.thickness == 11 && prefs.annotations.text_step == 11 && prefs.annotations.mask_step == 11 &&
          prefs.annotations.stroke.selected_color == old_color && prefs.annotations.stroke.arrow_style == wsnip::ArrowStyle::OpenV,
          "Migrate a shared size, a picked color and a saved arrow style");
    auto defaults = prefs.annotations;
    defaults.stroke.thickness = 2;
    defaults.stroke.polyline = true;
    defaults.mask_step = 14;
    defaults.select(wsnip::Tool::Line);
    check(prefs.remember_annotations(defaults), "Persist the changed defaults");
    Preferences migrated;
    migrated.load();
    check(migrated.annotations == defaults && migrated.annotations.text_step == 11, "A changed stroke does not affect the migrated text size");
    for (const auto scope : {PreferencesScope::Local, PreferencesScope::Portable}) {
        auto bad_group = encode_preferences(prefs, scope);
        const auto field = bad_group.find(R"("annotationBrushTool": 4)");
        check(field != std::string::npos, "Include grouped tools in both preference scopes");
        bad_group.replace(field, sizeof(R"("annotationBrushTool": 4)") - 1, R"("annotationBrushTool": 1)");
        check(!decode_preferences(bad_group, scope, migrated) && migrated.annotations == defaults,
              "Reject a shape in the brush group without changing saved styles");
    }
    prefs.delay_seconds = 27;
    prefs.folder = LR"(C:\new-folder)";
    record_save_folder(prefs.recent_save_folders, LR"(C:\recent-only)");
    prefs.hotkeys[4] = {MOD_SHIFT | MOD_CONTROL, VK_F24};
    bind_canvas_key(prefs.canvas_keys, CanvasAction::Translate, VK_OEM_COMMA);
    prefs.shelf_trigger = ShelfTrigger::Always;
    prefs.capture_history_limit = 0;
    prefs.notification_tenths = 0;
    prefs.ocr_auto_review = {7, 0, false, true};
    prefs.default_ocr_engine = L"{B38A2C17-1A63-4CBD-9554-104A6BE7D63A}";
    prefs.default_formula_engine = L"mathpix";
    prefs.formula_wrap = FormulaWrap::DisplayBrackets;
    prefs.watermark_preset = {WatermarkMode::Tiled, 69, 54, true};
    check(prefs.save(), "Persist a complete settings snapshot");
    Preferences reloaded;
    reloaded.load();
    check(reloaded.delay_seconds == 27 && reloaded.folder == prefs.folder && reloaded.hotkeys == prefs.hotkeys &&
        reloaded.recent_save_folders == prefs.recent_save_folders &&
        reloaded.shelf_trigger == ShelfTrigger::Always && reloaded.watermark_preset == prefs.watermark_preset &&
        reloaded.canvas_keys == prefs.canvas_keys && reloaded.capture_history_limit == 0 && reloaded.notification_tenths == 0 &&
        reloaded.ocr_auto_review == prefs.ocr_auto_review && reloaded.default_ocr_engine == prefs.default_ocr_engine &&
        reloaded.default_formula_engine == prefs.default_formula_engine && reloaded.formula_wrap == prefs.formula_wrap,
        "Current settings are restored as a unit, with local directory preserved");
    auto wrong_vendor = encode_preferences(prefs, PreferencesScope::Local);
    const auto formula_engine = wrong_vendor.find("mathpix");
    check(formula_engine != wrong_vendor.npos, "Include the selected formula service in local preferences");
    wrong_vendor.replace(formula_engine, 7, "tencent");
    check(!decode_preferences(wrong_vendor, PreferencesScope::Local, reloaded) && reloaded.default_formula_engine == L"mathpix",
          "A text-only cloud service is rejected as a formula default");
    reloaded.language = Language::English;
    check(checks_for_updates_on_open() && set_checks_for_updates_on_open(false) && !checks_for_updates_on_open(),
        "Saving ordinary preferences preserves the independent network opt-in");
    const auto report = build_diagnostic_report(reloaded, {});
    check(report.find(L"App architecture:") != report.npos && report.find(L"Windows:") != report.npos && report.find(L"Displays:") != report.npos &&
        report.find(L"GDI objects:") != report.npos && report.find(L"new-folder") == report.npos &&
        report.find(L"recent-only") == report.npos, "Diagnostics omit the default and recent save directories");
    reloaded.language = Language::Chinese;
    const auto chinese_report = build_diagnostic_report(reloaded, {});
    check(chinese_report.starts_with(L"WSnip 诊断报告") && chinese_report.find(L"显示器：") != chinese_report.npos &&
          chinese_report.find(L"new-folder") == chinese_report.npos, "Diagnostics also localize the complete report");
}

void application_rules() {
    constexpr auto index = static_cast<size_t>(Shortcut::Translation);
    Preferences hints;
    hints.language = Language::English;
    hints.hotkeys[index] = {MOD_ALT, VK_F8};
    HotkeyRegistrations bindings{};
    check(selection_bar_help(hints, bindings).find(L"tray") != std::wstring::npos, "Do not suggest a conflicting shortcut");
    bindings[index] = true;
    check(selection_bar_help(hints, bindings).find(L"Alt+F8") != std::wstring::npos, "Display the active translation shortcut");
    hints.hotkeys_enabled = false;
    check(selection_bar_help(hints, bindings).find(L"tray") != std::wstring::npos, "Paused shortcuts use the tray entry");
    hints.hotkeys_enabled = true;
    hints.language = Language::Chinese;
    hints.hotkeys[index] = {MOD_CONTROL, 'C', true};
    check(selection_bar_help(hints, bindings).find(L"托盘") != std::wstring::npos, "A user's own Copy cannot verify a menu copy");
    hints.hotkeys[index] = {};
    check(selection_bar_help(hints, bindings).find(L"托盘") != std::wstring::npos, "Unassigned text translation uses the tray");
    const auto app = selection_app_from_path(LR"(C:\Apps\Editor.exe)");
    const auto same = selection_app_from_path(LR"(c:\APPS\editor.EXE)");
    const auto other = selection_app_from_path(LR"(C:\Other\Editor.exe)");
    check(app && same && other && app->id == same->id && app->id != other->id &&
          app->name == L"Editor" && app->id.find(L"Editor") == std::wstring::npos,
          "Rules bind to a normalized installation identity and keep the display name separate");
    check(!selection_app_from_path(L"Editor.exe") && !selection_app_from_path(LR"(C:\Apps\KeePassXC.exe)") &&
          !selection_app_from_path(LR"(\\server\Apps\Editor.exe)"), "Do not grant rules to private, ambiguous or network identities");
    check(selection_rule(*app) == SelectionRule::Unknown && take_selection_suggestion(*app) &&
          !take_selection_suggestion(*same) && selection_rule(*same) == SelectionRule::Disabled,
          "Showing or dismissing a one-time recommendation never authorizes copy");
    check(set_selection_rule(*app, true) && selection_rule(*same) == SelectionRule::Enabled &&
          selection_rule(*other) == SelectionRule::Unknown, "Enabling is isolated from another app with the same filename");
    Preferences prefs;
    prefs.load();
    const auto portable = encode_preferences(prefs, PreferencesScope::Portable);
    check(!portable.empty() && portable.find(utf8_from_wide(app->id)) == std::string::npos &&
          portable.find("SelectionApps") == std::string::npos, "Per-installation decisions are never exported");
    check(set_selection_rule(*same, false) && selection_rule(*app) == SelectionRule::Disabled &&
          !take_selection_suggestion(*app), "Undo revokes permission without repeating the offer");
}

void result_window_pins() {
    using Kind = ResultWindowKind;
    check(!result_window_pinned(Kind::Ocr) && result_window_pinned(Kind::Formula) &&
          !result_window_pinned(Kind::TextTranslation), "Missing pin settings use the per-window defaults");
    check(set_result_window_pinned(Kind::Ocr, true) && set_result_window_pinned(Kind::Formula, false),
          "Save each result window's pin state");
    check(result_window_pinned(Kind::Ocr) && !result_window_pinned(Kind::Formula) &&
          !result_window_pinned(Kind::TextTranslation), "Pin settings are independent");
    Preferences current;
    current.load();
    check(current.save() && set_result_window_pinned(Kind::TextTranslation, true) &&
          set_result_window_pinned(Kind::Ocr, false), "Change pins alongside the existing preferences record");
    check(!result_window_pinned(Kind::Ocr) && !result_window_pinned(Kind::Formula) &&
          result_window_pinned(Kind::TextTranslation), "Preference saves preserve the latest window pin states");
}

void result_editor_font_sizes() {
    using Kind = ResultWindowKind;
    for (const auto kind : {Kind::Ocr, Kind::Formula, Kind::TextTranslation})
        check(result_editor_font_size(kind) == default_result_editor_size, "Default to the existing editor font for old preferences");
    check(set_result_editor_font_size(Kind::Ocr, 19) && set_result_editor_font_size(Kind::Formula, 24) &&
          set_result_editor_font_size(Kind::TextTranslation, 22), "Save sizes independently for each kind of result");
    check(!set_result_editor_font_size(Kind::Ocr, 10) && !set_result_editor_font_size(Kind::TextTranslation, 23),
          "Reject sizes outside the editable range");
    check(result_editor_font_size(Kind::Ocr) == 19 && result_editor_font_size(Kind::Formula) == 24 &&
          result_editor_font_size(Kind::TextTranslation) == 22, "Keep each valid size and leave prior settings intact on failure");
}

void result_window_frames() {
    using Kind = ResultWindowKind;
    const ResultWindowFrame saved{{-835, 141, 4, 720}, 120};
    check(!load_result_window_frame(Kind::Ocr) && save_result_window_frame(Kind::Ocr, saved) &&
          load_result_window_frame(Kind::Ocr) == saved && !load_result_window_frame(Kind::TextTranslation),
          "Restore only the selected result window's saved geometry");
    check(!save_result_window_frame(Kind::Ocr, {{10, 10, 9, 20}, 96}) &&
          !save_result_window_frame(Kind::Ocr, {saved.bounds, 0}) && load_result_window_frame(Kind::Ocr) == saved,
          "Invalid geometry leaves the prior window frame available");
}

void shortcut_transaction() {
    if (!GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0)) return;
    struct Window { HWND hwnd; ~Window() { if (hwnd) DestroyWindow(hwnd); } } owner{
        CreateWindowExW(0, L"STATIC", L"WSnip test", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr)};
    check(owner.hwnd != nullptr, "Create shortcut test host");
    constexpr int first_id = 2210;
    constexpr Hotkey one{MOD_CONTROL | MOD_SHIFT, VK_F21}, two{MOD_CONTROL | MOD_SHIFT, VK_F22}, taken{MOD_CONTROL | MOD_SHIFT, VK_F23};
    check(RegisterHotKey(owner.hwnd, first_id, one.modifiers | MOD_NOREPEAT, one.key) &&
          RegisterHotKey(owner.hwnd, first_id + 1, two.modifiers | MOD_NOREPEAT, two.key) &&
          RegisterHotKey(owner.hwnd, first_id + 20, taken.modifiers | MOD_NOREPEAT, taken.key), "Bind isolated native shortcuts");
    Preferences current;
    current.hotkeys.fill({});
    current.hotkeys[0] = one;
    current.hotkeys[1] = two;
    HotkeyRegistrations registered{true, true};
    auto swap = current;
    swap.hotkeys[0] = two;
    swap.hotkeys[1] = one;
    check(apply_preferences(owner.hwnd, first_id, registered, current, swap).outcome == ApplyPreferences::Saved && current.hotkeys == swap.hotkeys,
        "An import swaps two active key chords without a false conflict");
    auto conflict = current;
    conflict.hotkeys[0] = one;
    const auto duplicate = apply_preferences(owner.hwnd, first_id, registered, current, conflict);
    check(duplicate.outcome == ApplyPreferences::ShortcutConflict && duplicate.blocked_shortcut == 0 &&
          current.hotkeys == swap.hotkeys && registered[0] && registered[1], "Reject a duplicate binding before releasing any registration");
    conflict.hotkeys[0] = {MOD_CONTROL | MOD_SHIFT, VK_F24};
    conflict.hotkeys[1] = taken;
    conflict.delay_seconds = 58;
    const auto failure = apply_preferences(owner.hwnd, first_id, registered, current, conflict);
    check(failure.outcome == ApplyPreferences::ShortcutConflict && failure.blocked_shortcut == 1 &&
          current.hotkeys == swap.hotkeys && current.delay_seconds != 58 && registered[0] && registered[1],
        "A conflict partway through a preset identifies the blocked action and restores prior bindings");
    auto invalid = current;
    invalid.hotkeys[0] = {MOD_CONTROL | MOD_SHIFT, VK_F24};
    invalid.watermark.assign(121, L'x');
    check(apply_preferences(owner.hwnd, first_id, registered, current, invalid).outcome == ApplyPreferences::SaveFailed &&
          current.hotkeys == swap.hotkeys && registered[0] && registered[1], "A persistence failure restores the prior bindings");
    Preferences reloaded;
    reloaded.load();
    check(reloaded.hotkeys == swap.hotkeys && reloaded.delay_seconds == current.delay_seconds, "Failed imports do not overwrite the saved settings");

    auto paused = current;
    paused.hotkeys_enabled = false;
    check(apply_preferences(owner.hwnd, first_id, registered, current, paused).outcome == ApplyPreferences::Saved &&
          !current.hotkeys_enabled && !registered[0] && !registered[1] && current.hotkeys == swap.hotkeys,
        "Pause releases all registered keys and keeps their assignments");
    check(RegisterHotKey(owner.hwnd, first_id + 21, two.modifiers | MOD_NOREPEAT, two.key) != FALSE,
        "Another registration can take a paused key");
    reloaded.load();
    check(!reloaded.hotkeys_enabled && reloaded.hotkeys == swap.hotkeys, "Pausing survives a restart");
    auto resumed = current;
    resumed.hotkeys_enabled = true;
    check(apply_preferences(owner.hwnd, first_id, registered, current, resumed).outcome == ApplyPreferences::Saved &&
          current.hotkeys_enabled && !registered[0] && registered[1], "Resuming registers the keys that are available");
    check(UnregisterHotKey(owner.hwnd, first_id + 21) != FALSE, "Release the key that was taken during the pause");
    register_missing_hotkeys(owner.hwnd, first_id, current.hotkeys, registered);
    check(registered[0] && registered[1], "Retry recovers a key that was taken while paused");

    current.hotkeys[2] = taken;
    current.hotkeys[3] = two;
    register_missing_hotkeys(owner.hwnd, first_id, current.hotkeys, registered);
    check(shortcut_status(current.hotkeys, registered, 0) == ShortcutStatus::Active &&
          shortcut_status(current.hotkeys, registered, 2) == ShortcutStatus::Unavailable &&
          shortcut_status(current.hotkeys, registered, 3) == ShortcutStatus::Duplicate &&
          shortcut_status(current.hotkeys, registered, 4) == ShortcutStatus::Unassigned, "Distinguish registration failure and duplicate assignments");
    check(UnregisterHotKey(owner.hwnd, first_id + 20) != FALSE, "Release the external registration fixture");
    register_missing_hotkeys(owner.hwnd, first_id, current.hotkeys, registered);
    check(registered[0] && registered[1] && registered[2] && !registered[3], "Retry recovers only newly available bindings");
}

void shelf_geometry() {
    check(shelf_edge_band({0, 0, 1920, 1080}, 96) == wsnip::Rect{565, 0, 1355, 2}, "Center the 100% top-edge hit band over the shelf");
    check(shelf_edge_band({-1280, -912, 0, -192}, 144) == wsnip::Rect{-1000, -912, -280, -909},
        "Use physical pixel coordinates on a display above and left of the primary display at 150%");
    check(shelf_edge_band({0, -10, 220, -9}, 192) == wsnip::Rect{0, -10, 220, -9}, "Clamp the hit band to a small display");
    check(shelf_edge_band({}, 96).empty(), "Handle an empty display");
}

void launch_commands() {
    constexpr std::pair<std::wstring_view, Command> uri_actions[] = {
        {L"WSniP://Capture", Command::Region}, {L"wsnip://fullscreen", Command::Region},
        {L"wsnip://delay", Command::Delay}, {L"wsnip://pin", Command::NewPin}, {L"wsnip://ocr", Command::Ocr},
        {L"wsnip:///SILENT_OCR/", Command::SilentOcr}, {L"wsnip://translate", Command::ScreenshotTranslation},
        {L"wsnip://text-translate", Command::Translation}, {L"wsnip://translate-replace", Command::Translation},
        {L"wsnip://long", Command::Scroll}, {L"wsnip://record", Command::RecordControls},
        {L"wsnip://latex", Command::Formula}, {L"wsnip://shelf", Command::OpenShelf},
        {L"wsnip://settings", Command::Settings}, {L"wsnip://tray", Command::Tray},
    };
    for (const auto& [uri, command] : uri_actions) {
        check(launch_uri(uri) == command, "Resolve a supported URI to its interactive action");
        check(can_forward_launch_command(static_cast<WPARAM>(command)) == (command != Command::Tray),
              "Forward the action to the tray instance unless it is already running in the tray");
    }
    for (const auto uri : {L"msnip://ocr", L"wsnip:/ocr", L"wsnip://", L"wsnip://ocr/pin", L"wsnip://ocr?extra",
                           L"wsnip://ocr%20", L"wsnip://ocr#pin", L"wsnip://settings --fullscreen", L"wsnip://quit",
                           L"wsnip://pin-clipboard", L"wsnip://repeat", L"wsnip://ocr@settings", L"wsnip://ocr\""})
        check(!launch_uri(uri), "Reject a URI that supplies anything beyond a supported action");
    check(has_launch_scheme(L"wSnIp:/bad") && !has_launch_scheme(L"C:\\Pictures\\file.png"),
          "Recognize malformed WSnip URLs without treating them as file paths");
    check(launch_flag(L"--translate") == Command::Translation && launch_flag(L"--translate-image") == Command::ScreenshotTranslation &&
          launch_flag(L"--enter=translate") == Command::ScreenshotTranslation && launch_flag(L"--fullscreen") == Command::Fullscreen &&
          launch_flag(L"--repeat") == Command::Repeat && launch_flag(L"--pin") == Command::NewPin &&
          launch_flag(L"--pin-clipboard") == Command::PastePin &&
          launch_flag(L"--record") == Command::Record && launch_flag(L"--tray") == Command::Tray,
          "Keep the existing CLI actions while accepting MSnip-style aliases");
    check(!can_forward_launch_command(static_cast<WPARAM>(Command::Quit)) &&
          !can_forward_launch_command(static_cast<WPARAM>(Command::DesktopPin)) &&
          !can_forward_launch_command(static_cast<WPARAM>(-1)),
          "Reject internal and out-of-range actions from the launch channel");
}

void protocol_registration() {
    constexpr auto path = L"Software\\Classes\\wsnip";
    constexpr auto commands = L"Software\\Classes\\wsnip\\shell\\open\\command";
    check(set_launch_protocol(false) == ERROR_SUCCESS && set_launch_protocol(true) == ERROR_SUCCESS &&
          set_launch_protocol(true) == ERROR_SUCCESS, "Registration is opt-in and repeatable");
    check(RegGetValueW(HKEY_CURRENT_USER, path, L"URL Protocol", RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS,
          "Register a URL scheme for the current user");
    std::wstring command(32768, L'\0');
    auto bytes = static_cast<DWORD>(command.size() * sizeof(wchar_t));
    check(RegGetValueW(HKEY_CURRENT_USER, commands, nullptr, RRF_RT_REG_SZ, nullptr, command.data(), &bytes) == ERROR_SUCCESS,
          "Register the Shell open command");
    command.resize(bytes / sizeof(wchar_t) - 1);
    check(command == L"\"" + current_executable() + L"\" --open-uri \"%1\"", "Quote both the executable and URI arguments");
    check(set_launch_protocol(false) == ERROR_SUCCESS && set_launch_protocol(false) == ERROR_SUCCESS &&
          RegGetValueW(HKEY_CURRENT_USER, commands, nullptr, RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_FILE_NOT_FOUND,
          "Remove the association and open command without leaving a stale path");

    constexpr wchar_t foreign[] = L"Another handler";
    check(RegSetKeyValueW(HKEY_CURRENT_USER, path, nullptr, REG_SZ, foreign, sizeof(foreign)) == ERROR_SUCCESS,
          "Create an association not owned by WSnip");
    check(set_launch_protocol(true) == ERROR_ALREADY_EXISTS && set_launch_protocol(false) == ERROR_ALREADY_EXISTS,
          "Keep an association that WSnip did not create");
    wchar_t stored[std::size(foreign)]{};
    bytes = sizeof(stored);
    check(RegGetValueW(HKEY_CURRENT_USER, path, nullptr, RRF_RT_REG_SZ, nullptr, stored, &bytes) == ERROR_SUCCESS &&
          std::wstring_view{stored} == foreign, "Both conflicting operations leave the other association intact");
}
} // namespace

int main() {
    try {
        file_round_trip();
        Registry registry;
        registry.redirect();
        registry_round_trip();
        application_rules();
        selection_prompt_tests();
        format_preferences();
        result_window_pins();
        result_window_frames();
        result_editor_font_sizes();
        shelf_geometry();
        shortcut_transaction();
        launch_commands();
        protocol_registration();
        std::cout << "Preference portability, persistence, diagnostics and URI launch passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
