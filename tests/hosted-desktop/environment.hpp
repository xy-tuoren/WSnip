#pragma once

#include <windows.h>

#include <cwchar>
#include <iterator>
#include <string>
#include <string_view>

namespace desktop_test {
inline bool hosted() {
    wchar_t value[128]{};
    const auto environment = [&](const wchar_t* key, std::wstring_view expected) {
        const auto size = GetEnvironmentVariableW(key, value, static_cast<DWORD>(std::size(value)));
        return size && size < std::size(value) &&
               CompareStringOrdinal(value, static_cast<int>(size), expected.data(), static_cast<int>(expected.size()), TRUE) == CSTR_EQUAL;
    };
    if (environment(L"RUNNER_ENVIRONMENT", L"github-hosted")) return true;

    // The disconnected x64 guest has no runner environment. Require both
    // its disposable test account and the read-only fixture drive.
    if (!environment(L"COMPUTERNAME", L"WSNIP-QA") || !environment(L"USERNAME", L"WSnipQA") ||
        GetEnvironmentVariableW(L"WSNIP_EVALUATION_DRIVE", value, static_cast<DWORD>(std::size(value))) != 3 ||
        value[1] != L':' || value[2] != L'\\' || GetDriveTypeW(value) != DRIVE_CDROM) return false;
    const auto marker = std::wstring(value) + L"wsnip-client\\boot-baseline";
    return GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES;
}

inline bool hosted_view_desktop() {
    wchar_t name[128]{}, runner[32]{};
    DWORD bytes{};
    BOOL active{};
    const auto desktop = GetThreadDesktop(GetCurrentThreadId());
    return hosted() &&
           GetEnvironmentVariableW(L"RUNNER_ENVIRONMENT", runner, static_cast<DWORD>(std::size(runner))) == std::size(L"github-hosted") - 1 &&
           !std::wcscmp(runner, L"github-hosted") &&
           GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof(name), &bytes) &&
           std::wstring_view(name).starts_with(L"WSnipTest-") &&
           GetUserObjectInformationW(desktop, UOI_IO, &active, sizeof(active), nullptr) && active;
}

} // namespace desktop_test
