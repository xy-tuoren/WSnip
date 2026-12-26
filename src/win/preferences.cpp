#include "win/preferences.hpp"

#include "win/messages.hpp"
#include "win/preferences_format.hpp"
#include "win/translation_direction.hpp"

#include <utility>

namespace wsnip::win {
namespace {
constexpr auto product_key = L"Software\\WSnip";
constexpr auto current_record = L"PreferencesV1";
constexpr auto startup_key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr std::array result_editor_sizes{L"OcrEditorFontSize", L"FormulaEditorFontSize", L"TextTranslationEditorFontSize"};
constexpr std::array result_pins{L"OcrWindowPinned", L"FormulaWindowPinned", L"TextTranslationPinned"};
constexpr std::array value_names{L"Region", L"Pin", L"Fullscreen", L"Delay", L"LastRegion", L"TogglePins", L"Recording", L"Shelf", L"Translation", L"TranslateReplace"};
static_assert(value_names.size() == legacy_hotkey_count);

DWORD read_number(const wchar_t* name, DWORD fallback) {
    DWORD value{}, bytes = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, product_key, name, RRF_RT_REG_DWORD, nullptr, &value, &bytes) == ERROR_SUCCESS
        ? value : fallback;
}

bool write_number(const wchar_t* name, DWORD value) {
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, product_key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    const auto status = RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(key);
    return status == ERROR_SUCCESS;
}

std::wstring read_string(const wchar_t* name, size_t maximum) {
    DWORD bytes = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, product_key, name, RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS ||
        bytes < sizeof(wchar_t) || bytes > maximum * sizeof(wchar_t)) return {};
    std::wstring value(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, product_key, name, RRF_RT_REG_SZ, nullptr, value.data(), &bytes) != ERROR_SUCCESS)
        return {};
    value.resize(wcslen(value.c_str()));
    return value;
}
bool read_current(Preferences& prefs) {
    DWORD bytes{};
    if (RegGetValueW(HKEY_CURRENT_USER, product_key, current_record, RRF_RT_REG_BINARY, nullptr, nullptr, &bytes) != ERROR_SUCCESS ||
        !bytes || bytes > preferences_file_limit) return false;
    std::string data(bytes, '\0');
    if (RegGetValueW(HKEY_CURRENT_USER, product_key, current_record, RRF_RT_REG_BINARY, nullptr, data.data(), &bytes) != ERROR_SUCCESS)
        return false;
    data.resize(bytes);
    return decode_preferences(data, PreferencesScope::Local, prefs);
}

template<class Format>
bool remember_format(const Preferences& prefs, Format& current, Format value) {
    if (current == value) return true;
    const auto previous = std::exchange(current, value);
    if (prefs.save()) return true;
    current = previous;
    return false;
}
} // namespace

