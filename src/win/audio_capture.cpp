#include "win/audio_capture.hpp"
#include "win/diagnostic_log.hpp"
#include "win/recording_status.hpp"

#include <mmreg.h>
#include <cstdlib>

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
    const auto status = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&devices));
    return FAILED(status) ? status : open(mode, *devices.Get());
}

HRESULT RecordingAudioCapture::open(RecordingAudio mode, IMMDeviceEnumerator& devices) {
    HRESULT status;
    if (mode == RecordingAudio::System || mode == RecordingAudio::Both) {
        system_.emplace();
        if (FAILED(status = system_->open(devices, eRender))) return status;
    }
    if (mode == RecordingAudio::Microphone || mode == RecordingAudio::Both) {
        mic_.emplace();
        status = mic_->open(devices, eCapture);
        if (status == E_ACCESSDENIED) return recording_microphone_access_denied;
        if (FAILED(status)) return status;
    }
    return S_OK;
}

RecordingAudio RecordingAudioCapture::interrupted() const {
    const bool mic = microphone_failed_ || packets_.stalled();
    if (system_failed_) return mic ? RecordingAudio::Both : RecordingAudio::System;
    return mic ? RecordingAudio::Microphone : RecordingAudio::None;
}

HRESULT RecordingAudioCapture::disconnect(RecordingAudio source, HRESULT status, bool restarting) {
    // Opening a recording still requires every requested source. Once it
    // has started, losing a device (even while paused) must not discard the
    // movie. Never substitute a different endpoint without user input.
    if (!activated_ || (!restarting && status != AUDCLNT_E_DEVICE_INVALIDATED &&
                        status != AUDCLNT_E_RESOURCES_INVALIDATED)) return status;
    const bool mic = source == RecordingAudio::Microphone;
    (mic ? mic_ : system_).reset();
    (mic ? microphone_failed_ : system_failed_) = true;
    log_diagnostic_event(mic ? DiagnosticEvent::MicrophoneInterrupted : DiagnosticEvent::SystemAudioInterrupted,
                         static_cast<uint32_t>(status));
    return S_OK;
}

HRESULT RecordingAudioCapture::start() {
    const auto start_source = [&](std::optional<Endpoint>& device, RecordingAudio source) {
        if (!device) return S_OK;
        const auto status = device->start();
        return FAILED(status) ? disconnect(source, status) : S_OK;
    };
    auto status = start_source(system_, RecordingAudio::System);
    if (SUCCEEDED(status)) status = start_source(mic_, RecordingAudio::Microphone);
    if (FAILED(status)) {
        stop();
        return status;
    }
    if (mic_) packets_.start(recording_time());
    activated_ = running_ = true;
    return S_OK;
}

void RecordingAudioCapture::stop() {
    if (system_) system_->stop();
    if (mic_) mic_->stop();
    running_ = false;
}

HRESULT RecordingAudioCapture::mix(AudioTimeline& timeline, int64_t segment_start, int64_t segment_offset,
                                   int64_t end, bool draining) {
    return mix(timeline, nullptr, segment_start, segment_offset, end, draining);
}

HRESULT RecordingAudioCapture::mix(AudioTimeline& system_timeline, AudioTimeline* mic_timeline, int64_t segment_start,
                                   int64_t segment_offset, int64_t end, bool draining) {
    if (system_) {
        const auto status = system_->mix(system_timeline, segment_start, segment_offset, end);
        if (FAILED(status) && FAILED(disconnect(RecordingAudio::System, status))) return status;
    }
    if (!mic_) return S_OK;
    AudioTimeline& mic_target = mic_timeline ? *mic_timeline : system_timeline;
    const auto status = mic_->mix(mic_target, segment_start, segment_offset, end);
    if (FAILED(status)) return disconnect(RecordingAudio::Microphone, status);
    // Loopback may legitimately return no packets while the desktop is quiet.
    // Only recover the chosen microphone, after releasing all outstanding buffers.
    if (draining || !packets_.observe(recording_time(), mic_->delivered())) return S_OK;
    const auto reset = mic_->restart();
    return FAILED(reset) ? disconnect(RecordingAudio::Microphone, reset, true) : S_OK;
}

RecordingAudioCapture::Endpoint::~Endpoint() { stop(); }

HRESULT RecordingAudioCapture::Endpoint::open(IMMDeviceEnumerator& devices, EDataFlow flow) {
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
    const auto first_frame = std::max(audio_frame_at(segment_offset), timeline.cursor());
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
        if (frames) delivered_ = true;
        // Prefer the device timestamp. Some drivers mark the first timestamp
        // invalid or jitter the boundary between consecutive packets.
        const bool has_qpc = timestamp && !(flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR);
        const auto packet_time = has_qpc ? static_cast<int64_t>(timestamp) : recording_time() - audio_media_time(frames);
        int64_t start = audio_frame_at(segment_offset + (packet_time - segment_start));
        // If silence was already committed during a packet gap, the old
        // expected time cannot anchor another run of unstamped packets.
        if (has_timestamp_ && next_frame_ >= first_frame && !(flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) &&
            (!has_qpc || (start + frames > next_frame_ && std::abs(start - next_frame_) < audio_rate / 300)))
            start = next_frame_;
        // Each endpoint owns its own cursor. Never add the same portion of
        // one stream twice when a device reports an overlapping buffer.
        const auto earliest = has_timestamp_ ? std::max(first_frame, next_frame_) : first_frame;
        const auto skip = std::max<int64_t>(0, earliest - start);
        const auto count = std::min<int64_t>(frames, end_frame - start) - skip;
        if (bytes && count > 0 && !(flags & AUDCLNT_BUFFERFLAGS_SILENT)) {
            const auto* samples = reinterpret_cast<const int16_t*>(bytes) + skip * audio_channels;
            timeline.mix(start + skip, {samples, static_cast<size_t>(count) * audio_channels});
        }
        if (count > 0) {
            next_frame_ = start + skip + count;
            has_timestamp_ = true;
        }
        status = capture_->ReleaseBuffer(frames);
        if (FAILED(status)) return status;
    }
    return S_OK;
}

} // namespace wsnip::win
