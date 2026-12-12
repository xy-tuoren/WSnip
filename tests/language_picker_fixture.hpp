#pragma once

#include "loopback_http.hpp"
#include "win/translation_direction.hpp"
#include "wsnip_ids.h"

#include <exception>

namespace wsnip::tests {

// Drive the real modal dialog on its UI thread, including on headless Windows CI.
struct PickerProbe {
    HWND owner;
    const wchar_t* query;
    const wchar_t* expected_code;
    bool confirm;
    bool visited{};
    std::exception_ptr error{};
    static inline thread_local PickerProbe* active{};

    static void CALLBACK visit(HWND, UINT, UINT_PTR timer, DWORD) {
        auto* probe = active;
        if (!probe || probe->visited) return;
        HWND dialog = GetWindow(probe->owner, GW_ENABLEDPOPUP);
        if (dialog == probe->owner || !GetDlgItem(dialog, IDC_PICKER_SEARCH)) return;
        probe->visited = true;
        KillTimer(nullptr, timer);
        try {
            const auto edit = GetDlgItem(dialog, IDC_PICKER_SEARCH), list = GetDlgItem(dialog, IDC_PICKER_LIST);
            SetWindowTextW(edit, L""); // A previously chosen custom target opens ready to edit.
            check(GetFocus() == edit && SendMessageW(list, LB_GETCOUNT, 0, 0) == win::automatic_translation_target,
                  "Open the whole catalog with keyboard focus in the search field");
            SetWindowTextW(edit, L"no-such-language-12345");
            check(!IsWindowEnabled(GetDlgItem(dialog, IDOK)) && SendMessageW(list, LB_GETCOUNT, 0, 0) == 0,
                  "An empty search result disables selection");
            SetWindowTextW(edit, probe->query);
            if (probe->expected_code) {
                const auto row = SendMessageW(list, LB_GETCURSEL, 0, 0);
                const auto index = SendMessageW(list, LB_GETITEMDATA, row, 0);
                check(IsWindowEnabled(GetDlgItem(dialog, IDOK)) && row >= 0 && index >= 0 && index < win::automatic_translation_target &&
                      std::wstring_view(win::translation_languages[index].tag) == probe->expected_code,
                      "Select the intended language by native name or exact code");
            } else {
                check(IsWindowVisible(GetDlgItem(dialog, IDC_PICKER_CUSTOM)) && IsWindowEnabled(GetDlgItem(dialog, IDC_PICKER_CUSTOM)),
                      "A typed style enables the named custom-target action");
            }
        } catch (...) { probe->error = std::current_exception(); }
        const int action = probe->expected_code ? IDOK : IDC_PICKER_CUSTOM;
        SendDlgItemMessageW(dialog, probe->confirm && !probe->error ? action : IDCANCEL, BM_CLICK, 0, 0);
    }
};

inline void search_from_combo(HWND combo, const wchar_t* query, const wchar_t* expected_code, bool confirm, const wchar_t* search_label) {
    const auto row = SendMessageW(combo, CB_FINDSTRINGEXACT, static_cast<WPARAM>(-1), reinterpret_cast<LPARAM>(search_label));
    check(row >= 0, "Find the search command in the native dropdown");
    PickerProbe probe{GetAncestor(combo, GA_ROOT), query, expected_code, confirm};
    PickerProbe::active = &probe;
    const auto timer = SetTimer(nullptr, 0, 15, PickerProbe::visit);
    struct Reset { UINT_PTR timer; ~Reset() { KillTimer(nullptr, timer); PickerProbe::active = nullptr; } } reset{timer};
    check(timer != 0, "Drive the modal language picker");
    SetFocus(combo);
    SendMessageW(combo, CB_SHOWDROPDOWN, TRUE, 0);
    SendMessageW(combo, WM_KEYDOWN, VK_HOME, 1); // pass a normal language without committing it
    SendMessageW(combo, WM_KEYDOWN, VK_END, 1);
    check(SendMessageW(combo, CB_GETCURSEL, 0, 0) == row, "End reaches the search command in the open dropdown");
    SendMessageW(combo, WM_KEYDOWN, VK_RETURN, 1);
    const auto deadline = GetTickCount64() + 2500;
    while (!probe.visited && GetTickCount64() < deadline) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (!probe.visited) MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
    }
    check(probe.visited, "Committing the dropdown command opens the language picker");
    if (probe.error) std::rethrow_exception(probe.error);
}

} // namespace wsnip::tests
