#pragma once

#include "win/preferences.hpp"
#include "win/release_install.hpp"

#include <chrono>
#include <functional>
#include <memory>

namespace wsnip::win {

class UpdateChecker {
public:
    UpdateChecker();
    ~UpdateChecker();
    void enter(HWND host);
    bool show(HWND host, HWND owner, const Preferences& prefs, std::function<bool()> can_restart = {}, bool check_now = false);
    bool open_available_release(HWND owner) const;
    void finish();
    std::wstring_view available_tag() const;

private:
    struct Pending;
    static INT_PTR CALLBACK dialog_proc(HWND window, UINT message, WPARAM wp, LPARAM lp);
    void start(HWND host, bool automatic, bool download = false);
    void download_or_install();
    void render() const;
    void open_release() const;

    std::unique_ptr<Pending> pending_;
    std::optional<StableRelease> stable_;
    std::optional<ReleaseStatus> status_;
    std::optional<UpdateInstallStatus> install_status_;
    std::unique_ptr<StagedUpdate> staged_;
    std::function<bool()> can_restart_;
    std::chrono::steady_clock::time_point last_attempt_;
    HWND host_{};
    HWND dialog_{};
    const Preferences* prefs_{};
};

} // namespace wsnip::win
