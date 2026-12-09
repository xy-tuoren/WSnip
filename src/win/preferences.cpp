#include "win/preferences.hpp"

namespace wsnip::win {
namespace {
constexpr auto product_key = L"Software\\WSnip";
constexpr auto startup_key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr std::array value_names{L"Region", L"Pin", L"Fullscreen", L"Delay", L"LastRegion", L"TogglePins", L"Recording", L"Shelf", L"Translation", L"TranslateReplace"};
static_assert(value_names.size() == default_hotkeys.size());

DWORD read_number(const wchar_t* name, DWORD fallback) {
    DWORD value{}, bytes = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, product_key, name, RRF_RT_REG_DWORD, nullptr, &value, &bytes) == ERROR_SUCCESS
        ? value : fallback;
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
} // namespace

void Preferences::load() {
    appearance = static_cast<Appearance>(std::min<DWORD>(2, read_number(L"Appearance", 0)));
    language = static_cast<Language>(std::min<DWORD>(2, read_number(L"Language", 0)));
    auto_snap = read_number(L"AutoSnap", 1) != 0;
    hints = read_number(L"Hints", 1) != 0;
    capture_history = read_number(L"CaptureHistory", 1) != 0;
    adaptive_image_clipboard = read_number(L"AdaptiveImageClipboard", 1) != 0;
    recording_cursor = read_number(L"RecordingCursor", 1) != 0;
    save_at_100_percent = read_number(L"SaveAt100Percent", 0) != 0;
    ocr_presentation = static_cast<OcrPresentation>(std::min<DWORD>(2, read_number(L"OcrPresentation", 0)));
    ocr_language = static_cast<OcrLanguage>(std::min<DWORD>(2, read_number(L"OcrLanguage", 0)));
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
    delay_seconds = static_cast<int>(std::clamp<DWORD>(read_number(L"DelaySeconds", 3), 1, 60));
    const auto action = read_number(L"FullscreenAction", 0);
    fullscreen_action = action <= static_cast<DWORD>(FullscreenAction::CopyAndSave)
        ? static_cast<FullscreenAction>(action) : FullscreenAction::Copy;
    const auto preview = read_number(L"QuickPreviewMode", 1);
    quick_preview = preview <= static_cast<DWORD>(QuickPreviewMode::All)
        ? static_cast<QuickPreviewMode>(preview) : QuickPreviewMode::SavesAndDisplay;
    selection_bubble = read_number(L"SelectionBubble", 0) != 0;
    const auto input_target = read_number(L"InputTranslationTarget", 0);
    input_translation_target = input_target <= std::size(translation_languages) ? static_cast<int>(input_target) : 0;
    const auto image_format = read_number(L"ImageFormat", 0);
    format = image_format <= static_cast<DWORD>(ImageFormat::AVIF) ? static_cast<ImageFormat>(image_format) : ImageFormat::PNG;
    folder = read_string(L"SaveFolder", 32768);
    if (folder.empty() || !folder.is_absolute()) folder = pictures_directory();
    image_template = read_string(L"ImageFilenameTemplate", image_template_limit + 1);
    if (image_template.empty()) image_template = default_image_template;
    auto mark = read_string(L"Watermark", 121);
    if (!mark.empty()) watermark = std::move(mark);
    for (size_t i = 0; i < hotkeys.size(); ++i) {
        const auto value = read_number(value_names[i], MAKELONG(hotkeys[i].key, hotkeys[i].modifiers));
        const UINT modifiers = HIWORD(value);
        if ((modifiers & ~(MOD_CONTROL | MOD_ALT | MOD_SHIFT)) == 0 && LOWORD(value) <= 255)
            hotkeys[i] = {modifiers, LOWORD(value)};
    }
}

void Preferences::save() const {
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, product_key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return;
    const auto number = [&](const wchar_t* name, DWORD value) {
        RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    };
    const auto string = [&](const wchar_t* name, const std::wstring& value) {
        RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                       static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    };
    number(L"Appearance", static_cast<DWORD>(appearance));
    number(L"Language", static_cast<DWORD>(language));
    number(L"AutoSnap", auto_snap);
    number(L"Hints", hints);
    number(L"CaptureHistory", capture_history);
    number(L"AdaptiveImageClipboard", adaptive_image_clipboard);
    number(L"RecordingCursor", recording_cursor);
    number(L"SaveAt100Percent", save_at_100_percent);
    number(L"OcrPresentation", static_cast<DWORD>(ocr_presentation));
    number(L"OcrLanguage", static_cast<DWORD>(ocr_language));
    number(L"SelectionBubble", selection_bubble);
    number(L"InputTranslationTarget", static_cast<DWORD>(input_translation_target));
    number(L"DelaySeconds", static_cast<DWORD>(delay_seconds));
    number(L"FullscreenAction", static_cast<DWORD>(fullscreen_action));
    number(L"QuickPreviewMode", static_cast<DWORD>(quick_preview));
    number(L"ImageFormat", static_cast<DWORD>(format));
    string(L"SaveFolder", folder.native());
    string(L"ImageFilenameTemplate", image_template);
    string(L"Watermark", watermark);
    for (size_t i = 0; i < hotkeys.size(); ++i) number(value_names[i], MAKELONG(hotkeys[i].key, hotkeys[i].modifiers));
    RegCloseKey(key);
}

bool Preferences::chinese() const {
    return language == Language::Chinese || (language == Language::System && PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE);
}

bool launches_at_sign_in() {
    return RegGetValueW(HKEY_CURRENT_USER, startup_key, L"WSnip", RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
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
