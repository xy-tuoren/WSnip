#include "win/settings_tools.hpp"

#include "win/diagnostic_report.hpp"
#include "win/screen.hpp"
#include "win/shelf_items.hpp"
#include "wsnip_ids.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <oleacc.h>
#include <shellapi.h>
#include <shobjidl.h>

namespace wsnip::win {
namespace {
struct Report {
    const Preferences& prefs;
    const std::filesystem::path& log_directory;
    std::wstring text;
};

bool open_log_folder(HWND owner, const std::filesystem::path& path) noexcept try {
    if (path.empty()) return false;
    std::error_code error;
    std::filesystem::create_directories(path, error);
    if (error) return false;
    return reinterpret_cast<INT_PTR>(ShellExecuteW(owner, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
} catch (...) { return false; }

INT_PTR CALLBACK diagnostic_dialog(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_INITDIALOG) {
        const auto& report = *reinterpret_cast<const Report*>(lp);
        SetWindowLongPtrW(window, DWLP_USER, lp);
        SetWindowTextW(window, report.prefs.label(L"WSnip 诊断报告", L"WSnip diagnostic report"));
        SetDlgItemTextW(window, IDC_DIAGNOSTIC_LABEL, report.prefs.label(L"本机系统与 WSnip 运行信息", L"Local system and WSnip information"));
        SetDlgItemTextW(window, IDC_DIAGNOSTIC_TEXT, report.text.c_str());
        SetDlgItemTextW(window, IDOK, report.prefs.label(L"复制报告(&C)", L"&Copy report"));
        SetDlgItemTextW(window, IDC_DIAGNOSTIC_OPEN_LOGS, report.prefs.label(L"打开日志(&L)", L"Open &logs"));
        SetDlgItemTextW(window, IDCANCEL, report.prefs.label(L"关闭", L"Close"));
        return TRUE;
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wp) == IDCANCEL && HIWORD(wp) == BN_CLICKED)) {
        EndDialog(window, IDCANCEL);
        return TRUE;
    }
    if (message != WM_COMMAND || HIWORD(wp) != BN_CLICKED) return FALSE;
    const auto* report = reinterpret_cast<const Report*>(GetWindowLongPtrW(window, DWLP_USER));
    if (!report) return FALSE;
    const auto& prefs = report->prefs;
    const wchar_t* feedback{};
    switch (LOWORD(wp)) {
    case IDOK:
        feedback = copy_text(window, report->text) ? prefs.label(L"报告已复制。", L"Report copied.") :
            prefs.label(L"剪贴板暂不可用，可重试。", L"Clipboard unavailable. Try again.");
        break;
    case IDC_DIAGNOSTIC_OPEN_LOGS:
        feedback = open_log_folder(window, report->log_directory) ? L"" :
            prefs.label(L"无法打开日志文件夹。", L"Couldn't open the logs folder.");
        break;
    default:
        return FALSE;
    }
    const auto status = GetDlgItem(window, IDC_DIAGNOSTIC_STATUS);
    SetWindowTextW(status, feedback);
    NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, status, OBJID_CLIENT, CHILDID_SELF);
    return TRUE;
}
struct GlowDialog {
    const Preferences& prefs;
    int percent;
    ComPtr<IAccPropServices> accessibility;
};

constexpr GUID acc_services{0xb5f8350b, 0x0548, 0x48b1, {0xa6, 0xee, 0x88, 0xbd, 0x00, 0xb4, 0xa5, 0xe7}};
constexpr GUID acc_name{0x608d3df8, 0x8128, 0x4aa7, {0xa4, 0x28, 0xf5, 0x5e, 0x49, 0x26, 0x72, 0x91}};

void show_glow_value(HWND dialog, int value) {
    wchar_t text[6]{};
    swprintf_s(text, L"%d%%", value);
    SetDlgItemTextW(dialog, IDC_PIN_GLOW_VALUE, text);
}

