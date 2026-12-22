#include "win/ocr_service_settings.hpp"

#include "win/screen.hpp"
#include "win/ui_theme.hpp"
#include "wsnip_ids.h"

#include <array>

namespace wsnip::win {
namespace {
struct Form {
    const Preferences& prefs;
    OcrService service;
    bool custom() const { return service == OcrService::Custom; }

    void title(HWND dialog, int id, const wchar_t* zh, const wchar_t* en) const {
        SetDlgItemTextW(dialog, id, prefs.label(zh, en));
    }

    void status(HWND dialog, const wchar_t* zh, const wchar_t* en) const {
        title(dialog, IDC_CLOUD_OCR_STATUS, zh, en);
        NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, GetDlgItem(dialog, IDC_CLOUD_OCR_STATUS), OBJID_CLIENT, CHILDID_SELF);
    }

    void show_saved_state(HWND dialog, bool saved) const {
        EnableWindow(GetDlgItem(dialog, IDC_CLOUD_OCR_CLEAR), saved);
        if (!saved) status(dialog, L"保存后可在双栏识字中选择此服务。", L"Save to make this service available in OCR review.");
        else if (custom()) status(dialog, L"已保存。更换地址后请重新填写请求头。", L"Saved. Re-enter the request headers if you change the URL.");
        else status(dialog, L"已保存。凭据留空时沿用已保存的值。", L"Saved. Leave a credential blank to keep its saved value.");
    }
};

void limit_edit(HWND dialog, int id, int limit) { SendDlgItemMessageW(dialog, id, EM_SETLIMITTEXT, limit, 0); }

void read_edit(HWND dialog, int id, std::wstring& value) {
    const auto source = GetDlgItem(dialog, id);
    const auto length = GetWindowTextLengthW(source);
    value.resize(length + 1);
    value.resize(GetWindowTextW(source, value.data(), length + 1));
}

void clear_inputs(HWND dialog) {
    constexpr std::array fields{IDC_CLOUD_OCR_ACCOUNT, IDC_CLOUD_OCR_KEY, IDC_CLOUD_OCR_REGION,
        IDC_CLOUD_OCR_ENDPOINT, IDC_CLOUD_OCR_HEADERS, IDC_CLOUD_OCR_BODY, IDC_CLOUD_OCR_PATH};
    for (const auto id : fields) {
        if (!GetDlgItem(dialog, id)) continue;
        SetDlgItemTextW(dialog, id, L"");
        SendDlgItemMessageW(dialog, id, EM_EMPTYUNDOBUFFER, 0, 0);
    }
}

void init_form(HWND window, const Form& form) {
    set_excluded_from_capture(window);
    OcrServiceConfig saved;
    const bool loaded = load_ocr_service_config(form.service, saved);
    SetWindowTextW(window, ocr_service_name(form.service, form.prefs.chinese()));
    form.title(window, IDOK, L"保存", L"Save");
    form.title(window, IDCANCEL, L"取消", L"Cancel");
    form.title(window, IDC_CLOUD_OCR_CLEAR, L"清除配置", L"Clear settings");
    if (form.custom()) {
        form.title(window, IDC_CLOUD_OCR_ENDPOINT_LABEL, L"接口地址（HTTPS 或本机 HTTP）", L"Endpoint URL (HTTPS or local HTTP)");
        form.title(window, IDC_CLOUD_OCR_HEADERS_LABEL, L"请求头 JSON（选填，{} 清除已保存的请求头）", L"JSON headers (optional, {} clears saved headers)");
        form.title(window, IDC_CLOUD_OCR_BODY_LABEL, L"请求体模板（{{image_base64}} 或 {{image_data_uri}}）", L"Body template ({{image_base64}} or {{image_data_uri}})");
        form.title(window, IDC_CLOUD_OCR_PATH_LABEL, L"响应文本路径（例如 data.*.text）", L"Response text path (e.g. data.*.text)");
        limit_edit(window, IDC_CLOUD_OCR_ENDPOINT, service_url_limit);
        limit_edit(window, IDC_CLOUD_OCR_HEADERS, ocr_headers_limit);
        limit_edit(window, IDC_CLOUD_OCR_BODY, ocr_template_limit);
        limit_edit(window, IDC_CLOUD_OCR_PATH, ocr_path_limit);
        SetDlgItemTextW(window, IDC_CLOUD_OCR_ENDPOINT, saved.endpoint.c_str());
        SetDlgItemTextW(window, IDC_CLOUD_OCR_BODY, loaded ? saved.body.c_str() : L"{\"base64\":\"{{image_base64}}\"}");
        SetDlgItemTextW(window, IDC_CLOUD_OCR_PATH, loaded ? saved.response_path.c_str() : L"data.*.text");
    } else {
        const bool tencent = form.service == OcrService::Tencent;
        const bool baidu = form.service == OcrService::Baidu;
        SetDlgItemTextW(window, IDC_CLOUD_OCR_ACCOUNT_LABEL, tencent ? L"SecretId" : baidu ? L"API Key" : L"App Key");
        SetDlgItemTextW(window, IDC_CLOUD_OCR_KEY_LABEL, tencent ? L"SecretKey" : baidu ? L"Secret Key" : L"App Secret");
        limit_edit(window, IDC_CLOUD_OCR_ACCOUNT, ocr_account_limit);
        limit_edit(window, IDC_CLOUD_OCR_KEY, ocr_secret_limit);
        if (tencent) {
            form.title(window, IDC_CLOUD_OCR_REGION_LABEL, L"地域（默认 ap-guangzhou）", L"Region (default: ap-guangzhou)");
            limit_edit(window, IDC_CLOUD_OCR_REGION, ocr_region_limit);
            SetDlgItemTextW(window, IDC_CLOUD_OCR_REGION, saved.region.c_str());
        }
    }
    form.show_saved_state(window, loaded);
    install_modern_dialog_theme(window, form.prefs.appearance, form.prefs.surface_style, IDOK);
}

bool save_form(HWND dialog, const Form& form) {
    OcrServiceConfig entered, saved;
    load_ocr_service_config(form.service, saved);
    if (form.custom()) {
        read_edit(dialog, IDC_CLOUD_OCR_ENDPOINT, entered.endpoint);
        read_edit(dialog, IDC_CLOUD_OCR_HEADERS, entered.headers);
        read_edit(dialog, IDC_CLOUD_OCR_BODY, entered.body);
        read_edit(dialog, IDC_CLOUD_OCR_PATH, entered.response_path);
        if (entered.endpoint == saved.endpoint && entered.headers.empty()) entered.headers.swap(saved.headers);
    } else {
        read_edit(dialog, IDC_CLOUD_OCR_ACCOUNT, entered.account);
        read_edit(dialog, IDC_CLOUD_OCR_KEY, entered.secret);
        if (form.service == OcrService::Tencent) read_edit(dialog, IDC_CLOUD_OCR_REGION, entered.region);
        if (entered.account.empty()) entered.account.swap(saved.account);
        if (entered.secret.empty()) entered.secret.swap(saved.secret);
    }
    if (!valid_ocr_service_config(form.service, entered)) {
        if (form.custom()) form.status(dialog, L"请核对地址、请求头 JSON、图片占位符和响应路径。",
                                       L"Check the URL, JSON headers, image placeholder and response path.");
        else form.status(dialog, L"请填写有效的凭据，并核对地域与空格。", L"Check the credentials and region for invalid characters.");
        return false;
    }
    if (save_ocr_service_config(form.service, entered)) return true;
    form.status(dialog, L"无法保存识字服务配置。", L"Couldn't save the OCR service settings.");
    return false;
}

INT_PTR CALLBACK ocr_service_settings_proc(HWND dialog, UINT message, WPARAM wp, LPARAM lp) try {
    if (message == WM_INITDIALOG) {
        const auto& form = *reinterpret_cast<const Form*>(lp);
        SetWindowLongPtrW(dialog, DWLP_USER, lp);
        init_form(dialog, form);
        return TRUE;
    }
    const auto* form = reinterpret_cast<const Form*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!form) return FALSE;
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wp) == IDCANCEL && HIWORD(wp) == BN_CLICKED)) {
        clear_inputs(dialog);
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    if (message != WM_COMMAND) return FALSE;
    const int id = LOWORD(wp);
    const int notice = HIWORD(wp);
    if (form->custom() && id == IDC_CLOUD_OCR_ENDPOINT && notice == EN_CHANGE) {
        if (GetWindowTextLengthW(GetDlgItem(dialog, IDC_CLOUD_OCR_HEADERS))) {
            SetDlgItemTextW(dialog, IDC_CLOUD_OCR_HEADERS, L"");
            SendDlgItemMessageW(dialog, IDC_CLOUD_OCR_HEADERS, EM_EMPTYUNDOBUFFER, 0, 0);
        }
        return TRUE;
    }
    if (notice != BN_CLICKED) return FALSE;
    if (id == IDOK) {
        if (save_form(dialog, *form)) {
            clear_inputs(dialog);
            EndDialog(dialog, IDOK);
        }
        return TRUE;
    }
    if (id == IDC_CLOUD_OCR_CLEAR) {
        if (clear_ocr_service_config(form->service)) {
            clear_inputs(dialog);
            if (form->custom()) {
                SetDlgItemTextW(dialog, IDC_CLOUD_OCR_BODY, L"{\"base64\":\"{{image_base64}}\"}");
                SetDlgItemTextW(dialog, IDC_CLOUD_OCR_PATH, L"data.*.text");
            }
            SetFocus(GetDlgItem(dialog, form->custom() ? IDC_CLOUD_OCR_ENDPOINT : IDC_CLOUD_OCR_ACCOUNT));
            EnableWindow(GetDlgItem(dialog, IDC_CLOUD_OCR_CLEAR), FALSE);
            form->status(dialog, L"已清除配置。", L"Settings cleared.");
        } else form->status(dialog, L"无法清除识字服务配置。", L"Couldn't clear the OCR service settings.");
        return TRUE;
    }
    return FALSE;
} catch (...) {
    clear_inputs(dialog);
    EndDialog(dialog, IDCANCEL);
    return TRUE;
}
} // namespace

void choose_ocr_service_settings(HWND owner, HWND anchor, const Preferences& prefs) {
    const auto menu = CreatePopupMenu();
    if (!menu) return;
    for (int i = 0; i < static_cast<int>(OcrService::Count); ++i)
        AppendMenuW(menu, MF_STRING, i + 1, ocr_service_name(static_cast<OcrService>(i), prefs.chinese()));
    RECT bounds{};
    GetWindowRect(anchor, &bounds);
    const int selected = static_cast<int>(track_themed_popup_menu(
        menu, TPM_LEFTALIGN | TPM_RETURNCMD | TPM_NONOTIFY, bounds.left, bounds.bottom, owner,
        prefs.appearance, prefs.surface_style));
    DestroyMenu(menu);
    if (selected < 1 || selected > static_cast<int>(OcrService::Count)) return;
    const Form form{prefs, static_cast<OcrService>(selected - 1)};
    const auto resource = form.custom() ? IDD_CLOUD_OCR_CUSTOM : form.service == OcrService::Tencent ? IDD_CLOUD_OCR_TENCENT : IDD_CLOUD_OCR_VENDOR;
    DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(resource), owner,
        ocr_service_settings_proc, reinterpret_cast<LPARAM>(&form));
}

} // namespace wsnip::win
