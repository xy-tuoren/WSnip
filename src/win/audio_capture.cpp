#include "win/audio_capture.hpp"
#include "win/diagnostic_log.hpp"
#include "win/recording_status.hpp"

#include <mmreg.h>
#include <cstdlib>
#include <cstdio>

namespace wsnip::win {

int64_t recording_time() {
    static const auto frequency = [] {
        LARGE_INTEGER ticks{};
        QueryPerformanceFrequency(&ticks);
        return ticks.QuadPart;
    }();
    LARGE_INTEGER ticks{};
    QueryPerformanceCounter(&ticks);
    return ticks.QuadPart / frequency * media_second + ticks.QuadPart % frequency * media_second / frequency;
}

HRESULT RecordingAudioCapture::open(RecordingAudio mode) {
    ComPtr<IMMDeviceEnumerator> devices;
    HRESULT status = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&devices));
    if (FAILED(status)) return status;
    if (mode == RecordingAudio::System || mode == RecordingAudio::Both) {
        system_.emplace();
        if (FAILED(status = system_->open(*devices.Get(), eRender))) return status;
    }
    if (mode == RecordingAudio::Microphone || mode == RecordingAudio::Both) {
        mic_.emplace();
        status = mic_->open(*devices.Get(), eCapture);
        if (status == E_ACCESSDENIED) return recording_microphone_access_denied;
        if (FAILED(status)) return status;
    }
    return S_OK;
}

HRESULT RecordingAudioCapture::start() {
    HRESULT status;
    if ((system_ && FAILED(status = system_->start())) || (mic_ && FAILED(status = mic_->start()))) {
        stop();
        return status;
    }
    if (mic_) {
        packets_.start(recording_time());
        ++virtual_test::segments; virtual_test::segment_resets=0; virtual_test::sent=0;
    }
    running_ = true;
    return S_OK;
}

void RecordingAudioCapture::stop() {
    if (running_ && mic_) std::printf("Mic segment #%d packets=%d resets=%d stalled=%d\n",
        virtual_test::segments, virtual_test::sent,virtual_test::segment_resets, int(packets_.stalled()));
    if (system_) system_->stop();
    if (mic_) mic_->stop();
    running_ = false;
}

HRESULT RecordingAudioCapture::mix(AudioTimeline& timeline, int64_t segment_start, int64_t segment_offset,
                                   int64_t end, bool draining) {
    HRESULT status;
    if (system_ && FAILED(status = system_->mix(timeline, segment_start, segment_offset, end))) return status;
    if (!mic_) return S_OK;
    status = mic_->mix(timeline, segment_start, segment_offset, end);
    if (SUCCEEDED(status)) {
        // Loopback may legitimately return no packets while the desktop is quiet.
        // Only recover the chosen microphone, after releasing all outstanding buffers.
        if (draining || !packets_.observe(recording_time(), mic_->delivered())) return S_OK;
        status = mic_->restart();
        if (SUCCEEDED(status)) return S_OK;
    } else if (status != AUDCLNT_E_DEVICE_INVALIDATED && status != AUDCLNT_E_RESOURCES_INVALIDATED) {
        return status;
    }
    // Keep the movie and the loopback track. Do not silently switch to a different mic.
    microphone_failed_ = true;
    mic_.reset();
    log_diagnostic_event(DiagnosticEvent::MicrophoneInterrupted, static_cast<uint32_t>(status));
    return S_OK;
}

RecordingAudioCapture::Endpoint::~Endpoint() { stop(); }