void Preferences::load() {
    if (!read_current(*this)) {
        // Before PreferencesV1, options were individual values under the product key.
        HKEY legacy{};
        recording_format = RecordingFormat::Gif;
        inspection_color_format = ColorFormat::Hex;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, product_key, 0, KEY_QUERY_VALUE, &legacy) == ERROR_SUCCESS) {
            recording_format = RecordingFormat::Mp4;
            RegCloseKey(legacy);
        }
        appearance = static_cast<Appearance>(std::min<DWORD>(2, read_number(L"Appearance", 0)));
        language = static_cast<Language>(std::min<DWORD>(2, read_number(L"Language", 0)));
        auto_snap_mode = read_number(L"AutoSnap", 1) != 0 ? AutoSnapMode::WindowsAndControls : AutoSnapMode::Off;
        show_tray_icon = true;
        hints = read_number(L"Hints", 1) != 0;
        capture_history = read_number(L"CaptureHistory", 1) != 0;
        adaptive_image_clipboard = read_number(L"AdaptiveImageClipboard", 1) != 0;
        recording_cursor = read_number(L"RecordingCursor", 1) != 0;
        save_at_100_percent = read_number(L"SaveAt100Percent", 0) != 0;
        ocr_presentation = static_cast<OcrPresentation>(std::min<DWORD>(2, read_number(L"OcrPresentation", 0)));
        ocr_language = static_cast<OcrLanguage>(std::min<DWORD>(2, read_number(L"OcrLanguage", 0)));
        delay_seconds = static_cast<int>(std::clamp<DWORD>(read_number(L"DelaySeconds", 3), 1, 60));
        const auto action = read_number(L"FullscreenAction", 0);
        fullscreen_action = action <= static_cast<DWORD>(FullscreenAction::CopyAndSave)
            ? static_cast<FullscreenAction>(action) : FullscreenAction::Copy;
        const auto preview = read_number(L"QuickPreviewMode", 1);
        quick_preview = preview <= static_cast<DWORD>(QuickPreviewMode::All)
            ? static_cast<QuickPreviewMode>(preview) : QuickPreviewMode::SavesAndDisplay;
        selection_bubble = read_number(L"SelectionBubble", 0) != 0;
        const auto input_target = read_number(L"InputTranslationTarget", 0);
        input_translation_target = input_target <= static_cast<DWORD>(reverse_last_translation_target) ? static_cast<int>(input_target) : 0;
        const auto image_format = read_number(L"ImageFormat", 0);
        format = image_format <= static_cast<DWORD>(ImageFormat::AVIF) ? static_cast<ImageFormat>(image_format) : ImageFormat::PNG;
        folder = read_string(L"SaveFolder", 32768);
        image_template = read_string(L"ImageFilenameTemplate", image_template_limit + 1);
        if (image_template.empty()) image_template = default_image_template;
        watermark_preset = {};
        auto mark = read_string(L"Watermark", watermark_text_limit + 1);
        if (!mark.empty()) watermark = std::move(mark);
        for (size_t i = 0; i < value_names.size(); ++i) {
            const auto value = read_number(value_names[i], MAKELONG(hotkeys[i].key, hotkeys[i].modifiers));
            const UINT modifiers = HIWORD(value);
            if ((modifiers & ~(MOD_CONTROL | MOD_ALT | MOD_SHIFT)) == 0 && LOWORD(value) <= 255)
                hotkeys[i] = {modifiers, LOWORD(value)};
        }
    }
    if (folder.empty() || !folder.is_absolute()) folder = pictures_directory();
    if (auto stored = load_translation_profiles()) translation_profiles = std::move(*stored);
    else {
        translation_profiles = {};
        auto& connection = translation_profiles.entries.front().connection;
        connection.endpoint = read_string(L"TranslationEndpoint", translation_endpoint_limit + 1);
        connection.model = read_string(L"TranslationModel", translation_model_limit + 1);
        const auto protocol = read_number(L"TranslationProtocol", 0);
        if (protocol < static_cast<DWORD>(TranslationProtocol::Count)) connection.protocol = static_cast<TranslationProtocol>(protocol);
        connection.enabled = read_number(L"TranslationEnabled", 0) != 0 && valid_translation_profile(connection);
    }
}

int Preferences::translation_target_choice() const {
    return translation_target > 0 && translation_target <= automatic_translation_target ? translation_target - 1 : automatic_translation_target;
}

bool Preferences::remember_translation_target(int picker_choice, std::wstring style) {
    if (picker_choice < 0 || picker_choice > automatic_translation_target) return false;
    const int value = picker_choice == automatic_translation_target ? 0 : picker_choice + 1;
    if (!style.empty() && (!value || !valid_translation_style(style))) return false;
    if (translation_target == value && translation_style == style) return true;
    translation_style.swap(style);
    const int previous = translation_target;
    translation_target = value;
    if (save()) return true;
    translation_target = previous;
    translation_style.swap(style);
    return false;
}

bool Preferences::save() const {
    const auto data = encode_preferences(*this, PreferencesScope::Local);
    if (data.empty() || data.size() > preferences_file_limit) return false;
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, product_key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    const auto result = RegSetValueExW(key, current_record, 0, REG_BINARY, reinterpret_cast<const BYTE*>(data.data()),
                                      static_cast<DWORD>(data.size()));
    RegCloseKey(key);
    return result == ERROR_SUCCESS;
}

bool Preferences::remember_inspection_color_format(ColorFormat value) {
    return remember_format(*this, inspection_color_format, value);
}

bool Preferences::remember_recording_format(RecordingFormat value) {
    return remember_format(*this, recording_format, value);
}

bool Preferences::chinese() const {
    return language == Language::Chinese || (language == Language::System && PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE);
}

bool apply_appearance(HWND host, Preferences& prefs, Appearance value) {
    if (prefs.appearance == value) return true;
    const auto previous = std::exchange(prefs.appearance, value);
    try {
        if (prefs.save()) {
            PostMessageW(host, appearance_changed, 0, 0);
            return true;
        }
    } catch (...) {}
    prefs.appearance = previous;
    return false;
}

bool checks_for_updates_on_open() { return read_number(L"CheckForUpdatesOnOpen", 0) == 1; }

bool set_checks_for_updates_on_open(bool enabled) {
    return write_number(L"CheckForUpdatesOnOpen", enabled ? 1 : 0);
}

