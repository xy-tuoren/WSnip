#include "win/diagnostic_log.hpp"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string_view>
#include <utility>

namespace wsnip::win {
namespace {
constexpr auto current_name = L"wsnip.log";
constexpr auto previous_name = L"wsnip.previous.log";
constexpr DWORD file_limit = 64 * 1024;
constexpr size_t report_limit = 120;
using Event = DiagnosticEvent;
constexpr std::pair<Event, std::string_view> events[]{
    {Event::Started, "app.started"},
    {Event::Exited, "app.exited"},
    {Event::StartupFailed, "app.startup-failed"},
    {Event::OperationFailed, "app.operation-failed"},
    {Event::HotkeyUnavailable, "hotkey.unavailable"},
    {Event::CaptureFailed, "capture.failed"},
    {Event::OverlayFailed, "capture.overlay-failed"},
    {Event::ScrollStartFailed, "scroll.start-failed"},
    {Event::ScrollCaptureFailed, "scroll.capture-failed"},
    {Event::ClipboardWriteFailed, "clipboard.write-failed"},
    {Event::ImageSaveFailed, "export.image-save-failed"},
    {Event::RecordingStartFailed, "recording.start-failed"},
    {Event::RecordingFailed, "recording.failed"},
    {Event::MicrophoneInterrupted, "recording.microphone-interrupted"},
    {Event::SystemAudioInterrupted, "recording.system-audio-interrupted"},
    {Event::OfflineOcrFailed, "ocr.offline-failed"},
    {Event::RemoteOcrFailed, "ocr.remote-failed"},
    {Event::RemoteOcrHttpError, "ocr.remote-http-error"},
};
std::mutex log_mutex;

struct CloseFile {
    void operator()(HANDLE file) const noexcept { CloseHandle(file); }
};
using File = std::unique_ptr<void, CloseFile>;

File open_log_file(const std::filesystem::path& path, DWORD access, DWORD sharing, DWORD disposition) {
    File file;
    const auto handle = CreateFileW(path.c_str(), access, sharing, nullptr, disposition,
                                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return file;
    file.reset(handle);
    BY_HANDLE_FILE_INFORMATION attrs{};
    if (!GetFileInformationByHandle(file.get(), &attrs) || (attrs.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) file.reset();
    return file;
}

bool append_record(const std::filesystem::path& directory, std::string_view record) {
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error) return false;
    const auto current = directory / current_name;
    const auto open = [&] { return open_log_file(current, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, OPEN_ALWAYS); };
    auto file = open();
    LARGE_INTEGER size{};
    if (!file || !GetFileSizeEx(file.get(), &size)) return false;
    if (size.QuadPart > file_limit - static_cast<LONGLONG>(record.size())) {
        if (!MoveFileExW(current.c_str(), (directory / previous_name).c_str(), MOVEFILE_REPLACE_EXISTING)) return false;
        file = open();
        if (!file || !GetFileSizeEx(file.get(), &size) || size.QuadPart > file_limit - static_cast<LONGLONG>(record.size())) return false;
    }
    // Opening without FILE_SHARE_WRITE keeps a second writer out between the size check and append.
    DWORD written{};
    return SetFilePointerEx(file.get(), {}, nullptr, FILE_END) &&
           WriteFile(file.get(), record.data(), static_cast<DWORD>(record.size()), &written, nullptr) && written == record.size();
}

bool is_record(std::string_view line) {
    constexpr std::string_view timestamp_pattern = "0000-00-00T00:00:00Z ";
    constexpr size_t code_size = 10;
    if (line.size() <= timestamp_pattern.size() + 1 + code_size) return false;
    for (size_t i = 0; i < timestamp_pattern.size(); ++i) {
        const auto ch = line[i];
        if (timestamp_pattern[i] == '0' ? (ch < '0' || ch > '9') : ch != timestamp_pattern[i]) return false;
    }
    const auto code = line.substr(line.size() - code_size);
    if (line[line.size() - code_size - 1] != ' ' || !code.starts_with("0x")) return false;
    if (!std::ranges::all_of(code.substr(2), [](char ch) { return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'F'); })) return false;
    const auto event = line.substr(timestamp_pattern.size(), line.size() - timestamp_pattern.size() - 1 - code_size);
    return std::ranges::any_of(events, [event](const auto& entry) { return entry.second == event; });
}

void collect_events(const std::filesystem::path& path, std::vector<std::wstring>& tail) {
    auto file = open_log_file(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, OPEN_EXISTING);
    LARGE_INTEGER size{};
    if (!file || !GetFileSizeEx(file.get(), &size) || size.QuadPart <= 0 || size.QuadPart > file_limit) return;
    std::string buffer(static_cast<size_t>(size.QuadPart), '\0');
    DWORD read{};
    if (!ReadFile(file.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) return;
    const std::string_view bytes(buffer.data(), read);
    auto end = bytes.rfind('\n');
    while (end != bytes.npos && end > 0 && tail.size() < report_limit) {
        const auto preceding = bytes.rfind('\n', end - 1);
        const auto start = preceding == bytes.npos ? 0 : preceding + 1;
        const auto line = bytes.substr(start, end - start);
        // Only structured records can be copied from disk into the report.
        if (is_record(line)) tail.emplace_back(line.begin(), line.end());
        end = preceding;
    }
}
} // namespace

std::filesystem::path diagnostic_log_directory() {
    PWSTR path{};
    const auto status = SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &path);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> folder(path, CoTaskMemFree);
    if (FAILED(status) || !folder) return {};
    return std::filesystem::path(folder.get()) / L"WSnip" / L"Logs";
}

bool append_diagnostic_event(const std::filesystem::path& directory, DiagnosticEvent event, uint32_t status) noexcept try {
    const auto entry = std::ranges::find_if(events, [event](const auto& item) { return item.first == event; });
    if (directory.empty() || entry == std::end(events)) return false;
    const std::lock_guard lock(log_mutex);
    SYSTEMTIME utc{};
    GetSystemTime(&utc);
    char line[96]{};
    const auto length = std::snprintf(line, std::size(line), "%04u-%02u-%02uT%02u:%02u:%02uZ %s 0x%08X\n",
        static_cast<unsigned>(utc.wYear), static_cast<unsigned>(utc.wMonth), static_cast<unsigned>(utc.wDay),
        static_cast<unsigned>(utc.wHour), static_cast<unsigned>(utc.wMinute), static_cast<unsigned>(utc.wSecond),
        entry->second.data(), static_cast<unsigned>(status));
    return length > 0 && static_cast<size_t>(length) < std::size(line) && append_record(directory, {line, static_cast<size_t>(length)});
} catch (...) { return false; }

void log_diagnostic_event(DiagnosticEvent event, uint32_t status) noexcept try {
    append_diagnostic_event(diagnostic_log_directory(), event, status);
} catch (...) {}

std::vector<std::wstring> recent_diagnostic_events(const std::filesystem::path& directory) {
    if (directory.empty()) return {};
    const std::lock_guard lock(log_mutex);
    std::vector<std::wstring> tail;
    collect_events(directory / current_name, tail);
    if (tail.size() < report_limit) collect_events(directory / previous_name, tail);
    std::ranges::reverse(tail);
    return tail;
}

} // namespace wsnip::win