HRESULT RecordingAudioCapture::Endpoint::open(IMMDeviceEnumerator& devices, EDataFlow flow) {
    test_microphone_ = flow == eCapture;
    ComPtr<IMMDevice> endpoint;
    HRESULT status = devices.GetDefaultAudioEndpoint(flow, eMultimedia, &endpoint);
    if (status == HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) {
        return flow == eCapture ? recording_no_default_microphone : recording_no_default_output;
    }
    if (FAILED(status)) return status;
    status = endpoint->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER, nullptr, reinterpret_cast<void**>(client_.GetAddressOf()));
    if (FAILED(status)) return status;
    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = audio_channels;
    format.nSamplesPerSec = audio_rate;
    format.wBitsPerSample = 16;
    format.nBlockAlign = audio_channels * sizeof(int16_t);
    format.nAvgBytesPerSec = audio_rate * format.nBlockAlign;
    DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    if (flow == eRender) flags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
    status = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, media_second, 0, &format, nullptr);
    if (FAILED(status)) return status;
    return client_->GetService(IID_PPV_ARGS(&capture_));
}

HRESULT RecordingAudioCapture::Endpoint::start() {
    has_timestamp_ = false;
    const auto status = client_->Start();
    started_ = SUCCEEDED(status);
    return status;
}

HRESULT RecordingAudioCapture::Endpoint::restart() {
    if (test_microphone_) {
        ++virtual_test::resets; ++virtual_test::segment_resets;
        std::printf("Restart microphone segment=%d after=%d packets\n",virtual_test::segments,virtual_test::sent);
    } else std::puts("Error: reset loopback");
    auto status = client_->Stop();
    if (FAILED(status)) return status;
    started_ = false;
    if (FAILED(status = client_->Reset())) return status;
    return start();
}

void RecordingAudioCapture::Endpoint::stop() {
    if (!started_) return;
    client_->Stop();
    client_->Reset();
    started_ = false;
}

HRESULT RecordingAudioCapture::Endpoint::mix(AudioTimeline& timeline, int64_t segment_start, int64_t segment_offset, int64_t end) {
    delivered_ = false;
    if (test_microphone_ && virtual_test::fault && recording_time()-segment_start >= media_second/5) {
        if (virtual_test::fault==3) return AUDCLNT_E_DEVICE_INVALIDATED;
        if (virtual_test::fault==2 || !virtual_test::segment_resets) return S_OK;
    }
    const auto first_frame = audio_frame_at(segment_offset);
    const auto end_frame = audio_frame_at(end);
    for (int packet = 0; packet < 64; ++packet) {
        UINT32 available{};
        auto status = capture_->GetNextPacketSize(&available);
        if (FAILED(status) || available == 0) return status;
        BYTE* bytes{};
        UINT32 frames{};
        DWORD flags{};
        UINT64 timestamp{};
        status = capture_->GetBuffer(&bytes, &frames, &flags, nullptr, &timestamp);
        if (FAILED(status) || status == AUDCLNT_S_BUFFER_EMPTY) return status;
        if (test_microphone_ && frames) ++virtual_test::sent;
        if (frames) delivered_ = true;
        // Prefer the device timestamp. Some drivers mark the first timestamp
        // invalid or jitter the boundary between consecutive packets.
        const bool has_qpc = timestamp && !(flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR);
        const auto packet_time = has_qpc ? static_cast<int64_t>(timestamp) : recording_time() - audio_media_time(frames);
        int64_t start = audio_frame_at(segment_offset + (packet_time - segment_start));
        if (has_timestamp_ && !(flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) &&
            (!has_qpc || std::abs(start - next_frame_) < audio_rate / 300)) start = next_frame_;
        const auto skip = std::max<int64_t>(0, first_frame - start);
        const auto count = std::min<int64_t>(frames, end_frame - start) - skip;
        if (bytes && count > 0 && !(flags & AUDCLNT_BUFFERFLAGS_SILENT)) {
            const auto* samples = reinterpret_cast<const int16_t*>(bytes) + skip * audio_channels;
            timeline.mix(start + skip, {samples, static_cast<size_t>(count) * audio_channels});
        }
        next_frame_ = start + frames;
        has_timestamp_ = true;
        status = capture_->ReleaseBuffer(frames);
        if (FAILED(status)) return status;
    }
    return S_OK;
}

} // namespace wsnip::win
