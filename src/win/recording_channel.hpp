#pragma once

#include "win/preferences.hpp"

#include <algorithm>
#include <array>
#include <string_view>

namespace wsnip::win::recording_channel {

inline constexpr std::wstring_view flag = L"--recording-process";
inline constexpr UINT activate = WM_APP + 1;
inline constexpr size_t path_capacity = 32768;
using Path = std::array<wchar_t, path_capacity>;

enum class Request : uint32_t { Ready, Editing, Saved, Copy, Pin, FormatChanged };

// The mapping and the two events are inherited only by the recording process.
// The child writes one request at a time and waits for its reply before reusing it.
struct Shared {
    HWND tray{};
    UINT_PTR ticket{};
    HANDLE requested{};
    HANDLE replied{};
    Rect region;
    Appearance appearance{};
    SurfaceStyle surface_style{SurfaceStyle::Classic};
    Language language{};
    bool cursor{};
    RecordingFormat format{};
    RecordingDefaults defaults;
    RecordingAudioTrackMode audio_tracks{RecordingAudioTrackMode::Mixed};
    Request request{};
    HRESULT status{};
    HWND window{};
    HANDLE frame{};
    Point frame_size;
    Path staging;
    Path folder;
    Path file;
};

inline bool write_path(Path& target, const std::filesystem::path& source) {
    const auto& text = source.native();
    if (text.size() >= target.size()) return false;
    std::ranges::copy(text, target.begin());
    target[text.size()] = 0;
    return true;
}

inline std::filesystem::path read_path(const Path& source) {
    const auto end = std::ranges::find(source, L'\0');
    return end == source.end() ? std::filesystem::path{} : std::filesystem::path(source.begin(), end);
}

inline std::filesystem::path media_path(const std::filesystem::path& staging, bool clip, bool gif) {
    auto file = staging;
    if (clip) file += L"-edit";
    file += gif ? L".gif" : L".mp4";
    return file;
}

} // namespace wsnip::win::recording_channel
