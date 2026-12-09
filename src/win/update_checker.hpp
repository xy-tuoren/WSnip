#pragma once

#include "win/preferences.hpp"
#include "win/release_check.hpp"

#include <chrono>
#include <memory>

namespace wsnip::win {

class UpdateChecker {
public:
    UpdateChecker();
    ~UpdateChecker();
    void enter(HWND host);
    void show(HWND host, HWND owner, const Preferences& prefs);
    void finish();
    std::wstring_view available_tag() const;

private:
    struct Pending;
    static INT_PTR CALLBACK dialog_proc(HWND window, UINT message, WPARAM wp, LPARAM lp);
    void start(HWND host, bool automatic);
    void render() const;
    void open_release() const;

    std::unique_ptr<Pending> pending_;
    std::optional<StableRelease> stable_;
    std::optional<ReleaseStatus> status_;
    std::chrono::steady_clock::time_point last_attempt_;
    HWND host_{};
    HWND dialog_{};
    const Preferences* prefs_{};
};

} // namespace wsnip::win
