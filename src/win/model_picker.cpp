#include "win/model_picker.hpp"
#include "win/translation_models.hpp"
#include "win/ui_theme.hpp"
#include "wsnip_ids.h"

#include <algorithm>
#include <utility>

namespace wsnip::win {
namespace {
struct Picker {
    const Preferences& prefs;
    std::span<const std::wstring> models;
    std::wstring_view current;
    std::wstring chosen;
};

void filter_models(HWND dialog, const Picker& state) {
    wchar_t query[translation_model_limit + 1]{};
    const auto length = GetDlgItemTextW(dialog, IDC_PICKER_SEARCH, query, static_cast<int>(std::size(query)));
    const auto list = GetDlgItem(dialog, IDC_PICKER_LIST);
    SendMessageW(list, WM_SETREDRAW, FALSE, 0);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    const auto dc = GetDC(list);
    const auto font = reinterpret_cast<HFONT>(SendMessageW(list, WM_GETFONT, 0, 0));
    const auto old_font = dc && font ? SelectObject(dc, font) : nullptr;
    LRESULT selected = 0;
    long extent = 0;
    for (size_t i = 0; i < state.models.size(); ++i) {
        const auto& model = state.models[i];
        if (length && FindStringOrdinal(FIND_FROMSTART, model.c_str(), static_cast<int>(model.size()), query, length, TRUE) < 0)
            continue;
        const auto row = SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(model.c_str()));
        if (row < 0) break;
        SendMessageW(list, LB_SETITEMDATA, row, static_cast<LPARAM>(i));
        if (state.current == model) selected = row;
        SIZE text{};
        if (dc && GetTextExtentPoint32W(dc, model.c_str(), static_cast<int>(model.size()), &text)) extent = std::max(extent, text.cx);
    }
    if (old_font) SelectObject(dc, old_font);
    if (dc) ReleaseDC(list, dc);
    SendMessageW(list, LB_SETHORIZONTALEXTENT, static_cast<WPARAM>(extent + GetSystemMetrics(SM_CXVSCROLL)), 0);
    const auto count = SendMessageW(list, LB_GETCOUNT, 0, 0);
    if (count > 0) SendMessageW(list, LB_SETCURSEL, static_cast<WPARAM>(selected), 0);
    const auto caption = count > 0 ? state.prefs.label(L"可用模型", L"Available models")
        : state.prefs.label(L"无匹配的模型", L"No matching models");
    SetDlgItemTextW(dialog, IDC_PICKER_LIST_LABEL, caption);
    EnableWindow(GetDlgItem(dialog, IDOK), count > 0);
    SendMessageW(list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(list, nullptr, TRUE);
}

INT_PTR CALLBACK picker_proc(HWND dialog, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_INITDIALOG) SetWindowLongPtrW(dialog, DWLP_USER, lp);
    auto* state = reinterpret_cast<Picker*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!state) return FALSE;
    try {
        if (msg == WM_INITDIALOG) {
            const auto& prefs = state->prefs;
            SetWindowTextW(dialog, prefs.label(L"选择模型", L"Choose a model"));
            SetDlgItemTextW(dialog, IDC_PICKER_SEARCH_LABEL, prefs.label(L"搜索模型名称", L"Search model names"));
            SetDlgItemTextW(dialog, IDOK, prefs.label(L"选择", L"Select"));
            SetDlgItemTextW(dialog, IDCANCEL, prefs.label(L"取消", L"Cancel"));
            SendDlgItemMessageW(dialog, IDC_PICKER_SEARCH, EM_SETLIMITTEXT, translation_model_limit, 0);
            filter_models(dialog, *state);
            install_modern_dialog_theme(dialog, prefs.appearance, prefs.surface_style, IDOK);
            SetFocus(GetDlgItem(dialog, IDC_PICKER_SEARCH));
            return FALSE;
        }
        if (msg == WM_CLOSE || (msg == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        }
        if (msg != WM_COMMAND) return FALSE;
        if (LOWORD(wp) == IDC_PICKER_SEARCH && HIWORD(wp) == EN_CHANGE) {
            filter_models(dialog, *state);
            return TRUE;
        }
        if (LOWORD(wp) == IDOK || (LOWORD(wp) == IDC_PICKER_LIST && HIWORD(wp) == LBN_DBLCLK)) {
            const auto list = GetDlgItem(dialog, IDC_PICKER_LIST);
            const auto row = SendMessageW(list, LB_GETCURSEL, 0, 0);
            if (row != LB_ERR) {
                const auto index = SendMessageW(list, LB_GETITEMDATA, static_cast<WPARAM>(row), 0);
                if (index >= 0 && static_cast<size_t>(index) < state->models.size()) {
                    state->chosen = state->models[static_cast<size_t>(index)];
                    EndDialog(dialog, IDOK);
                }
            }
            return TRUE;
        }
    } catch (...) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}
} // namespace

std::wstring choose_translation_model(HWND owner, const Preferences& prefs, std::span<const std::wstring> models,
                                      std::wstring_view current) {
    Picker state{prefs, models, current, {}};
    return DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_SEARCH_PICKER), owner, picker_proc,
                           reinterpret_cast<LPARAM>(&state)) == IDOK ? std::move(state.chosen) : std::wstring{};
}

} // namespace wsnip::win
