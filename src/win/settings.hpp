#pragma once

#include "win/hotkey_settings.hpp"

#include <functional>

namespace wsnip::win {

class Settings {
public:
    using RegisterShortcut = std::function<bool(size_t, Hotkey)>;
    using ApplyImport = std::function<ApplyPreferences(Preferences)>;
    Settings(HWND host, Preferences& preferences, RegisterShortcut register_shortcut, ApplyImport apply_import = {});
    ~Settings();
    bool open(int tab = -1);
    void refresh_selection_bubble();
    void refresh_shelf_trigger();
    HWND window() const { return hwnd_; }

private:
    struct Control {
        HWND window{};
    };
    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM);
    LRESULT message(UINT msg, WPARAM wp, LPARAM lp);
    void build(bool keep_draft = true);
    HWND child(const wchar_t* type, const wchar_t* text, Rect area, DWORD style, int id = 0, DWORD extended = 0);
    void label(const wchar_t* zh, const wchar_t* en, Rect area);
    void choice(int id, Rect area, std::initializer_list<const wchar_t*> names, int selected);
    void check(int id, const wchar_t* zh, const wchar_t* en, Rect area, bool selected);
    void button(int id, const wchar_t* zh, const wchar_t* en, Rect area);
    void paint();
    void command(int id, int notice, HWND control);
    void transfer_preferences(bool exporting);
    bool persist_translation_profiles(TranslationProfiles profiles);
    void translation_command(int id);
    void translation_status(const wchar_t* zh, const wchar_t* en);
    void close();
    void update_hotkey_display(size_t index, HWND control);
    int units(int value) const;

    HWND host_{};
    HWND hwnd_{};
    HWND tab_{};
    HWND folder_{};
    HWND watermark_{};
    Preferences& prefs_;
    RegisterShortcut register_shortcut_;
    ApplyImport apply_import_;
    std::vector<Control> children_;
    Graphics graphics_;
    WindowSurface surface_;
    HFONT font_{};
    int selected_tab_{};
    size_t selected_service_{};
    int dpi_{96};
    bool building_{};
    bool closing_{};
};

} // namespace wsnip::win