bool result_window_pinned(ResultWindowKind kind) {
    const bool default_pin = kind == ResultWindowKind::Formula;
    const auto value = read_number(result_pins[static_cast<size_t>(kind)], default_pin ? 1 : 0);
    return value <= 1 ? value == 1 : default_pin;
}

bool set_result_window_pinned(ResultWindowKind kind, bool pinned) {
    return write_number(result_pins[static_cast<size_t>(kind)], pinned ? 1 : 0);
}

int result_editor_font_size(ResultWindowKind kind) {
    const auto size = read_number(result_editor_sizes[static_cast<size_t>(kind)], default_result_editor_size);
    return size >= min_result_editor_size && size <= static_cast<DWORD>(max_result_editor_size(kind))
        ? static_cast<int>(size) : default_result_editor_size;
}

bool set_result_editor_font_size(ResultWindowKind kind, int size) {
    return size >= min_result_editor_size && size <= max_result_editor_size(kind) &&
        write_number(result_editor_sizes[static_cast<size_t>(kind)], static_cast<DWORD>(size));
}

uint32_t annotation_default_color() {
    const auto value = read_number(L"AnnotationColor", 0xfffa414au);
    return (value & 0xff000000u) == 0xff000000u ? static_cast<uint32_t>(value) : 0xfffa414au;
}

bool set_annotation_default_color(uint32_t color) {
    return write_number(L"AnnotationColor", static_cast<DWORD>(color | 0xff000000u));
}

int annotation_default_thickness() {
    const auto value = read_number(L"AnnotationThickness", 3);
    return value >= 1 && value <= 24 ? static_cast<int>(value) : 3;
}

bool set_annotation_default_thickness(int thickness) {
    return write_number(L"AnnotationThickness", static_cast<DWORD>(std::clamp(thickness, 1, 24)));
}

bool annotation_default_capsule() {
    return read_number(L"AnnotationCapsule", 0) == 1;
}

bool set_annotation_default_capsule(bool capsule) {
    return write_number(L"AnnotationCapsule", capsule ? 1 : 0);
}

ArrowStyle annotation_default_arrow_style() {
    const auto value = read_number(L"AnnotationArrowStyle", 0);
    return value <= static_cast<DWORD>(ArrowStyle::Double) ? static_cast<ArrowStyle>(value) : ArrowStyle::Classic;
}

bool set_annotation_default_arrow_style(ArrowStyle style) {
    return write_number(L"AnnotationArrowStyle", static_cast<DWORD>(style));
}

ShapeStyle annotation_default_shape_style() {
    const auto value = read_number(L"AnnotationShapeStyle", 0);
    return value <= static_cast<DWORD>(ShapeStyle::Filled) ? static_cast<ShapeStyle>(value) : ShapeStyle::Stroke;
}

bool set_annotation_default_shape_style(ShapeStyle style) {
    return write_number(L"AnnotationShapeStyle", static_cast<DWORD>(style));
}

bool annotation_default_dashed() {
    return read_number(L"AnnotationDashed", 0) == 1;
}

bool set_annotation_default_dashed(bool dashed) {
    return write_number(L"AnnotationDashed", dashed ? 1 : 0);
}

bool launches_at_sign_in() {
    return RegGetValueW(HKEY_CURRENT_USER, startup_key, L"WSnip", RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}

std::filesystem::path local_dictionary_path() {
    const std::filesystem::path file = read_string(L"LocalDictionaryPath", 32768);
    return file.is_absolute() ? file : std::filesystem::path{};
}

bool store_local_dictionary_path(const std::filesystem::path& path) {
    const auto& value = path.native();
    if ((!path.empty() && !path.is_absolute()) || value.size() >= 32768) return false;
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, product_key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    const auto status = RegSetValueExW(key, L"LocalDictionaryPath", 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
        static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return status == ERROR_SUCCESS;
}

bool set_launch_at_sign_in(bool enabled) {
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, startup_key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    LSTATUS status{};
    if (enabled) {
        std::wstring path(32768, L'\0');
        const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (!length || length >= path.size()) status = ERROR_BAD_PATHNAME;
        else {
            path.resize(length);
            path = L"\"" + path + L"\" --tray";
            status = RegSetValueExW(key, L"WSnip", 0, REG_SZ, reinterpret_cast<const BYTE*>(path.c_str()),
                                   static_cast<DWORD>((path.size() + 1) * sizeof(wchar_t)));
        }
    } else {
        status = RegDeleteValueW(key, L"WSnip");
        if (status == ERROR_FILE_NOT_FOUND) status = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    return status == ERROR_SUCCESS;
}

} // namespace wsnip::win
