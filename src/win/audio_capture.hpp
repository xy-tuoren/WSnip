#pragma once

#include "core/audio_timeline.hpp"
#include "win/graphics.hpp"

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <optional>

namespace wsnip::win {
namespace virtual_test {
inline int fault{}, resets{}, segment_resets{}, segments{}, opened{};
struct Stats { unsigned packets{}, frames{}, silent{}, nonzero{}, mixed{}, jumps{}, late{}, early{}, first{}, last{}; double energy{}; };
inline Stats raw[2];
struct ClockStats { unsigned qpc_missing{}, duplicate{}, blocked{}, lost{}, lead{}, lag{}; };
inline ClockStats clocks[2];
inline std::vector<int16_t> pre_encode;
inline bool synthetic_only{};
}

// WASAPI specifies timestamps in 100 ns units of QueryPerformanceCounter.
int64_t recording_time();

class RecordingAudioCapture {
public:
    HRESULT open(RecordingAudio mode);
    HRESULT start();
    void stop();
    HRESULT mix(AudioTimeline& timeline, int64_t segment_start, int64_t segment_offset, int64_t end, bool draining);
    RecordingAudio interrupted() const;
    bool running() const { return running_; }

private:
    class Endpoint {
    public:
        ~Endpoint();
        HRESULT open(IMMDeviceEnumerator& devices, EDataFlow flow);
        HRESULT start();
        HRESULT restart();
        void stop();
        bool delivered() const { return delivered_; }
        HRESULT mix(AudioTimeline& timeline, int64_t segment_start, int64_t segment_offset, int64_t end);

    private:
        ComPtr<IAudioClient> client_;
        ComPtr<IAudioCaptureClient> capture_;
        int64_t next_frame_{};
        bool has_timestamp_{};
        bool started_{};
        bool delivered_{};
        bool test_microphone_{};
    };

    HRESULT disconnect(RecordingAudio source, HRESULT status, bool restarting = false);
    std::optional<Endpoint> system_;
    std::optional<Endpoint> mic_;
    MicrophonePackets packets_;
    bool microphone_failed_{}, system_failed_{};
    bool activated_{}, running_{};
};

} // namespace wsnip::win
