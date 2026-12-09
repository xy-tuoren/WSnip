#include "win/preferences_file.hpp"

#include <objbase.h>

namespace wsnip::win {
namespace {
struct File {
    HANDLE handle{INVALID_HANDLE_VALUE};
    ~File() { close(); }
    void close() {
        if (handle == INVALID_HANDLE_VALUE) return;
        CloseHandle(handle);
        handle = INVALID_HANDLE_VALUE;
    }
};
} // namespace

bool export_preferences_file(const std::filesystem::path& destination, const Preferences& settings) {
    const auto data = encode_preferences(settings, PreferencesScope::Portable);
    if (data.empty() || data.size() > preferences_file_limit || destination.empty()) return false;
    GUID id{};
    wchar_t suffix[39]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, suffix, static_cast<int>(std::size(suffix)))) return false;
    const auto temporary = destination.parent_path() / (std::wstring(L".wsnip-") + suffix + L".tmp");
    File out{CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (out.handle == INVALID_HANDLE_VALUE) return false;
    DWORD written{};
    const bool ready = WriteFile(out.handle, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) &&
        written == data.size() && FlushFileBuffers(out.handle);
    out.close();
    if (ready && MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(temporary.c_str());
    return false;
}

bool import_preferences_file(const std::filesystem::path& source, Preferences& settings) {
    File in{CreateFileW(source.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (in.handle == INVALID_HANDLE_VALUE || GetFileType(in.handle) != FILE_TYPE_DISK) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(in.handle, &size) || size.QuadPart <= 0 || size.QuadPart > static_cast<LONGLONG>(preferences_file_limit)) return false;
    std::string data(static_cast<size_t>(size.QuadPart), '\0');
    DWORD read{};
    if (!ReadFile(in.handle, data.data(), static_cast<DWORD>(data.size()), &read, nullptr) || read != data.size()) return false;
    return decode_preferences(data, PreferencesScope::Portable, settings);
}

} // namespace wsnip::win
