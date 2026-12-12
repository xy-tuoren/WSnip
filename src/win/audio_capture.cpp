#include "win/audio_capture.hpp"
#include "win/recording_status.hpp"

#include <mmreg.h>
#include <cstdlib>
#include <cstdio>
#include <cmath>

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
    running_ = true;
    return S_OK;
}

void RecordingAudioCapture::stop() {
    if (system_) system_->stop();
    if (mic_) mic_->stop();
    running_ = false;
}

HRESULT RecordingAudioCapture::mix(AudioTimeline& timeline, int64_t segment_start, int64_t segment_offset, int64_t end) {
    HRESULT status;
    if (system_ && FAILED(status = system_->mix(timeline, segment_start, segment_offset, end))) return status;
    return mic_ ? mic_->mix(timeline, segment_start, segment_offset, end) : S_OK;
}

RecordingAudioCapture::Endpoint::~Endpoint() { stop(); }

HRESULT RecordingAudioCapture::Endpoint::open(IMMDeviceEnumerator& devices, EDataFlow flow) {
    test_flow = flow;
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

void RecordingAudioCapture::Endpoint::stop() {
    if (!started_) return;
    client_->Stop();
    // Virtual device in the offline QEMU tone fixture. No input content is logged.
    if (GetEnvironmentVariableW(L"WSNIP_VM_SYNTHESIZED_INPUT", nullptr, 0)) {
        int i=0;
        for (auto& s : stats) {
            std::printf("testEndpoint=%s chunk=%d packets=%d samples=%d silent=%d zero=%d late=%d before=%d beyond=%d ts=%d breaks=%d qpcLagMs=%.1f,%.1f,%.1f rms=%.1f\n",
                 test_flow==eCapture?"mic":"sys", i++, s.packets, s.frames, s.silent, s.muted, s.late, s.before, s.beyond, s.errors, s.breaks,
                 s.first_lag/10000.,s.lag_sum/10000./std::max(1,s.packets),s.last_lag/10000., std::sqrt(s.energy/std::max(1,s.frames)));
            s = {};
        }
    }
    client_->Reset();
    started_ = false;
}

HRESULT RecordingAudioCapture::Endpoint::mix(AudioTimeline& timeline, int64_t segment_start, int64_t segment_offset, int64_t end) {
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
        // Prefer the device timestamp. Some drivers mark the first timestamp
        // invalid or jitter the boundary between consecutive packets.
        const bool has_qpc = timestamp && !(flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR);
        const auto packet_time = has_qpc ? static_cast<int64_t>(timestamp) : recording_time() - audio_media_time(frames);
        int64_t start = audio_frame_at(segment_offset + (packet_time - segment_start));
        if (has_timestamp_ && !(flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) &&
            (!has_qpc || std::abs(start - next_frame_) < audio_rate / 300)) start = next_frame_;
        const auto skip = std::max<int64_t>(0, first_frame - start);
        const auto count = std::min<int64_t>(frames, end_frame - start) - skip;
        if (GetEnvironmentVariableW(L"WSNIP_VM_SYNTHESIZED_INPUT", nullptr, 0)) {
            const auto now = recording_time();
            auto& s = stats[std::clamp<int64_t>((now - segment_start) * 2 / media_second, 0, 3)];
            s.last_lag = now - packet_time;
            if (!s.packets) s.first_lag = s.last_lag;
            s.lag_sum += s.last_lag;
            s.packets++;
            s.frames += frames;
            s.silent += (!bytes || (flags & AUDCLNT_BUFFERFLAGS_SILENT)) ? frames : 0;
            s.late += static_cast<int>(std::clamp<int64_t>(timeline.cursor()-start,0,frames));
            s.before += static_cast<int>(std::clamp<int64_t>(skip, 0, frames));
            s.beyond += static_cast<int>(std::clamp<int64_t>(start+frames-end_frame,0,frames));
            s.errors += !has_qpc;
            s.breaks += (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0;
            if(bytes && !(flags & AUDCLNT_BUFFERFLAGS_SILENT)) {
                const auto* raw = reinterpret_cast<const int16_t*>(bytes);
                for (UINT32 f=0; f<frames; ++f) {
                    const int a=raw[f*audio_channels];
                    s.muted += (a==0);
                    s.energy += a*a;
                }
            }
        }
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
