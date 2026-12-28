#include "win/update_checker.hpp"

#include "win/messages.hpp"
#include "win/ui_theme.hpp"
#include "wsnip_ids.h"

#include <shellapi.h>
#include <mutex>
#include <thread>
#include <utility>

namespace wsnip::win {
namespace {
constexpr auto release_cache_key = L"Software\\WSnip";

std::wstring read_cache_string(const wchar_t* name, size_t limit) {
    DWORD bytes{};
    if (RegGetValueW(HKEY_CURRENT_USER, release_cache_key, name, RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS ||
        bytes < sizeof(wchar_t) || bytes > limit * sizeof(wchar_t)) return {};
    std::wstring value(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, release_cache_key, name, RRF_RT_REG_SZ, nullptr, value.data(), &bytes) != ERROR_SUCCESS)
        return {};
    value.resize(wcsnlen(value.c_str(), value.size()));
    return value;
}

void write_cache_string(const wchar_t* name, std::wstring_view value) {
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, release_cache_key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return;
    std::wstring owned(value);
    RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(owned.c_str()),
                   static_cast<DWORD>((owned.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
}
} // namespace

struct UpdateChecker::Pending {
    bool automatic{}, download{};
    std::mutex lock;
    std::optional<ReleaseResult> result;
    UpdatePreparation installation;
    std::jthread worker;
};

UpdateChecker::UpdateChecker() {
    const auto tag = read_cache_string(L"LastReleaseTag", 64);
    const auto etag = read_cache_string(L"LastReleaseETag", 260);
    const auto notes = read_cache_string(L"LastReleaseNotes", 4096);
    if (tag.starts_with(L'v')) {
        if (const auto version = parse_release_version(std::wstring_view(tag).substr(1))) {
            stable_ = StableRelease{*version, tag, etag, std::nullopt, notes};
        }
    }
}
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

void UpdateChecker::start(HWND host, bool automatic, bool download) {
    if (pending_ || !host) return;
    install_status_.reset();
    staged_.reset();
    try {
        auto next = std::make_unique<Pending>();
        next->automatic = automatic;
        next->download = download;
        const auto installed = parse_release_version(installed_release_version());
        const auto cached = (!download && stable_ && (stable_->asset || (installed && stable_->version <= *installed)))
            ? stable_ : std::nullopt;
        next->worker = std::jthread([host, state = next.get(), cached](std::stop_token stop) {
            ReleaseResult outcome;
            UpdatePreparation installation;
            try {
                outcome = check_stable_release(parse_service_url(release_endpoint), cached, stop);
                if (state->download && outcome.status == ReleaseStatus::Available && outcome.stable)
                    installation = prepare_release_update(*outcome.stable, stop);
            } catch (...) {}
            {
                std::lock_guard guard(state->lock);
                state->result = std::move(outcome);
                state->installation = std::move(installation);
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
    UpdatePreparation installation;
    {
        std::lock_guard guard(pending_->lock);
        if (!pending_->result) return;
        result = std::move(pending_->result);
        installation = std::move(pending_->installation);
    }
    const bool download = pending_->download && !pending_->worker.get_stop_token().stop_requested();
    pending_.reset();
    status_ = result->status;
    if (result->status != ReleaseStatus::Error) {
        stable_ = std::move(result->stable);
        if (stable_) {
            write_cache_string(L"LastReleaseTag", stable_->tag);
            write_cache_string(L"LastReleaseETag", stable_->etag);
            write_cache_string(L"LastReleaseNotes", stable_->notes);
        }
    }
    if (dialog_ && download && status_ == ReleaseStatus::Available) {
        install_status_ = installation.status;
        staged_ = std::move(installation.staged);
    }
    if (dialog_) render();
}

std::wstring_view UpdateChecker::available_tag() const {
    return status_ == ReleaseStatus::Available && stable_ ? std::wstring_view(stable_->tag) : std::wstring_view{};
}

bool UpdateChecker::show(HWND host, HWND owner, const Preferences& prefs, std::function<bool()> can_restart, bool check_now) {
    if (dialog_) { SetForegroundWindow(dialog_); return false; }
    host_ = host;
    prefs_ = &prefs;
    can_restart_ = std::move(can_restart);
    install_status_.reset();
    if (check_now) start(host, false);
    const auto closed = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_UPDATE_CHECK), owner,
                                       dialog_proc, reinterpret_cast<LPARAM>(this));
    dialog_ = nullptr;
    host_ = nullptr;
    prefs_ = nullptr;
    can_restart_ = {};
    if (pending_ && !pending_->automatic) {
        // The system trust provider may still be checking a certificate. Keep
        // the worker state alive until it returns so Cancel can close immediately.
        if (pending_->download) pending_->worker.request_stop();
        else pending_.reset();
    }
    staged_.reset();
    return closed == IDOK;
}

void UpdateChecker::render() const {
    const auto& prefs = *prefs_;
    const bool busy = pending_ != nullptr;
    const wchar_t* state = prefs.label(L"可以检查 GitHub 上发布的稳定版本。", L"Check GitHub for a stable release.");
    std::wstring newer;
    if (busy) state = pending_->download
        ? prefs.label(L"正在检查、下载并校验更新…", L"Checking, downloading, and verifying the update…")
        : prefs.label(L"正在检查稳定版本…", L"Checking for a stable release…");
    else if (status_ == ReleaseStatus::Current)
        state = prefs.label(L"当前已是最新稳定版本。", L"You have the latest stable release.");
    else if (status_ == ReleaseStatus::NotPublished)
        state = prefs.label(L"GitHub 上还没有发布稳定版本。", L"A stable release has not been published yet.");
    else if (status_ == ReleaseStatus::Error)
        state = prefs.label(L"暂时无法检查。可以重试。", L"Couldn't check for updates. Try again.");
    else if (status_ == ReleaseStatus::Available && stable_) {
        if (install_status_) {
            switch (*install_status_) {
            case UpdateInstallStatus::Unavailable:
                state = prefs.label(L"此版本请从发布页下载。", L"Download this version from the release page."); break;
            case UpdateInstallStatus::UseReleasePage:
                state = prefs.label(L"当前安装需要手动更新。请打开发布页。", L"Update this installation from the release page."); break;
            case UpdateInstallStatus::DownloadFailed:
                state = prefs.label(L"下载失败。可以重试或打开发布页。", L"Download failed. Try again or open the release page."); break;
            case UpdateInstallStatus::InvalidPackage:
                state = prefs.label(L"更新校验失败。请到发布页核对版本。", L"Update verification failed. Check the version on the release page."); break;
            case UpdateInstallStatus::Ready:
                newer = prefs.label(L"已校验 ", L"Verified ") + stable_->tag + prefs.label(L"。安装后将重启 WSnip。", L". Installing it restarts WSnip.");
                state = newer.c_str(); break;
            case UpdateInstallStatus::ReplaceFailed:
                state = prefs.label(L"替换失败。请关闭应用后手动更新。", L"Couldn't replace WSnip. Close the app and update it manually."); break;
            }
        } else {
            newer = stable_->tag + prefs.label(L" 可用。", L" is available.");
            state = newer.c_str();
        }
    }
    const auto status = GetDlgItem(dialog_, IDC_UPDATE_STATUS);
    SetWindowTextW(status, state);
    NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, status, OBJID_CLIENT, CHILDID_SELF);
    if (const auto notes_box = GetDlgItem(dialog_, IDC_UPDATE_NOTES)) {
        if (stable_ && !stable_->notes.empty()) {
            SetWindowTextW(notes_box, stable_->notes.c_str());
        } else if (status_ == ReleaseStatus::Available && stable_) {
            SetWindowTextW(notes_box, prefs.label(L"此版本暂无详细更新说明，可打开发布页查看完整变更。",
                                                  L"No release notes provided. Open the release page for full details."));
        } else {
            SetWindowTextW(notes_box, prefs.label(L"检查到新版本后将在此处显示更新日志。",
                                                  L"Release notes will appear here when a new version is found."));
        }
    }
    const auto install = GetDlgItem(dialog_, IDC_UPDATE_INSTALL);
    const bool showInstall = !available_tag().empty() && stable_->asset.has_value() &&
        install_status_ != UpdateInstallStatus::UseReleasePage && install_status_ != UpdateInstallStatus::ReplaceFailed;
    SetWindowTextW(install, staged_ ? prefs.label(L"安装并重启", L"Install and restart")
                                  : prefs.label(L"下载更新", L"Download update"));
    if (busy && GetFocus() == install) SendMessageW(dialog_, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(GetDlgItem(dialog_, IDCANCEL)), TRUE);
    EnableWindow(install, !busy);
    ShowWindow(install, showInstall ? SW_SHOWNOACTIVATE : SW_HIDE);
    EnableWindow(GetDlgItem(dialog_, IDC_UPDATE_ACTION), !busy);
    ShowWindow(GetDlgItem(dialog_, IDC_UPDATE_OPEN), !busy && !available_tag().empty() ? SW_SHOWNOACTIVATE : SW_HIDE);
}

void UpdateChecker::download_or_install() {
    if (pending_ || available_tag().empty() || !stable_->asset) return;
    if (!staged_) { start(host_, false, true); return; }
    if (can_restart_ && !can_restart_()) {
        const auto status = GetDlgItem(dialog_, IDC_UPDATE_STATUS);
        SetWindowTextW(status, prefs_->label(L"请完成当前截图、录制或编辑后再重启。",
                                            L"Finish the current capture, recording, or edit before restarting."));
        NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, status, OBJID_CLIENT, CHILDID_SELF);
        return;
    }
    if (staged_->replace_and_restart()) {
        EndDialog(dialog_, IDOK);
        return;
    }
    staged_.reset();
    install_status_ = UpdateInstallStatus::ReplaceFailed;
    render();
}

bool UpdateChecker::open_available_release(HWND owner) const {
    return !pending_ && !available_tag().empty() &&
        reinterpret_cast<INT_PTR>(ShellExecuteW(owner, L"open", stable_->page().c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
}

void UpdateChecker::open_release() const {
    if (pending_ || available_tag().empty() || open_available_release(dialog_)) return;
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
        install_modern_dialog_theme(window, prefs.appearance, prefs.surface_style, IDC_UPDATE_INSTALL);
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
    if (LOWORD(wp) == IDC_UPDATE_INSTALL) { state->download_or_install(); return TRUE; }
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
