#pragma once

#include "core/audio_timeline.hpp"
#include "win/graphics.hpp"

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <optional>

namespace wsnip::win {

// WASAPI specifies timestamps in 100 ns units of QueryPerformanceCounter.
int64_t recording_time();

class RecordingAudioCapture {
public:
    HRESULT open(RecordingAudio mode);
    HRESULT start();
    void stop();
    HRESULT mix(AudioTimeline& timeline, int64_t segment_start, int64_t segment_offset, int64_t end);
    bool running() const { return running_; }

private:
    class Endpoint {
    public:
        ~Endpoint();
        HRESULT open(IMMDeviceEnumerator& devices, EDataFlow flow);
        HRESULT start();
        void stop();
        HRESULT mix(AudioTimeline& timeline, int64_t segment_start, int64_t segment_offset, int64_t end);

    private:
        ComPtr<IAudioClient> client_;
        ComPtr<IAudioCaptureClient> capture_;
        EDataFlow test_flow{};
        struct TestSample {
            int packets{}, frames{}, silent{}, muted{}, late{}, before{}, beyond{}, errors{}, breaks{};
            long long lag_sum{}, last_lag{}, first_lag{};
            double energy{};
        } stats[4]{};
        int64_t next_frame_{};
        bool has_timestamp_{};
        bool started_{};
    };

    std::optional<Endpoint> system_;
    std::optional<Endpoint> mic_;
    bool running_{};
};

} // namespace wsnip::win
