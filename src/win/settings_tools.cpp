#include "win/settings_tools.hpp"

#include "win/diagnostic_report.hpp"
#include "win/screen.hpp"
#include "win/shelf_items.hpp"
#include "wsnip_ids.h"

#include <shobjidl.h>

namespace wsnip::win {
namespace {
struct Report {
    const Preferences& prefs;
    std::wstring text;
};

INT_PTR CALLBACK diagnostic_dialog(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_INITDIALOG) {
        const auto& report = *reinterpret_cast<const Report*>(lp);
        SetWindowLongPtrW(window, DWLP_USER, lp);
        SetWindowTextW(window, report.prefs.label(L"WSnip 诊断报告", L"WSnip diagnostic report"));
        SetDlgItemTextW(window, IDC_DIAGNOSTIC_LABEL, report.prefs.label(L"本机系统与 WSnip 运行信息", L"Local system and WSnip information"));
        SetDlgItemTextW(window, IDC_DIAGNOSTIC_TEXT, report.text.c_str());
        SetDlgItemTextW(window, IDOK, report.prefs.label(L"复制报告", L"Copy report"));
        SetDlgItemTextW(window, IDCANCEL, report.prefs.label(L"关闭", L"Close"));
        return TRUE;
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wp) == IDCANCEL && HIWORD(wp) == BN_CLICKED)) {
        EndDialog(window, IDCANCEL);
        return TRUE;
    }
    if (message != WM_COMMAND || LOWORD(wp) != IDOK || HIWORD(wp) != BN_CLICKED) return FALSE;
    const auto* report = reinterpret_cast<const Report*>(GetWindowLongPtrW(window, DWLP_USER));
    if (!report) return FALSE;
    const bool copied = copy_text(window, report->text);
    const auto status = GetDlgItem(window, IDC_DIAGNOSTIC_STATUS);
    SetWindowTextW(status, copied ? report->prefs.label(L"报告已复制。", L"Report copied.") :
        report->prefs.label(L"剪贴板暂不可用，可重试。", L"Clipboard unavailable. Try again."));
    NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, status, OBJID_CLIENT, CHILDID_SELF);
    return TRUE;
}
} // namespace

std::filesystem::path choose_preferences_file(HWND owner, const Preferences& prefs, bool exporting, HRESULT& status) {
    ComPtr<IFileDialog> dialog;
    const auto& type = exporting ? CLSID_FileSaveDialog : CLSID_FileOpenDialog;
    if (FAILED(status = CoCreateInstance(type, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return {};
    const COMDLG_FILTERSPEC type_filter{prefs.label(L"WSnip JSON 配置", L"WSnip JSON settings"), L"*.json"};
    const auto title = exporting ? prefs.label(L"导出 WSnip 设置", L"Export WSnip settings") :
        prefs.label(L"导入 WSnip 设置", L"Import WSnip settings");
    const auto options = FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_DONTADDTORECENT |
        (exporting ? FOS_OVERWRITEPROMPT | FOS_STRICTFILETYPES : FOS_FILEMUSTEXIST);
    if (FAILED(status = dialog->SetOptions(options)) || FAILED(status = dialog->SetTitle(title)) ||
        FAILED(status = dialog->SetFileTypes(1, &type_filter))) return {};
    if (exporting && (FAILED(status = dialog->SetFileName(L"WSnip-settings.json")) ||
        FAILED(status = dialog->SetDefaultExtension(L"json")))) return {};
    if (FAILED(status = dialog->Show(owner))) return {};
    ComPtr<IShellItem> item;
    if (FAILED(status = dialog->GetResult(&item))) return {};
    struct PathValue { PWSTR value{}; ~PathValue() { CoTaskMemFree(value); } } path;
    if (FAILED(status = item->GetDisplayName(SIGDN_FILESYSPATH, &path.value))) return {};
    return path.value ? std::filesystem::path(path.value) : std::filesystem::path{};
}

void show_diagnostic_report(HWND owner, const Preferences& prefs) {
    const Report report{prefs, build_diagnostic_report(prefs)};
    DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_DIAGNOSTIC), owner,
        diagnostic_dialog, reinterpret_cast<LPARAM>(&report));
}

} // namespace wsnip::win
