#include "win/formula_settings.hpp"

#include "win/screen.hpp"
#include "win/ui_theme.hpp"
#include "wsnip_ids.h"

namespace wsnip::win {
namespace {

struct Form {
    const Preferences& prefs;
    FormulaService provider;

    void status(HWND dialog, const wchar_t* zh, const wchar_t* en) const {
        const auto label = GetDlgItem(dialog, IDC_FORMULA_SETTINGS_STATUS);
        SetWindowTextW(label, prefs.label(zh, en));
        NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, label, OBJID_CLIENT, CHILDID_SELF);
    }

    void refresh(HWND dialog) const {
        const bool saved = formula_service_configured(provider);
        EnableWindow(GetDlgItem(dialog, IDC_FORMULA_SETTINGS_CLEAR), saved);
        if (saved) status(dialog, L"已保存在 Windows 凭据管理器。", L"Saved in Windows Credential Manager.");
        else status(dialog, L"保存后可在公式窗口选择此服务。", L"Save to make this service available in the formula window.");
    }
};

struct EnteredKeys {
    wchar_t account[formula_account_limit + 1]{};
    wchar_t key[formula_token_limit + 1]{};
    ~EnteredKeys() {
        SecureZeroMemory(account, sizeof(account));
        SecureZeroMemory(key, sizeof(key));
    }
};

void clear_inputs(HWND dialog) {
    for (const auto field : {IDC_FORMULA_SETTINGS_ACCOUNT, IDC_FORMULA_SETTINGS_KEY}) {
        SetDlgItemTextW(dialog, field, L"");
        SendDlgItemMessageW(dialog, field, EM_EMPTYUNDOBUFFER, 0, 0);
    }
}

INT_PTR CALLBACK formula_settings_proc(HWND window, UINT message, WPARAM wp, LPARAM lp) try {
    if (message == WM_INITDIALOG) {
        const auto& form = *reinterpret_cast<const Form*>(lp);
        SetWindowLongPtrW(window, DWLP_USER, lp);
        set_excluded_from_capture(window);
        const auto& prefs = form.prefs;
        const bool simpletex = form.provider == FormulaService::SimpleTex;
        SetWindowTextW(window, formula_service_name(form.provider));
        SetDlgItemTextW(window, IDC_FORMULA_SETTINGS_ACCOUNT_LABEL,
            simpletex ? prefs.label(L"App ID（使用 UAT 时留空）", L"App ID (blank for UAT)") : L"App ID");
        SetDlgItemTextW(window, IDC_FORMULA_SETTINGS_KEY_LABEL,
            simpletex ? prefs.label(L"App Secret 或用户授权令牌（UAT）", L"App Secret or User Access Token (UAT)") : L"App Key");
        SetDlgItemTextW(window, IDC_FORMULA_SETTINGS_CLEAR, prefs.label(L"清除凭据", L"Clear credentials"));
        SetDlgItemTextW(window, IDOK, prefs.label(L"保存", L"Save"));
        SetDlgItemTextW(window, IDCANCEL, prefs.label(L"取消", L"Cancel"));
        SendDlgItemMessageW(window, IDC_FORMULA_SETTINGS_ACCOUNT, EM_SETLIMITTEXT, formula_account_limit, 0);
        SendDlgItemMessageW(window, IDC_FORMULA_SETTINGS_KEY, EM_SETLIMITTEXT, formula_token_limit, 0);
        form.refresh(window);
        install_modern_dialog_theme(window, prefs.appearance, prefs.surface_style, IDOK);
        return TRUE;
    }
    const auto* form = reinterpret_cast<const Form*>(GetWindowLongPtrW(window, DWLP_USER));
    if (!form) return FALSE;
    if (message == WM_CLOSE) {
        clear_inputs(window);
        EndDialog(window, IDCANCEL);
        return TRUE;
    }
    if (message != WM_COMMAND || HIWORD(wp) != BN_CLICKED) return FALSE;
    switch (LOWORD(wp)) {
    case IDOK: {
        EnteredKeys keys;
        GetDlgItemTextW(window, IDC_FORMULA_SETTINGS_ACCOUNT, keys.account, static_cast<int>(std::size(keys.account)));
        GetDlgItemTextW(window, IDC_FORMULA_SETTINGS_KEY, keys.key, static_cast<int>(std::size(keys.key)));
        if (!*keys.key || (form->provider == FormulaService::Mathpix && !*keys.account)) {
            form->status(window, L"请填写所需凭据。", L"Enter the required credentials.");
            return TRUE;
        }
        if (!save_formula_credentials(form->provider, keys.account, keys.key)) {
            form->status(window, L"无法保存。请核对凭据中的空格与换行。", L"Couldn't save. Check the credentials for spaces or line breaks.");
            return TRUE;
        }
        clear_inputs(window);
        EndDialog(window, IDOK);
        return TRUE;
    }
    case IDC_FORMULA_SETTINGS_CLEAR:
        if (clear_formula_credentials(form->provider)) {
            clear_inputs(window);
            SetFocus(GetDlgItem(window, IDC_FORMULA_SETTINGS_ACCOUNT));
            form->refresh(window);
        } else form->status(window, L"无法清除凭据。", L"Couldn't clear the credentials.");
        return TRUE;
    case IDCANCEL:
        clear_inputs(window);
        EndDialog(window, IDCANCEL);
        return TRUE;
    }
    return FALSE;
} catch (...) {
    clear_inputs(window);
    EndDialog(window, IDCANCEL);
    return TRUE;
}

} // namespace

void edit_formula_credentials(HWND owner, const Preferences& prefs, FormulaService provider) {
    const Form form{prefs, provider};
    DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_FORMULA_SETTINGS), owner,
        formula_settings_proc, reinterpret_cast<LPARAM>(&form));
}

} // namespace wsnip::win
