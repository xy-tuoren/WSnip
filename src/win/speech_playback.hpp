#pragma once

#include <windows.h>
#include <wrl/client.h>

#include <string>
#include <string_view>
#include <vector>

struct ISpVoice;

namespace wsnip::win {

enum class SpeechStart { Started, Empty, NoVoice, Failed };
enum class SpeechEnd { Pending, Complete, Failed };

// Enumerate installed Windows SAPI voice display names on demand (zero idle residency).
std::vector<std::wstring> enumerate_speech_voices();

// Owned by the window's COM apartment. No voice or audio device is open until start().
class SpeechPlayback {
public:
    SpeechPlayback();
    ~SpeechPlayback();
    SpeechPlayback(const SpeechPlayback&) = delete;
    SpeechPlayback& operator=(const SpeechPlayback&) = delete;

    SpeechStart start(HWND window, UINT event_message, std::wstring_view text, const wchar_t* language = nullptr,
                      std::wstring_view preferred_voice = {});
    SpeechEnd receive_events();
    void stop() noexcept;

private:
    Microsoft::WRL::ComPtr<ISpVoice> voice_;
    ULONG stream_{};
};

} // namespace wsnip::win
