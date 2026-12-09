#pragma once

#include "win/preferences.hpp"

namespace wsnip::win {

class BriefNotice;

class ResultWindowPin {
public:
    static constexpr UINT_PTR dismiss_timer = 3;
    bool create(HWND owner, int id, ResultWindowKind kind, const Preferences& prefs);
    HWND control() const { return control_; }
    bool pinned() const { return pinned_; }
    ResultWindowKind kind() const { return kind_; }
    void reload();
    bool toggle();
    void activation_changed(bool active);
    void await_activation();
    bool should_dismiss() const;
    void notify_copy(BriefNotice& notice, const Preferences& prefs, const wchar_t* zh, const wchar_t* en) const;

private:
    void update_level() const;

    HWND window_{};
    HWND control_{};
    ResultWindowKind kind_{};
    bool pinned_{};
    bool active_{};
    bool activated_{};
};

} // namespace wsnip::win