INT_PTR CALLBACK pin_glow_dialog(HWND dialog, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_INITDIALOG) {
        auto& state = *reinterpret_cast<GlowDialog*>(lp);
        SetWindowLongPtrW(dialog, DWLP_USER, lp);
        const auto& prefs = state.prefs;
        const auto label = prefs.label(L"光晕强度", L"Glow strength");
        SetWindowTextW(dialog, prefs.label(L"贴图光晕", L"Pin glow"));
        SetDlgItemTextW(dialog, IDC_PIN_GLOW_LABEL, label);
        SetDlgItemTextW(dialog, IDOK, prefs.label(L"应用", L"Apply"));
        SetDlgItemTextW(dialog, IDCANCEL, prefs.label(L"取消", L"Cancel"));
        const auto slider = GetDlgItem(dialog, IDC_PIN_GLOW_SLIDER);
        SendMessageW(slider, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100));
        SendMessageW(slider, TBM_SETPAGESIZE, 0, 10);
        SendMessageW(slider, TBM_SETPOS, TRUE, state.percent);
        show_glow_value(dialog, state.percent);
        if (SUCCEEDED(CoCreateInstance(acc_services, nullptr, CLSCTX_INPROC_SERVER, IID_IAccPropServices,
                                       reinterpret_cast<void**>(state.accessibility.GetAddressOf())))) {
            state.accessibility->SetHwndPropStr(slider, OBJID_CLIENT, CHILDID_SELF, acc_name, label);
        }
        const BOOL dark = prefs.appearance == Appearance::Dark || (prefs.appearance == Appearance::System && system_dark());
        DwmSetWindowAttribute(dialog, 20, &dark, sizeof(dark));
        return TRUE;
    }
    const auto state = reinterpret_cast<GlowDialog*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!state) return FALSE;
    const auto slider = GetDlgItem(dialog, IDC_PIN_GLOW_SLIDER);
    if (message == WM_HSCROLL && reinterpret_cast<HWND>(lp) == slider) {
        state->percent = static_cast<int>(SendMessageW(slider, TBM_GETPOS, 0, 0));
        show_glow_value(dialog, state->percent);
        return TRUE;
    }
    if (message == WM_COMMAND && LOWORD(wp) == IDOK) {
        state->percent = static_cast<int>(SendMessageW(slider, TBM_GETPOS, 0, 0));
        EndDialog(dialog, IDOK);
        return TRUE;
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    if (message == WM_DESTROY && state->accessibility) {
        state->accessibility->ClearHwndProps(slider, OBJID_CLIENT, CHILDID_SELF, &acc_name, 1);
    }
    return FALSE;
}
} // namespace

std::optional<int> choose_pin_glow(HWND owner, const Preferences& prefs) {
    GlowDialog draft{prefs, prefs.pin_glow_percent, {}};
    if (DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_PIN_GLOW), owner, pin_glow_dialog,
                        reinterpret_cast<LPARAM>(&draft)) == IDOK) return draft.percent;
    return std::nullopt;
}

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

void show_diagnostic_report(HWND owner, const Preferences& prefs, const std::filesystem::path& log_directory) {
    const Report report{prefs, log_directory, build_diagnostic_report(prefs, log_directory)};
    DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_DIAGNOSTIC), owner,
        diagnostic_dialog, reinterpret_cast<LPARAM>(&report));
}

std::wstring service_test_excerpt(std::wstring sample, size_t limit) {
    size_t output = 0;
    for (size_t index = 0; index < sample.size(); ++index) {
        auto ch = sample[index];
        if (ch == L'\r' && index + 1 < sample.size() && sample[index + 1] == L'\n') ++index;
        if (ch < L' ' || (ch >= 0x7f && ch <= 0x9f) || (ch >= 0x2028 && ch <= 0x202e) ||
            (ch >= 0x2066 && ch <= 0x2069)) ch = L' ';
        sample[output++] = ch;
    }
    sample.resize(output);
    const auto first = sample.find_first_not_of(L' ');
    if (first == sample.npos || !limit) return {};
    const auto length = sample.find_last_not_of(L' ') - first + 1;
    auto excerpt = sample.substr(first, std::min(length, limit));
    if (length > limit) {
        // Keep the UTF-16 pair together at the truncation boundary.
        if (excerpt.back() >= 0xd800 && excerpt.back() <= 0xdbff) excerpt.pop_back();
        excerpt += L'…';
    }
    return excerpt;
}

} // namespace wsnip::win
