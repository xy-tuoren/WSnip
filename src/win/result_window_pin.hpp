#pragma once

#include "win/preferences.hpp"

namespace wsnip::win {

class BriefNotice;

class ResultWindowPin {
public:
    static constexpr UINT_PTR dismiss_timer = 3;
    ~ResultWindowPin();
    bool create(HWND owner, int id, ResultWindowKind kind, const Preferences& prefs);
    HWND control() const { return control_; }
    bool pinned() const { return pinned_; }
    ResultWindowKind kind() const { return kind_; }
    void reload();
    bool toggle();
    void activation_changed(bool active);
    void watch_foreground();
    void await_activation();
    bool should_dismiss() const;
    void notify_copy(BriefNotice& notice, const Preferences& prefs, const wchar_t* zh, const wchar_t* en) const;

private:
    void update_level() const;
    void stop_watching();
    static void CALLBACK foreground_changed(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);
    HWINEVENTHOOK foreground_{};

    HWND window_{};
    HWND control_{};
    ResultWindowKind kind_{};
    bool pinned_{};
    bool active_{};
    bool activated_{};
};

} // namespace wsnip::win
