#include "win/update_checker.hpp"

#include "win/messages.hpp"
#include "wsnip_ids.h"

#include <shellapi.h>
#include <mutex>
#include <thread>
#include <utility>

namespace wsnip::win {

struct UpdateChecker::Pending {
    bool automatic{};
    std::mutex lock;
    std::optional<ReleaseResult> result;
    std::jthread worker;
};

UpdateChecker::UpdateChecker() = default;
UpdateChecker::~UpdateChecker() = default;

void UpdateChecker::enter(HWND host) {
#ifdef NDEBUG
    if (checks_for_updates_on_open() && !pending_ &&
        (last_attempt_ == std::chrono::steady_clock::time_point{} ||
         std::chrono::steady_clock::now() - last_attempt_ >= std::chrono::minutes(10))) start(host, true);
#else
    (void)host;
#endif
}

void UpdateChecker::start(HWND host, bool automatic) {
    if (pending_ || !host) return;
    try {
        auto next = std::make_unique<Pending>();
        next->automatic = automatic;
        next->worker = std::jthread([host, state = next.get(), cached = stable_](std::stop_token stop) {
            ReleaseResult outcome;
            try { outcome = check_stable_release(parse_service_url(release_endpoint), cached, stop); }
            catch (...) {}
            if (stop.stop_requested()) return;
            {
                std::lock_guard guard(state->lock);
                state->result = std::move(outcome);
            }
            PostMessageW(host, release_check_finished, 0, 0);
        });
        pending_ = std::move(next);
    } catch (...) { status_ = ReleaseStatus::Error; }
    last_attempt_ = std::chrono::steady_clock::now();
    if (dialog_) render();
}

void UpdateChecker::finish() {
    if (!pending_) return;
    std::optional<ReleaseResult> result;
    {
        std::lock_guard guard(pending_->lock);
        result = std::move(pending_->result);
    }
    if (!result) return;
    pending_.reset();
    status_ = result->status;
    if (result->status != ReleaseStatus::Error) stable_ = std::move(result->stable);
    if (dialog_) render();
}

std::wstring_view UpdateChecker::available_tag() const {
    return status_ == ReleaseStatus::Available && stable_ ? std::wstring_view(stable_->tag) : std::wstring_view{};
}

void UpdateChecker::show(HWND host, HWND owner, const Preferences& prefs) {
    if (dialog_) { SetForegroundWindow(dialog_); return; }
    host_ = host;
    prefs_ = &prefs;
    DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_UPDATE_CHECK), owner,
                    dialog_proc, reinterpret_cast<LPARAM>(this));
    dialog_ = nullptr;
    host_ = nullptr;
    prefs_ = nullptr;
    if (pending_ && !pending_->automatic) pending_.reset();
}

void UpdateChecker::render() const {
    const auto& prefs = *prefs_;
    const bool busy = pending_ != nullptr;
    const wchar_t* state = prefs.label(L"可以检查 GitHub 上发布的稳定版本。", L"Check GitHub for a stable release.");
    std::wstring newer;
    if (busy) state = prefs.label(L"正在检查稳定版本…", L"Checking for a stable release…");
    else if (status_ == ReleaseStatus::Current)
        state = prefs.label(L"当前已是最新稳定版本。", L"You have the latest stable release.");
    else if (status_ == ReleaseStatus::NotPublished)
        state = prefs.label(L"GitHub 上还没有发布稳定版本。", L"A stable release has not been published yet.");
    else if (status_ == ReleaseStatus::Error)
        state = prefs.label(L"暂时无法检查。可以重试。", L"Couldn't check for updates. Try again.");
    else if (status_ == ReleaseStatus::Available && stable_) {
        newer = prefs.label(L"有新版本可用：", L"A new version is available: ") + stable_->tag;
        state = newer.c_str();
    }
    const auto status = GetDlgItem(dialog_, IDC_UPDATE_STATUS);
    SetWindowTextW(status, state);
    NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, status, OBJID_CLIENT, CHILDID_SELF);
    EnableWindow(GetDlgItem(dialog_, IDC_UPDATE_ACTION), !busy);
    ShowWindow(GetDlgItem(dialog_, IDC_UPDATE_OPEN), !busy && !available_tag().empty() ? SW_SHOWNOACTIVATE : SW_HIDE);
}

void UpdateChecker::open_release() const {
    if (pending_ || available_tag().empty()) return;
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(dialog_, L"open", stable_->page().c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32) return;
    SetDlgItemTextW(dialog_, IDC_UPDATE_STATUS, prefs_->label(L"无法打开发布页。", L"Couldn't open the release page."));
}

INT_PTR CALLBACK UpdateChecker::dialog_proc(HWND window, UINT message, WPARAM wp, LPARAM lp) try {
    if (message == WM_INITDIALOG) {
        auto& state = *reinterpret_cast<UpdateChecker*>(lp);
        state.dialog_ = window;
        SetWindowLongPtrW(window, DWLP_USER, lp);
        const auto& prefs = *state.prefs_;
        SetWindowTextW(window, prefs.label(L"WSnip 检查更新", L"WSnip updates"));
        const auto version = prefs.label(L"当前版本  v", L"Installed version  v") + std::wstring(installed_release_version());
        SetDlgItemTextW(window, IDC_UPDATE_VERSION, version.c_str());
        SetDlgItemTextW(window, IDC_UPDATE_AUTOMATIC, prefs.label(L"打开设置或托盘菜单时检查", L"Check when opening settings or the tray menu"));
        CheckDlgButton(window, IDC_UPDATE_AUTOMATIC, checks_for_updates_on_open() ? BST_CHECKED : BST_UNCHECKED);
        SetDlgItemTextW(window, IDC_UPDATE_ACTION, prefs.label(L"立即检查", L"Check now"));
        SetDlgItemTextW(window, IDC_UPDATE_OPEN, prefs.label(L"打开发布页", L"Open release page"));
        SetDlgItemTextW(window, IDCANCEL, prefs.label(L"关闭", L"Close"));
        state.render();
        return TRUE;
    }
    auto* state = reinterpret_cast<UpdateChecker*>(GetWindowLongPtrW(window, DWLP_USER));
    if (!state) return FALSE;
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
        EndDialog(window, IDCANCEL);
        return TRUE;
    }
    if (message != WM_COMMAND || HIWORD(wp) != BN_CLICKED) return FALSE;
    if (LOWORD(wp) == IDC_UPDATE_ACTION) { state->start(state->host_, false); return TRUE; }
    if (LOWORD(wp) == IDC_UPDATE_OPEN) { state->open_release(); return TRUE; }
    if (LOWORD(wp) == IDC_UPDATE_AUTOMATIC) {
        const bool checked = IsDlgButtonChecked(window, IDC_UPDATE_AUTOMATIC) == BST_CHECKED;
        if (!set_checks_for_updates_on_open(checked)) {
            CheckDlgButton(window, IDC_UPDATE_AUTOMATIC, checks_for_updates_on_open() ? BST_CHECKED : BST_UNCHECKED);
            SetDlgItemTextW(window, IDC_UPDATE_STATUS, state->prefs_->label(L"无法保存更新偏好。", L"Couldn't save the update preference."));
        } else if (!checked && state->pending_ && state->pending_->automatic) {
            state->pending_.reset();
            state->render();
        }
        return TRUE;
    }
    return FALSE;
} catch (...) { return FALSE; }

} // namespace wsnip::win
