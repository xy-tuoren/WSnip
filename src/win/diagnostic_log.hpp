#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace wsnip::win {

// The logger accepts fixed event names and numeric statuses only.
enum class DiagnosticEvent {
    Started,
    Exited,
    StartupFailed,
    OperationFailed,
    HotkeyUnavailable,
    CaptureFailed,
    OverlayFailed,
    ScrollStartFailed,
    ScrollCaptureFailed,
    ClipboardWriteFailed,
    ImageSaveFailed,
    RecordingStartFailed,
    RecordingFailed,
    MicrophoneInterrupted,
    SystemAudioInterrupted,
    OfflineOcrFailed,
    RemoteOcrFailed,
    RemoteOcrHttpError,
};

std::filesystem::path diagnostic_log_directory();
bool append_diagnostic_event(const std::filesystem::path& directory, DiagnosticEvent event, uint32_t status = 0) noexcept;
void log_diagnostic_event(DiagnosticEvent event, uint32_t status = 0) noexcept;
std::vector<std::wstring> recent_diagnostic_events(const std::filesystem::path& directory);

} // namespace wsnip::win
