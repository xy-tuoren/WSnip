#include "win/filename_settings.hpp"
#include "win/ui_theme.hpp"
#include "wsnip_ids.h"

namespace wsnip::win {
namespace {

struct FilenameDialog {
    const Preferences& prefs;
    SYSTEMTIME preview_time{};
    std::wstring result;

    void preview(HWND window) const {
        wchar_t pattern[image_template_limit + 1]{};
        GetDlgItemTextW(window, IDC_FILENAME_PATTERN, pattern, static_cast<int>(std::size(pattern)));
        const auto example = image_filename(pattern, preview_time, {1920, 1080}, effective_image_format(prefs.format), true);
        SetDlgItemTextW(window, IDC_FILENAME_PREVIEW, example.c_str());
    }
};

INT_PTR CALLBACK filename_dialog_proc(HWND window, UINT message, WPARAM wp, LPARAM lp) try {
    if (message == WM_INITDIALOG) {
        auto& dialog = *reinterpret_cast<FilenameDialog*>(lp);
        SetWindowLongPtrW(window, DWLP_USER, reinterpret_cast<LONG_PTR>(&dialog));
        const auto& prefs = dialog.prefs;
        SetWindowTextW(window, prefs.label(L"截图文件名模板", L"Screenshot filename template"));
        SetDlgItemTextW(window, IDC_FILENAME_LABEL, prefs.label(L"文件名模板", L"Filename template"));
        SetDlgItemTextW(window, IDC_FILENAME_TOKENS, prefs.label(
            L"可用字段 {date} {time} {yyyy} {MM} {dd} {HH} {mm} {ss} {SSS} {w} {h}",
            L"Available fields {date} {time} {yyyy} {MM} {dd} {HH} {mm} {ss} {SSS} {w} {h}"));
        SetDlgItemTextW(window, IDC_FILENAME_EXAMPLE, prefs.label(L"快存示例（1920 × 1080）", L"Quick save example (1920 × 1080)"));
        SetDlgItemTextW(window, IDC_FILENAME_DEFAULT, prefs.label(L"恢复默认", L"Restore default"));
        SetDlgItemTextW(window, IDOK, prefs.label(L"保存", L"Save"));
        SetDlgItemTextW(window, IDCANCEL, prefs.label(L"取消", L"Cancel"));
        SendDlgItemMessageW(window, IDC_FILENAME_PATTERN, EM_SETLIMITTEXT, image_template_limit, 0);
        SetDlgItemTextW(window, IDC_FILENAME_PATTERN, prefs.image_template.c_str());
        install_modern_dialog_theme(window, prefs.appearance, prefs.surface_style, IDOK);
        return TRUE;
    }

    auto* dialog = reinterpret_cast<FilenameDialog*>(GetWindowLongPtrW(window, DWLP_USER));
    if (!dialog || message != WM_COMMAND) return FALSE;
    switch (LOWORD(wp)) {
    case IDC_FILENAME_PATTERN:
        if (HIWORD(wp) == EN_CHANGE) dialog->preview(window);
        break;
    case IDC_FILENAME_DEFAULT:
        SetDlgItemTextW(window, IDC_FILENAME_PATTERN, default_image_template);
        SetFocus(GetDlgItem(window, IDC_FILENAME_PATTERN));
        SendDlgItemMessageW(window, IDC_FILENAME_PATTERN, EM_SETSEL, 0, -1);
        return TRUE;
    case IDOK: {
        wchar_t pattern[image_template_limit + 1]{};
        GetDlgItemTextW(window, IDC_FILENAME_PATTERN, pattern, static_cast<int>(std::size(pattern)));
        dialog->result = std::wstring_view(pattern).find_first_not_of(L" \t\r\n") == std::wstring_view::npos ? default_image_template : pattern;
        EndDialog(window, IDOK);
        return TRUE;
    }
    case IDCANCEL:
        EndDialog(window, IDCANCEL);
        return TRUE;
    }
    return FALSE;
} catch (...) {
    EndDialog(window, IDCANCEL);
    return TRUE;
}

} // namespace

bool edit_filename_template(HWND settings, Preferences& prefs) {
    FilenameDialog dialog{prefs, {}, {}};
    GetLocalTime(&dialog.preview_time);
    const auto result = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_IMAGE_FILENAME), settings,
        filename_dialog_proc, reinterpret_cast<LPARAM>(&dialog));
    if (result != IDOK) return false;
    prefs.image_template = std::move(dialog.result);
    return true;
}

} // namespace wsnip::win
