#include "win/preferences_format.hpp"
#include "win/translation_direction.hpp"

#include "win/ocr_engine_options.hpp"
#include "win/service_json.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <span>
#include <utility>

namespace wsnip::win {
namespace {
constexpr auto format_name = L"WSnip preferences";
constexpr double format_version = 1;
constexpr DWORD max_hotkey = (static_cast<DWORD>(hotkey_modifiers | hotkey_double_tap_flag) << 16) | DoubleTapCombo::modifier_only_vk;
constexpr size_t speech_voice_limit = 256;

std::string utf8(std::wstring_view text) {
    if (text.empty()) return {};
    const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (!length) return {};
    std::string result(length, '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), result.data(), length, nullptr, nullptr)) return {};
    return result;
}

bool valid_string(std::wstring_view text, size_t limit) {
    return text.size() <= limit && text.find(L'\0') == text.npos &&
        (text.empty() || !utf8(text).empty());
}

struct JsonWriter {
    std::string bytes = "{\n  \"format\": \"WSnip preferences\",\n  \"version\": 1";

    void field(std::string_view name) {
        bytes += ",\n  \"";
        bytes += name;
        bytes += "\": ";
    }
    void boolean(std::string_view name, bool value) {
        field(name);
        bytes += value ? "true" : "false";
    }
    template<class Number>
    void number(std::string_view name, Number value) {
        field(name);
        bytes += std::to_string(static_cast<int>(value));
    }
    void string(std::string_view name, std::wstring_view value) {
        field(name);
        bytes += '"';
        constexpr auto hex = "0123456789abcdef";
        for (const unsigned char ch : utf8(value)) {
            if (ch == '"' || ch == '\\') { bytes += '\\'; bytes += static_cast<char>(ch); }
            else if (ch >= 0x20) bytes += static_cast<char>(ch);
            else { bytes += "\\u00"; bytes += hex[ch >> 4]; bytes += hex[ch & 15]; }
        }
        bytes += '"';
    }
};

struct JsonReader {
    json::IJsonObject& value;

    template<class Number>
    bool number(const wchar_t* name, int minimum, int maximum, Number& output) const {
        const HString key(name);
        double raw{};
        if (FAILED(value.GetNamedNumber(key.value, &raw)) || raw < minimum || raw > maximum || std::floor(raw) != raw) return false;
        output = static_cast<Number>(static_cast<int>(raw));
        return true;
    }
    bool boolean(const wchar_t* name, bool& output) const {
        const HString key(name);
        ::boolean raw{};
        if (FAILED(value.GetNamedBoolean(key.value, &raw))) return false;
        output = raw != 0;
        return true;
    }
    bool string(const wchar_t* name, size_t limit, std::wstring& output) const {
        const HString key(name);
        HString raw;
        if (FAILED(value.GetNamedString(key.value, &raw.value))) return false;
        auto decoded = raw.str();
        if (!valid_string(decoded, limit)) return false;
        output = std::move(decoded);
        return true;
    }
};

void write_hotkeys(JsonWriter& output, std::string_view name, std::span<const Hotkey> keys) {
    output.field(name);
    output.bytes += '[';
    for (size_t i = 0; i < keys.size(); ++i) {
        if (i) output.bytes += ", ";
        const UINT mods = keys[i].modifiers | (keys[i].double_tap ? hotkey_double_tap_flag : 0u);
        const DWORD packed = (static_cast<DWORD>(mods) << 16) | (keys[i].key & 0xFFFFu);
        output.bytes += std::to_string(packed);
    }
    output.bytes += ']';
}

void write_canvas_keys(JsonWriter& output, std::string_view field, std::span<const UINT> keys) {
    output.field(field);
    output.bytes += '[';
    for (size_t i = 0; i < keys.size(); ++i) {
        if (i) output.bytes += ", ";
        output.bytes += std::to_string(keys[i]);
    }
    output.bytes += ']';
}

bool read_canvas_keys(json::IJsonObject& object, const wchar_t* field, std::span<UINT> keys) {
    const HString name(field);
    ComPtr<json::IJsonArray> array;
    ComPtr<ABI::Windows::Foundation::Collections::IVector<json::IJsonValue*>> values;
    UINT32 length{};
    if (FAILED(object.GetNamedArray(name.value, &array)) || !array || FAILED(array.As(&values)) ||
        FAILED(values->get_Size(&length)) || length != keys.size()) return false;
    for (UINT32 i = 0; i < length; ++i) {
        double key{};
        if (FAILED(array->GetNumberAt(i, &key)) || key < 0 || key > 255 || std::floor(key) != key) return false;
        keys[i] = static_cast<UINT>(key);
    }
    return true;
}

// Preserve earlier canvas bindings and fill any inspection key they now occupy.
void reconcile_inspection_keys(CanvasKeys& keys) {
    for (size_t i = legacy_canvas_key_count; i < keys.size(); ++i) {
        if (canvas_action(keys, keys[i]) != static_cast<CanvasAction>(i)) keys[i] = 0;
    }
    for (size_t i = legacy_canvas_key_count; i < keys.size(); ++i) {
        if (keys[i]) continue;
        for (UINT key = 'A'; key <= 255; ++key) {
            if (accepts_canvas_key(key) && !canvas_action(keys, key)) {
                keys[i] = key;
                break;
            }
        }
    }
}

bool read_hotkeys(json::IJsonObject& object, const wchar_t* field, std::span<Hotkey> keys) {
    const HString name(field);
    ComPtr<json::IJsonArray> hotkeys;
    ComPtr<ABI::Windows::Foundation::Collections::IVector<json::IJsonValue*>> values;
    UINT32 length{};
    // Older portable files can predate newly added actions. Keep their current shortcuts.
    if (FAILED(object.GetNamedArray(name.value, &hotkeys)) || !hotkeys || FAILED(hotkeys.As(&values)) ||
        FAILED(values->get_Size(&length)) || length == 0 || length > keys.size()) return false;
    for (UINT32 i = 0; i < length; ++i) {
        double raw{};
        if (FAILED(hotkeys->GetNumberAt(i, &raw)) || raw < 0 || raw > max_hotkey || std::floor(raw) != raw) return false;
        const auto packed = static_cast<DWORD>(raw);
        const auto raw_modifiers = HIWORD(packed);
        const bool is_double = (raw_modifiers & hotkey_double_tap_flag) != 0;
        const auto modifiers = raw_modifiers & ~hotkey_double_tap_flag;
        const auto key = LOWORD(packed);
        if ((modifiers & ~hotkey_modifiers) != 0) return false;
        if (key == DoubleTapCombo::modifier_only_vk) {
            if (!is_double || (modifiers != MOD_CONTROL && modifiers != MOD_ALT && modifiers != MOD_SHIFT)) return false;
            keys[i] = Hotkey{modifiers, key, true};
        } else {
            if (key > 255 || (!key && is_double)) return false;
            keys[i] = key ? Hotkey{modifiers, key, is_double} : Hotkey{};
        }
    }
    return true;
}

void write_selection_actions(JsonWriter& output, std::span<const SelectionActionKind> actions) {
    const auto clean = sanitize_selection_actions(actions);
    output.field("selectionActions");
    output.bytes += '[';
    for (size_t i = 0; i < clean.size(); ++i) {
        if (i) output.bytes += ", ";
        output.bytes += std::to_string(static_cast<int>(clean[i]));
    }
    output.bytes += ']';
}

bool read_selection_actions(json::IJsonObject& object, std::vector<SelectionActionKind>& actions) {
    const HString name(L"selectionActions");
    ComPtr<json::IJsonArray> array;
    ComPtr<ABI::Windows::Foundation::Collections::IVector<json::IJsonValue*>> values;
    UINT32 length{};
    if (FAILED(object.GetNamedArray(name.value, &array)) || !array || FAILED(array.As(&values)) ||
        FAILED(values->get_Size(&length)) || length == 0 || length > static_cast<UINT32>(SelectionActionKind::Count))
        return false;
    std::vector<SelectionActionKind> parsed;
    parsed.reserve(length);
    for (UINT32 i = 0; i < length; ++i) {
        double raw{};
        if (FAILED(array->GetNumberAt(i, &raw)) || raw < 0 || raw >= static_cast<int>(SelectionActionKind::Count) ||
            std::floor(raw) != raw) return false;
        parsed.push_back(static_cast<SelectionActionKind>(static_cast<int>(raw)));
    }
    actions = sanitize_selection_actions(parsed);
    return true;
}
} // namespace

std::string encode_preferences(const Preferences& settings, PreferencesScope scope) {
    if (!settings.annotations.valid() || !capture_tool_choice(settings.capture_tool_id) ||
        settings.formula_wrap < FormulaWrap::Raw || settings.formula_wrap > FormulaWrap::DisplayBrackets ||
        settings.surface_style < SurfaceStyle::Classic || settings.surface_style > SurfaceStyle::Glass ||
        settings.auto_snap_mode < AutoSnapMode::Off || settings.auto_snap_mode > AutoSnapMode::WindowsAndControls ||
        settings.translate_window_position < TranslateWindowPosition::FollowCursor || settings.translate_window_position > TranslateWindowPosition::FixedPosition ||
        settings.selection_search_engine < SelectionSearchEngine::Bing || settings.selection_search_engine >= SelectionSearchEngine::Count ||
        settings.selection_bubble_position < SelectionBubblePosition::Above || settings.selection_bubble_position > SelectionBubblePosition::Below ||
        settings.input_translation_target < 0 || settings.input_translation_target > reverse_last_translation_target ||
        settings.inspection_color_format < ColorFormat::Hex || settings.inspection_color_format > ColorFormat::Hsv ||
        (settings.recording_format != RecordingFormat::Gif && settings.recording_format != RecordingFormat::Mp4) ||
        !settings.recording_defaults.valid() ||
        (!settings.translation_style.empty() && (settings.translation_target <= 0 || settings.translation_target > automatic_translation_target || !valid_translation_style(settings.translation_style))) ||
        (!settings.input_translation_style.empty() && (settings.input_translation_target <= 0 || settings.input_translation_target > automatic_translation_target || !valid_translation_style(settings.input_translation_style))) ||
        settings.capture_radius_percent < 0 || settings.capture_radius_percent > 100 ||
        settings.pin_glow_percent < 0 || settings.pin_glow_percent > 100 ||
        !valid_canvas_keys(settings.canvas_keys) || !valid_string(settings.image_template, image_template_limit) ||
        !valid_string(settings.watermark, watermark_text_limit) ||
        (scope == PreferencesScope::Local && (!valid_string(settings.folder.native(), 32767) ||
         !valid_recognition_engine_key(settings.default_ocr_engine, OcrMode::Text) ||
         !valid_recognition_engine_key(settings.default_formula_engine, OcrMode::Formula)))) return {};
    JsonWriter output;
    output.number("appearance", settings.appearance);
    output.number("surfaceStyle", settings.surface_style);
    output.number("language", settings.language);
    output.boolean("autoSnap", settings.auto_snap_enabled());
    output.number("autoSnapMode", settings.auto_snap_mode);
    output.number("captureTool", settings.capture_tool_id);
    output.boolean("showTrayIcon", settings.show_tray_icon);
    output.boolean("hints", settings.hints);
    output.boolean("captureHistory", settings.capture_history);
    output.number("captureHistoryLimit", settings.capture_history_limit);
    output.number("notificationTenths", settings.notification_tenths);
    output.boolean("adaptiveImageClipboard", settings.adaptive_image_clipboard);
    output.boolean("recordingCursor", settings.recording_cursor);
    output.number("recordingAudioTracks", settings.recording_audio_tracks);
    output.number("inspectionColorFormat", settings.inspection_color_format);
    output.number("recordingFormat", settings.recording_format);
    output.number("gifRecordingPreset", settings.recording_defaults.gif);
    output.number("mp4Quality", settings.recording_defaults.mp4);
    output.number("mp4Rate", settings.recording_defaults.rate);
    output.boolean("saveAt100Percent", settings.save_at_100_percent);
    output.number("ocrPresentation", settings.ocr_presentation);
    output.number("ocrAutoLines", settings.ocr_auto_review.max_silent_lines);
    output.number("ocrAutoCharacters", settings.ocr_auto_review.max_silent_characters);
    output.boolean("ocrAutoTable", settings.ocr_auto_review.open_on_table);
    output.boolean("ocrAutoLargeRegion", settings.ocr_auto_review.open_on_large_region);
    output.number("ocrLanguage", settings.ocr_language);
    output.number("formulaWrap", settings.formula_wrap);
    output.boolean("screenshotTranslationReview", settings.screenshot_translation_review);
    output.boolean("mergeTranslationLineBreaks", settings.merge_translation_line_breaks);
    output.number("translateWindowPosition", settings.translate_window_position);
    output.number("translationTarget", settings.translation_target);
    output.number("inputTranslationTarget", settings.input_translation_target);
    if (!settings.translation_style.empty()) output.string("translationStyle", settings.translation_style);
    if (!settings.input_translation_style.empty()) output.string("inputTranslationStyle", settings.input_translation_style);
    const auto& annotations = settings.annotations;
    output.number("annotationColor", annotations.stroke.selected_color & 0xffffffu);
    output.number("redactionColor", annotations.redaction_color & 0xffffffu);
    output.number("annotationThickness", annotations.stroke.thickness);
    output.number("annotationTextStep", annotations.text_step);
    output.number("annotationMaskStep", annotations.mask_step);
    output.boolean("annotationCapsule", annotations.stroke.capsule);
    output.number("annotationArrowStyle", annotations.stroke.arrow_style);
    output.number("annotationShapeStyle", annotations.stroke.shape_style);
    output.boolean("annotationDashed", annotations.stroke.dashed);
    output.boolean("annotationPolyline", annotations.stroke.polyline);
    // v0.2.3 rejects the entire preferences record if a legacy tool ID is above
    // Eraser. Only emit an extended field for a variant it cannot represent.
    output.number(annotations.last_tool == Tool::SolidRedaction ? "annotationLastToolV2" : "annotationLastTool",
                  annotations.last_tool);
    output.number("annotationShapeTool", annotations.shape);
    output.number("annotationBrushTool", annotations.brush);
    output.number(annotations.mask == Tool::SolidRedaction ? "annotationMaskToolV2" : "annotationMaskTool", annotations.mask);
    output.boolean("selectionBubble", settings.selection_bubble);
    write_selection_actions(output, settings.selection_actions);
    output.number("selectionSearchEngine", settings.selection_search_engine);
    output.number("selectionBubblePosition", settings.selection_bubble_position);
    output.boolean("selectionBubbleCompact", settings.selection_bubble_compact);
    output.number("shelfTrigger", settings.shelf_trigger);
    output.boolean("shelfIncludesRecent", settings.shelf_includes_recent);
    output.number("delaySeconds", settings.delay_seconds);
    output.number("fullscreenAction", settings.fullscreen_action);
    output.number("quickPreview", settings.quick_preview);
    output.number("imageFormat", settings.format);
    output.string("imageTemplate", settings.image_template);
    output.string("watermark", settings.watermark);
    output.number("watermarkMode", settings.watermark_preset.mode);
    output.number("watermarkSizeLevel", settings.watermark_preset.size_level);
    output.number("watermarkOpacity", settings.watermark_preset.opacity);
    output.boolean("watermarkDate", settings.watermark_preset.include_date);
    output.number("captureRadiusPercent", settings.capture_radius_percent);
    output.number("pinGlowPercent", settings.pin_glow_percent);
    if (scope == PreferencesScope::Local) {
        output.string("folder", settings.folder.native());
        for (size_t i = 0; i < settings.recent_save_folders.size(); ++i) {
            const auto& path = settings.recent_save_folders[i];
            if (path.empty()) continue;
            if (!path.is_absolute() || !valid_string(path.native(), 32767)) return {};
            output.string("recentSaveFolder" + std::to_string(i), path.native());
        }
        output.string("defaultOcrEngine", settings.default_ocr_engine);
        output.string("defaultFormulaEngine", settings.default_formula_engine);
        output.boolean("hasSeenQuickTips", settings.has_seen_quick_tips);
        output.string("preferredSpeechVoice", settings.preferred_speech_voice);
    }
    const std::span keys(settings.hotkeys);
    // Keep the original array readable by earlier builds, including after an update rollback.
    write_hotkeys(output, "hotkeys", keys.first<legacy_hotkey_count>());
    write_hotkeys(output, "extraHotkeys", keys.subspan<legacy_hotkey_count>());
    output.boolean("hotkeysEnabled", settings.hotkeys_enabled);
    const std::span canvas(settings.canvas_keys);
    write_canvas_keys(output, "canvasKeys", canvas.first<legacy_canvas_key_count>());
    write_canvas_keys(output, "inspectionKeys", canvas.subspan<legacy_canvas_key_count>());
    output.bytes += "\n}\n";
    return std::move(output.bytes);
}

bool decode_preferences(std::string_view bytes, PreferencesScope scope, Preferences& settings) {
    if (bytes.size() > preferences_file_limit) return false;
    if (bytes.starts_with("\xef\xbb\xbf")) bytes.remove_prefix(3);
    const auto text = wide(bytes);
    if (text.empty() || text.find(L'\0') != text.npos) return false;
    const auto initialized = RoInitialize(RO_INIT_SINGLETHREADED);
    struct Apartment { bool owned; ~Apartment() { if (owned) RoUninitialize(); } } apartment{SUCCEEDED(initialized)};
    if (!apartment.owned && initialized != RPC_E_CHANGED_MODE) return false;
    const auto factory = service_json_factory();
    const auto object = factory ? parse_json_object(*factory.Get(), text) : nullptr;
    if (!object || json_string(*object.Get(), L"format") != format_name) return false;
    const HString version_name(L"version");
    double version{};
    if (FAILED(object->GetNamedNumber(version_name.value, &version)) || version != format_version) return false;
    const JsonReader input{*object.Get()};
    Preferences draft = settings;
    bool legacy_auto_snap{true};
    if (!input.number(L"appearance", 0, static_cast<int>(Appearance::Dark), draft.appearance) ||
        !input.number(L"language", 0, static_cast<int>(Language::English), draft.language) ||
        !input.boolean(L"autoSnap", legacy_auto_snap) ||
        !input.boolean(L"hints", draft.hints) ||
        !input.boolean(L"captureHistory", draft.capture_history) ||
        !input.boolean(L"adaptiveImageClipboard", draft.adaptive_image_clipboard) ||
        !input.boolean(L"recordingCursor", draft.recording_cursor) ||
        !input.boolean(L"saveAt100Percent", draft.save_at_100_percent) ||
        !input.number(L"ocrPresentation", 0, static_cast<int>(OcrPresentation::Review), draft.ocr_presentation) ||
        !input.number(L"ocrLanguage", 0, static_cast<int>(OcrLanguage::English), draft.ocr_language) ||
        !input.number(L"inputTranslationTarget", 0, reverse_last_translation_target, draft.input_translation_target) ||
        !input.boolean(L"selectionBubble", draft.selection_bubble) ||
        !input.number(L"delaySeconds", 1, 60, draft.delay_seconds) ||
        !input.number(L"fullscreenAction", 0, static_cast<int>(FullscreenAction::CopyAndSave), draft.fullscreen_action) ||
        !input.number(L"quickPreview", 0, static_cast<int>(QuickPreviewMode::All), draft.quick_preview) ||
        !input.number(L"imageFormat", 0, static_cast<int>(ImageFormat::AVIF), draft.format) ||
        !input.string(L"imageTemplate", image_template_limit, draft.image_template) ||
        !input.string(L"watermark", watermark_text_limit, draft.watermark) ||
        !read_hotkeys(*object.Get(), L"hotkeys", std::span(draft.hotkeys).first<legacy_hotkey_count>())) return false;
    draft.auto_snap_mode = legacy_auto_snap ? AutoSnapMode::WindowsAndControls : AutoSnapMode::Off;
    draft.surface_style = SurfaceStyle::Classic;
    draft.show_tray_icon = true;
    draft.recording_audio_tracks = RecordingAudioTrackMode::Mixed;
    draft.translate_window_position = TranslateWindowPosition::FollowCursor;
    draft.selection_actions = default_selection_actions();
    draft.selection_search_engine = SelectionSearchEngine::Bing;
    draft.selection_bubble_position = SelectionBubblePosition::Above;
    draft.selection_bubble_compact = false;
    using JsonMap = ABI::Windows::Foundation::Collections::IMap<HSTRING, json::IJsonValue*>;
    ComPtr<JsonMap> fields;
    if (FAILED(object.As(&fields))) return false;
    const auto optional = [&](const wchar_t* name, auto read) {
        const HString key(name);
        ::boolean present{};
        return SUCCEEDED(fields->HasKey(key.value, &present)) && (!present || read());
    };
    auto& annotations = draft.annotations;
    auto& stroke = annotations.stroke;
    const auto number = [&](const wchar_t* name, int minimum, int maximum, auto& field) {
        return optional(name, [&] { return input.number(name, minimum, maximum, field); });
    };
    const auto flag = [&](const wchar_t* name, bool& field) {
        return optional(name, [&] { return input.boolean(name, field); });
    };
    // A previous tool in an older profile does not opt the user into drawing.
    draft.capture_tool_id = no_capture_tool;
    if (!number(L"captureTool", INT_MIN, INT_MAX, draft.capture_tool_id)) return false;
    if (!capture_tool_choice(draft.capture_tool_id)) draft.capture_tool_id = no_capture_tool;
    constexpr int last_tool = static_cast<int>(Tool::SolidRedaction);
    if (!number(L"annotationColor", 0, 0xffffff, stroke.selected_color) ||
        !number(L"redactionColor", 0, 0xffffff, annotations.redaction_color) ||
        !number(L"annotationThickness", 1, max_annotation_step(Tool::Line), stroke.thickness) ||
        !number(L"annotationTextStep", 1, max_annotation_step(Tool::Text), annotations.text_step) ||
        !number(L"annotationMaskStep", 1, max_annotation_step(Tool::Mosaic), annotations.mask_step) ||
        !flag(L"annotationCapsule", stroke.capsule) ||
        !number(L"annotationArrowStyle", 0, static_cast<int>(ArrowStyle::Double), stroke.arrow_style) ||
        !number(L"annotationShapeStyle", 0, static_cast<int>(ShapeStyle::Filled), stroke.shape_style) ||
        !flag(L"annotationDashed", stroke.dashed) || !flag(L"annotationPolyline", stroke.polyline) ||
        !number(L"annotationLastTool", 0, last_tool, annotations.last_tool) ||
        !number(L"annotationLastToolV2", 0, last_tool, annotations.last_tool) ||
        !number(L"annotationShapeTool", 1, last_tool, annotations.shape) ||
        !number(L"annotationBrushTool", 1, last_tool, annotations.brush) ||
        !number(L"annotationMaskTool", 1, last_tool, annotations.mask) ||
        !number(L"annotationMaskToolV2", 1, last_tool, annotations.mask)) return false;
    stroke.selected_color |= 0xff000000u;
    annotations.redaction_color |= 0xff000000u;
    if (!annotations.valid()) return false;
    draft.input_translation_style.clear(); // Every supported schema stores the replacement target.
    draft.shelf_trigger = ShelfTrigger::Manual;
    draft.shelf_includes_recent = true;
    draft.capture_radius_percent = 0;
    draft.pin_glow_percent = default_pin_glow;
    // Installed V1 snapshots predate the format picker memory and always opened on MP4.
    // Portable backups with missing fields leave the destination's choices intact.
    if (scope == PreferencesScope::Local) {
        draft.inspection_color_format = ColorFormat::Hex;
        draft.recording_format = RecordingFormat::Mp4;
        draft.recording_defaults = {};
    }
    if (!number(L"gifRecordingPreset", 0, static_cast<int>(GifRecordingPreset::Crisp), draft.recording_defaults.gif) ||
        !number(L"mp4Quality", 0, static_cast<int>(RecordingQuality::Original), draft.recording_defaults.mp4) ||
        !number(L"mp4Rate", 0, static_cast<int>(RecordingFrameRate::Display), draft.recording_defaults.rate)) return false;
    auto& mark = draft.watermark_preset;
    mark = {};
    const std::span canvas(draft.canvas_keys);
    if (!optional(L"canvasKeys", [&] {
            return read_canvas_keys(*object.Get(), L"canvasKeys", canvas.first<legacy_canvas_key_count>());
        })) return false;
    const HString inspection_name(L"inspectionKeys");
    ::boolean has_inspection{};
    if (FAILED(fields->HasKey(inspection_name.value, &has_inspection))) return false;
    if (has_inspection) {
        if (!read_canvas_keys(*object.Get(), L"inspectionKeys", canvas.subspan<legacy_canvas_key_count>())) return false;
    } else reconcile_inspection_keys(draft.canvas_keys);
    if (!valid_canvas_keys(draft.canvas_keys) || !optional(L"hotkeysEnabled", [&] { return input.boolean(L"hotkeysEnabled", draft.hotkeys_enabled); }) ||
        !optional(L"extraHotkeys", [&] {
            return read_hotkeys(*object.Get(), L"extraHotkeys", std::span(draft.hotkeys).subspan<legacy_hotkey_count>());
        }) ||
        !optional(L"inspectionColorFormat", [&] { return input.number(L"inspectionColorFormat", static_cast<int>(ColorFormat::Hex), static_cast<int>(ColorFormat::Hsv), draft.inspection_color_format); }) ||
        !optional(L"recordingFormat", [&] { return input.number(L"recordingFormat", static_cast<int>(RecordingFormat::Mp4), static_cast<int>(RecordingFormat::Gif), draft.recording_format); }) ||
        !optional(L"recordingAudioTracks", [&] { return input.number(L"recordingAudioTracks", 0, static_cast<int>(RecordingAudioTrackMode::SeparateTracks), draft.recording_audio_tracks); }) ||
        !optional(L"shelfTrigger", [&] { return input.number(L"shelfTrigger", 0, static_cast<int>(ShelfTrigger::Always), draft.shelf_trigger); }) ||
        !optional(L"shelfIncludesRecent", [&] { return input.boolean(L"shelfIncludesRecent", draft.shelf_includes_recent); }) ||
        !optional(L"screenshotTranslationReview", [&] { return input.boolean(L"screenshotTranslationReview", draft.screenshot_translation_review); }) ||
        !optional(L"translationTarget", [&] {
            draft.translation_style.clear();
            return input.number(L"translationTarget", 0, automatic_translation_target, draft.translation_target);
        }) ||
        !optional(L"translationStyle", [&] {
            return input.string(L"translationStyle", translation_style_limit, draft.translation_style) &&
                draft.translation_target > 0 && valid_translation_style(draft.translation_style);
        }) ||
        !optional(L"surfaceStyle", [&] {
            return input.number(L"surfaceStyle", 0, static_cast<int>(SurfaceStyle::Glass), draft.surface_style);
        }) ||
        !optional(L"autoSnapMode", [&] {
            return input.number(L"autoSnapMode", 0, static_cast<int>(AutoSnapMode::WindowsAndControls), draft.auto_snap_mode);
        }) ||
        !optional(L"showTrayIcon", [&] { return input.boolean(L"showTrayIcon", draft.show_tray_icon); }) ||
        !optional(L"translateWindowPosition", [&] {
            return input.number(L"translateWindowPosition", 0, static_cast<int>(TranslateWindowPosition::FixedPosition), draft.translate_window_position);
        }) ||
        !optional(L"selectionActions", [&] { return read_selection_actions(*object.Get(), draft.selection_actions); }) ||
        !optional(L"selectionSearchEngine", [&] {
            return input.number(L"selectionSearchEngine", 0, static_cast<int>(SelectionSearchEngine::Count) - 1, draft.selection_search_engine);
        }) ||
        !optional(L"selectionBubblePosition", [&] {
            return input.number(L"selectionBubblePosition", 0, static_cast<int>(SelectionBubblePosition::Below), draft.selection_bubble_position);
        }) ||
        !optional(L"selectionBubbleCompact", [&] {
            return input.boolean(L"selectionBubbleCompact", draft.selection_bubble_compact);
        }) ||
        !optional(L"inputTranslationStyle", [&] {
            return input.string(L"inputTranslationStyle", translation_style_limit, draft.input_translation_style) &&
                draft.input_translation_target > 0 && draft.input_translation_target <= automatic_translation_target &&
                valid_translation_style(draft.input_translation_style);
        }) ||
        !optional(L"mergeTranslationLineBreaks", [&] { return input.boolean(L"mergeTranslationLineBreaks", draft.merge_translation_line_breaks); }) ||
        !optional(L"ocrAutoLines", [&] { return input.number(L"ocrAutoLines", 0, OcrAutoReview::line_limit, draft.ocr_auto_review.max_silent_lines); }) ||
        !optional(L"ocrAutoCharacters", [&] { return input.number(L"ocrAutoCharacters", 0, OcrAutoReview::character_limit, draft.ocr_auto_review.max_silent_characters); }) ||
        !optional(L"ocrAutoTable", [&] { return input.boolean(L"ocrAutoTable", draft.ocr_auto_review.open_on_table); }) ||
        !optional(L"ocrAutoLargeRegion", [&] { return input.boolean(L"ocrAutoLargeRegion", draft.ocr_auto_review.open_on_large_region); }) ||
        !optional(L"formulaWrap", [&] {
            return input.number(L"formulaWrap", 0, static_cast<int>(FormulaWrap::DisplayBrackets), draft.formula_wrap);
        }) ||
        !optional(L"captureHistoryLimit", [&] { return input.number(L"captureHistoryLimit", 0, CaptureHistory::maximum, draft.capture_history_limit); }) ||
        !optional(L"notificationTenths", [&] { return input.number(L"notificationTenths", 0, maximum_notification_tenths, draft.notification_tenths); }) ||
        !optional(L"captureRadiusPercent", [&] { return input.number(L"captureRadiusPercent", 0, 100, draft.capture_radius_percent); }) ||
        !optional(L"pinGlowPercent", [&] { return input.number(L"pinGlowPercent", 0, 100, draft.pin_glow_percent); }) ||
        !optional(L"watermarkMode", [&] { return input.number(L"watermarkMode", 0, static_cast<int>(WatermarkMode::Tiled), mark.mode); }) ||
        !optional(L"watermarkSizeLevel", [&] { return input.number(L"watermarkSizeLevel", 1, 100, mark.size_level); }) ||
        !optional(L"watermarkOpacity", [&] { return input.number(L"watermarkOpacity", 15, 100, mark.opacity); }) ||
        !optional(L"watermarkDate", [&] { return input.boolean(L"watermarkDate", mark.include_date); })) return false;
    if (scope == PreferencesScope::Local) {
        std::wstring folder;
        if (!input.string(L"folder", 32767, folder)) return false;
        const std::filesystem::path path(folder);
        if (path.is_absolute()) draft.folder = path;
        draft.recent_save_folders = {};
        for (size_t i = draft.recent_save_folders.size(); i > 0; --i) {
            const auto key = L"recentSaveFolder" + std::to_wstring(i - 1);
            if (!optional(key.c_str(), [&] {
                std::wstring value;
                if (!input.string(key.c_str(), 32767, value)) return false;
                record_save_folder(draft.recent_save_folders, value);
                return true;
            })) return false;
        }
        if (!optional(L"defaultOcrEngine", [&] {
            return input.string(L"defaultOcrEngine", ocr_engine_key_limit, draft.default_ocr_engine) &&
                   valid_recognition_engine_key(draft.default_ocr_engine, OcrMode::Text);
        }) || !optional(L"defaultFormulaEngine", [&] {
            return input.string(L"defaultFormulaEngine", ocr_engine_key_limit, draft.default_formula_engine) &&
                   valid_recognition_engine_key(draft.default_formula_engine, OcrMode::Formula);
        }) || !optional(L"hasSeenQuickTips", [&] {
            return input.boolean(L"hasSeenQuickTips", draft.has_seen_quick_tips);
        }) || !optional(L"preferredSpeechVoice", [&] {
            return input.string(L"preferredSpeechVoice", speech_voice_limit, draft.preferred_speech_voice);
        })) return false;
    }
    if (draft.image_template.empty()) draft.image_template = default_image_template;
    if (draft.watermark.empty()) draft.watermark = L"WSnip";
    settings = std::move(draft);
    return true;
}

} // namespace wsnip::win
