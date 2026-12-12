#include "win/diagnostic_log.hpp"
#include "win/diagnostic_report.hpp"
#include "win/settings_tools.hpp"
#include "win/shelf_items.hpp"
#include "wsnip_ids.h"

#include <oleacc.h>

#include <cstdio>
#include <fstream>
#include <stdexcept>

using namespace wsnip::win;
namespace fs = std::filesystem;

namespace {
void check(bool value, const char* description) {
    if (!value) throw std::runtime_error(description);
}

struct TempFolder {
    fs::path path = fs::temp_directory_path() / (L"WSnipLog-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                                               std::to_wstring(GetTickCount64()));
    ~TempFolder() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

void fill_log(const fs::path& path, std::string_view record) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    for (size_t remaining = 64 * 1024; remaining >= record.size(); remaining -= record.size()) {
        file << record;
    }
    file.close();
    check(static_cast<bool>(file), "Fill the current log near its rotation limit");
}

void storage_test() {
    const TempFolder sandbox;
    const auto logs = sandbox.path / L"Logs";
    const auto current = logs / L"wsnip.log";
    const auto previous = logs / L"wsnip.previous.log";
    check(recent_diagnostic_events(logs).empty() && !fs::exists(logs), "Read a missing log without creating files");
    check(!append_diagnostic_event(logs, static_cast<DiagnosticEvent>(999)) && !fs::exists(logs), "Reject unknown event values");
    check(append_diagnostic_event(logs, DiagnosticEvent::Started), "Create the current log on its first event");
    check(append_diagnostic_event(logs, DiagnosticEvent::RecordingFailed, 0x80070005), "Append a numeric failure");
    auto tail = recent_diagnostic_events(logs);
    check(tail.size() == 2 && tail.front().ends_with(L"app.started 0x00000000") &&
          tail.back().ends_with(L"recording.failed 0x80070005"), "Read structured events in write order");
    for (const auto first : {true, false}) {
        const std::string_view old_event = first ? "2026-01-01T00:00:00Z app.started 0x0000002A\n" :
                                                  "2026-01-01T00:00:00Z app.started 0x0000002B\n";
        fill_log(current, old_event);
        check(append_diagnostic_event(logs, DiagnosticEvent::ScrollCaptureFailed, 6), "Rotate and persist the event that filled the log");
        check(fs::file_size(current) < 96 && fs::file_size(previous) <= 64 * 1024 &&
              std::distance(fs::directory_iterator(logs), fs::directory_iterator{}) == 2, "Keep one previous log and a small current log");
        tail = recent_diagnostic_events(logs);
        check(tail.size() == 120 && tail.front().ends_with(first ? L"0x0000002A" : L"0x0000002B") &&
              tail.back().ends_with(L"scroll.capture-failed 0x00000006"), "Bound the report across both logs and replace the old archive");
    }
    std::ofstream untrusted(current, std::ios::binary | std::ios::app);
    untrusted << "2026-01-01T00:00:00Z https://example.invalid/private 0x00000000\n"
              << "2026-01-01T00:00:00Z app.started C:\\private\\file 0x00000000\n"
              << "2026-01-01T00:00:00Z app.started 0x00000000 secret=private\n"
              << "2026-01-01T00:00:00Z app.exited 0x00000009";
    untrusted.close();
    tail = recent_diagnostic_events(logs);
    check(tail.size() == 120 && tail.back().ends_with(L"scroll.capture-failed 0x00000006"),
          "Ignore arbitrary and incomplete lines when reading the event log");
    check(!append_diagnostic_event(current / L"Logs", DiagnosticEvent::Started), "Ignore a failed write without throwing");
    Preferences prefs;
    for (const auto language : {Language::English, Language::Chinese}) {
        prefs.language = language;
        const auto report = build_diagnostic_report(prefs, logs);
        check(report.find(prefs.label(L"最近运行日志（UTC）：120", L"Recent application log (UTC): 120")) != report.npos &&
              report.find(L"scroll.capture-failed 0x00000006") != report.npos, "Append the bounded log with a localized heading");
        check(report.find(L"private") == report.npos && report.find(logs.native()) == report.npos &&
              report.find(L"0x00000009") == report.npos, "Keep arbitrary log text and full paths out of the report");
    }
}

std::wstring caption(HWND control) {
    std::wstring text(static_cast<size_t>(GetWindowTextLengthW(control)) + 1, L'\0');
    text.resize(GetWindowTextW(control, text.data(), static_cast<int>(text.size())));
    return text;
}

bool has_accessible_name(HWND control, std::wstring_view label) {
    ComPtr<IAccessible> accessible;
    if (FAILED(AccessibleObjectFromWindow(control, OBJID_CLIENT, IID_IAccessible,
               reinterpret_cast<void**>(accessible.GetAddressOf())))) return false;
    VARIANT self{};
    self.vt = VT_I4;
    self.lVal = CHILDID_SELF;
    BSTR name{};
    accessible->get_accName(self, &name);
    const bool found = name && std::wstring_view(name).starts_with(label);
    SysFreeString(name);
    return found;
}

struct DialogProbe {
    const Preferences& prefs;
    int step{};
    bool passed{};
    const char* error{};
};
thread_local DialogProbe* probe{};

BOOL CALLBACK check_dialog(HWND dialog, LPARAM) {
    const auto text = GetDlgItem(dialog, IDC_DIAGNOSTIC_TEXT);
    if (!text) return TRUE;
    const auto copy = GetDlgItem(dialog, IDOK);
    const auto logs = GetDlgItem(dialog, IDC_DIAGNOSTIC_OPEN_LOGS);
    const auto close = GetDlgItem(dialog, IDCANCEL);
    const auto fail = [&](const char* error) {
        probe->error = error;
        EndDialog(dialog, IDCANCEL);
        return FALSE;
    };
    try {
        switch (probe->step++) {
        case 0:
            if (!has_accessible_name(logs, probe->prefs.label(L"打开日志", L"Open logs")) ||
                !has_accessible_name(copy, probe->prefs.label(L"复制报告", L"Copy report")))
                return fail("Native controls expose localized accessible names");
            SendMessageW(dialog, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(text), TRUE);
            PostMessageW(text, WM_KEYDOWN, VK_TAB, 0);
            break;
        case 1:
            if (GetFocus() != copy) return fail("Tab from the report reaches Copy report");
            PostMessageW(copy, WM_KEYDOWN, VK_RETURN, 0);
            break;
        case 2:
            if (clipboard_text(dialog) != caption(text) ||
                caption(GetDlgItem(dialog, IDC_DIAGNOSTIC_STATUS)) != probe->prefs.label(L"报告已复制。", L"Report copied."))
                return fail("Copy report puts the visible report on the clipboard");
            PostMessageW(copy, WM_KEYDOWN, VK_TAB, 0);
            break;
        case 3:
            if (GetFocus() != logs) return fail("Tab from Copy report reaches Open logs");
            PostMessageW(logs, WM_KEYDOWN, VK_RETURN, 0);
            break;
        case 4:
            if (caption(GetDlgItem(dialog, IDC_DIAGNOSTIC_STATUS)) !=
                probe->prefs.label(L"无法打开日志文件夹。", L"Couldn't open the logs folder."))
                return fail("An unavailable folder produces localized feedback");
            PostMessageW(logs, WM_KEYDOWN, VK_TAB, 0);
            break;
        default:
            if (GetFocus() != close) return fail("Tab from Open logs reaches Close");
            probe->passed = true;
            PostMessageW(close, WM_KEYDOWN, VK_ESCAPE, 0);
            break;
        }
    } catch (...) { return fail("Read native control state"); }
    return FALSE;
}

void CALLBACK inspect_dialog(HWND, UINT, UINT_PTR, DWORD) {
    EnumThreadWindows(GetCurrentThreadId(), check_dialog, 0);
}

void keyboard_test() {
    Preferences prefs;
    for (const auto language : {Language::English, Language::Chinese}) {
        prefs.language = language;
        DialogProbe state{prefs};
        probe = &state;
        const auto timer = SetTimer(nullptr, 0, 30, inspect_dialog);
        check(timer != 0, "Poll the modal dialog from its own message loop");
        show_diagnostic_report(nullptr, prefs, {});
        KillTimer(nullptr, timer);
        probe = nullptr;
        check(state.passed, state.error ? state.error : "Open and close the native modal dialog");
    }
}
} // namespace

int main(int argc, char**) {
    const bool keyboard = argc == 2;
    if (keyboard && !GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0)) return 77;
    if (FAILED(OleInitialize(nullptr))) return 2;
    struct Ole { ~Ole() { OleUninitialize(); } } ole;
    try {
        if (keyboard) keyboard_test();
        else storage_test();
        std::puts(keyboard ? "Bilingual diagnostic dialog keyboard and accessibility checks passed" :
                            "Diagnostic rotation, report bounds and privacy checks passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
