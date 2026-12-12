#include "win/diagnostic_report.hpp"

#include "win/diagnostic_faults.hpp"
#include "win/diagnostic_log.hpp"
#include "win/ocr_service.hpp"
#include "win/screen.hpp"

#include <algorithm>
#include <cstring>
#include <cwchar>

namespace wsnip::win {
namespace {
std::wstring system_version(const Preferences& prefs) {
    const auto library = GetModuleHandleW(L"ntdll.dll");
    const auto symbol = library ? GetProcAddress(library, "RtlGetVersion") : nullptr;
    using VersionQuery = LONG (WINAPI*)(OSVERSIONINFOW*);
    VersionQuery query{};
    static_assert(sizeof(query) == sizeof(symbol));
    std::memcpy(&query, &symbol, sizeof(query));
    OSVERSIONINFOW version{};
    version.dwOSVersionInfoSize = sizeof(version);
    if (!query || query(&version) != 0) return prefs.label(L"无法读取", L"unavailable");
    return std::to_wstring(version.dwMajorVersion) + L"." + std::to_wstring(version.dwMinorVersion) + L"." + std::to_wstring(version.dwBuildNumber);
}

const wchar_t* architecture(USHORT machine, const Preferences& prefs) {
    switch (machine) {
    case IMAGE_FILE_MACHINE_AMD64: return L"x64";
    case IMAGE_FILE_MACHINE_ARM64: return L"Arm64";
    case IMAGE_FILE_MACHINE_I386: return L"x86";
    default: return prefs.label(L"未知", L"unknown");
    }
}

struct DisplayList {
    const Preferences& prefs;
    std::wstring text;
    size_t count{};
};

BOOL CALLBACK describe_display(HMONITOR monitor, HDC, LPRECT, LPARAM data) try {
    auto& displays = *reinterpret_cast<DisplayList*>(data);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info)) return TRUE;
    const auto& bounds = info.rcMonitor;
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    const int dpi = monitor_dpi({bounds.left, bounds.top});
    auto description = L"  " + std::to_wstring(++displays.count) + L". " + std::to_wstring(bounds.right - bounds.left) + L" × " +
        std::to_wstring(bounds.bottom - bounds.top) + displays.prefs.label(L"，缩放 ", L" at ") + std::to_wstring(MulDiv(dpi, 100, 96)) + L"%";
    if (EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1)
        description += L", " + std::to_wstring(mode.dmDisplayFrequency) + L" Hz";
    description += displays.prefs.label(L"，原点 (", L", origin (") + std::to_wstring(bounds.left) + L", " + std::to_wstring(bounds.top) + L")";
    if (info.dwFlags & MONITORINFOF_PRIMARY) description += displays.prefs.label(L" [主显示器]", L" [primary]");
    displays.text += description + L"\r\n";
    return TRUE;
} catch (...) { return FALSE; }

} // namespace

std::wstring build_diagnostic_report(const Preferences& prefs, const std::filesystem::path& log_directory) {
    USHORT process{}, native{};
    IsWow64Process2(GetCurrentProcess(), &process, &native);
    DWORD process_handles{};
    GetProcessHandleCount(GetCurrentProcess(), &process_handles);
    DisplayList displays{prefs, {}};
    EnumDisplayMonitors(nullptr, nullptr, describe_display, reinterpret_cast<LPARAM>(&displays));
    const auto shortcuts = std::ranges::count_if(prefs.hotkeys, [](Hotkey key) { return key.key != 0; });
    size_t ocr_services = 0;
    for (int i = 0; i < static_cast<int>(OcrService::Count); ++i)
        if (configured_ocr_service(static_cast<OcrService>(i))) ++ocr_services;
    const auto models = std::ranges::count_if(prefs.translation_profiles.entries, [](const auto& entry) { return entry.connection.enabled; });
    constexpr std::array formats{L"PNG", L"JPEG", L"BMP", L"TIFF", L"HEIC", L"AVIF"};
    const auto format = static_cast<size_t>(prefs.format);
    std::wstring report = prefs.label(L"WSnip 诊断报告\r\n\r\n", L"WSnip diagnostic report\r\n\r\n");
    const auto field = [&](const wchar_t* zh, const wchar_t* en, std::wstring_view value) {
        report += prefs.label(zh, en);
        report += prefs.label(L"：", L": ");
        report += value;
        report += L"\r\n";
    };
    const auto status = [&](bool enabled) {
        return enabled ? prefs.label(L"开", L"on") : prefs.label(L"关", L"off");
    };
    field(L"应用版本", L"App version", WSNIP_VERSION);
    field(L"应用架构", L"App architecture", architecture(process == IMAGE_FILE_MACHINE_UNKNOWN ? native : process, prefs));
    field(L"Windows", L"Windows", system_version(prefs) + L" (" + architecture(native, prefs) + L")");
    field(L"显示器", L"Displays", std::to_wstring(displays.count));
    report += displays.text + L"\r\n";
    field(L"进程句柄", L"Process handles", std::to_wstring(process_handles));
    field(L"GDI 对象", L"GDI objects", std::to_wstring(GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS)));
    field(L"USER 对象", L"USER objects", std::to_wstring(GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS)));
    field(L"已配置的快捷键", L"Configured shortcuts", std::to_wstring(shortcuts));
    field(L"图片格式", L"Image format", format < formats.size() ? formats[format] : prefs.label(L"未知", L"unknown"));
    field(L"按 100% 缩放保存", L"Save at 100% scale", status(prefs.save_at_100_percent));
    field(L"录屏光标", L"Recording cursor", status(prefs.recording_cursor));
    field(L"自适应剪贴板", L"Adaptive clipboard", status(prefs.adaptive_image_clipboard));
    field(L"划词悬浮译标", L"Selection translation button", status(prefs.selection_bubble));
    field(L"已配置的云识字服务", L"Configured cloud OCR services", std::to_wstring(ocr_services));
    field(L"已启用的模型服务", L"Enabled model services", std::to_wstring(models));
    const auto faults = recent_application_faults();
    report += L"\r\n";
    field(L"近期崩溃和卡死（最近 14 天，UTC）", L"Recent crashes and hangs (14 days, UTC)",
          faults ? std::to_wstring(faults->size()) : prefs.label(L"无法读取", L"unavailable"));
    if (faults) {
        for (const auto& fault : *faults) {
            const auto& t = fault.utc;
            wchar_t time[32]{};
            swprintf_s(time, L"%04d-%02d-%02dT%02d:%02d:%02dZ  ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
            report += time;
            report += fault.hang ? prefs.label(L"卡死", L"Hang") : prefs.label(L"崩溃", L"Crash");
            report += L"\r\n";
        }
    }
    const auto events = recent_diagnostic_events(log_directory);
    report += L"\r\n";
    field(L"最近运行日志（UTC）", L"Recent application log (UTC)", std::to_wstring(events.size()));
    for (const auto& event : events) report += event + L"\r\n";
    return report;
}

} // namespace wsnip::win
