#pragma once

#include "win/preferences.hpp"
#include "win/translation_history.hpp"

#include <thread>

namespace wsnip::win {

inline constexpr UINT input_translation_done = WM_APP + 68;

class InputTranslation {
public:
    ~InputTranslation();
    void invoke(HWND host, HWND foreground, Point anchor, const Preferences& prefs);
    void finish(TranslationHistory& history);
    void cancel();

private:
    enum class Outcome { Complete, Canceled, Unavailable, PrivateWindow, TooLong, Changed, Failed, InvalidText, PreserveUndo, OfflineUnavailable, UnsupportedLanguage };
    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM);
    void notice(const wchar_t* zh, const wchar_t* en, bool active);
    void dismiss();
    void run(HWND foreground, HWND focused_control, const NamedTranslationProfile& service, const NamedTranslationProfile* backup,
             int target, std::wstring_view style, std::stop_token stop);

    HWND host_{}, window_{}, caption_{}, action_{};
    HFONT font_{};
    Point anchor_{};
    bool chinese_{};
    Outcome outcome_{Outcome::Failed};
    std::optional<TranslationHistoryEntry> record_;
    std::wstring copy_result_;
    std::jthread worker_;
};

} // namespace wsnip::win
