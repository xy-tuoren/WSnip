#include "win/audio_capture.hpp"
#include "win/diagnostic_log.hpp"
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
    ++virtual_test::segments;virtual_test::segment_resets=0;
    for(auto& s : virtual_test::raw) s={};
    for(auto& s : virtual_test::clocks) s={};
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
    if(running_) for(int k=0;k<2;++k){
        const auto& s=virtual_test::raw[k];
        const auto& timing=virtual_test::clocks[k];
        if (s.packets) std::printf("Timing segment=%d mic=%d invalid=%u duplicates=%u delayed=%u missing=%u maxLead=%u maxLag=%u\n",
            virtual_test::segments,k,timing.qpc_missing,timing.duplicate,timing.blocked,timing.lost,timing.lead,timing.lag);
        std::printf("Raw segment=%d mic=%d packets=%u samples=%u silent=%u nonzero=%u mixed=%u jumps=%u late=%u early=%u rangeMs=%u..%u rms=%.2f\n",
             virtual_test::segments,k,s.packets,s.frames,s.silent,s.nonzero,s.mixed,s.jumps,s.late,s.early,s.first,s.last,std::sqrt(s.energy/std::max(s.frames,1u)));
    }
    if (system_) system_->stop();
    if (mic_) mic_->stop();
    running_ = false;
}

HRESULT RecordingAudioCapture::mix(AudioTimeline& timeline, int64_t segment_start, int64_t segment_offset,
                                   int64_t end, bool draining) {
    if (system_) {
        const auto status = system_->mix(timeline, segment_start, segment_offset, end);
        if (FAILED(status) && FAILED(disconnect(RecordingAudio::System, status))) return status;
    }
    if (!mic_) return S_OK;
    const auto status = mic_->mix(timeline, segment_start, segment_offset, end);
    if (FAILED(status)) return disconnect(RecordingAudio::Microphone, status);
    // Loopback may legitimately return no packets while the desktop is quiet.
    // Only recover the chosen microphone, after releasing all outstanding buffers.
    if (draining || !packets_.observe(recording_time(), mic_->delivered())) return S_OK;
    const auto reset = mic_->restart();
    return FAILED(reset) ? disconnect(RecordingAudio::Microphone, reset, true) : S_OK;
}

RecordingAudioCapture::Endpoint::~Endpoint() { stop(); }

HRESULT RecordingAudioCapture::Endpoint::open(IMMDeviceEnumerator& devices, EDataFlow flow) {
    test_microphone_ = flow == eCapture;
    ++virtual_test::opened;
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
    const int f=virtual_test::fault;
    if (virtual_test::segments == 2 && (f == 6 || (f == 4 && test_microphone_) || (f == 7 && !test_microphone_)))
        return test_microphone_ ? AUDCLNT_E_DEVICE_INVALIDATED : AUDCLNT_E_RESOURCES_INVALIDATED;
    if(f==8 && test_microphone_) return AUDCLNT_E_DEVICE_INVALIDATED;
    const auto status = client_->Start();
    started_ = SUCCEEDED(status);
    return status;
}

HRESULT RecordingAudioCapture::Endpoint::restart() {
    if (test_microphone_) {
        ++virtual_test::resets; ++virtual_test::segment_resets;
        std::printf("Restart microphone segment=%d after=%u packets\n",virtual_test::segments,virtual_test::raw[1].packets);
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
    const auto fault=virtual_test::fault;
    if (fault && recording_time()-segment_start >= media_second/5) {
        if ((test_microphone_ && fault==3) || (!test_microphone_ && fault==5)) return AUDCLNT_E_DEVICE_INVALIDATED;
        if (test_microphone_ && (fault==2 || (fault==1 && !virtual_test::segment_resets))) return S_OK;
    }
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
        auto& stats=virtual_test::raw[test_microphone_?1:0];
        ++stats.packets;
        stats.frames+=frames;
        if (flags&AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) stats.jumps++;
        const auto arrival=static_cast<unsigned>((recording_time()-segment_start)/(media_second/1000));
        if (!bytes || (flags&AUDCLNT_BUFFERFLAGS_SILENT)) stats.silent+=frames;
        else for(unsigned j=0;j<frames;++j){
            const auto v=reinterpret_cast<const int16_t*>(bytes)[j*2];
            stats.energy+=double(v)*v;
            if(v){
                const auto ms=arrival;
                if(!stats.nonzero)stats.first=ms;
                stats.last=ms;++stats.nonzero;
            }
        }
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
        auto& timing=virtual_test::clocks[test_microphone_?1:0];
        if(!has_qpc) ++timing.qpc_missing;
        if(has_timestamp_){
            const int64_t delta=start-next_frame_;
            if(delta<0){++timing.duplicate;timing.lead=std::max(timing.lead,static_cast<unsigned>(-delta));}
            if(delta>0){++timing.blocked;timing.lost+=static_cast<unsigned>(delta);timing.lag=std::max(timing.lag,static_cast<unsigned>(delta));}
        }
        // Each endpoint owns its own cursor. Never add the same portion of
        // one stream twice when a device reports an overlapping buffer.
        const auto earliest = has_timestamp_ ? std::max(first_frame, next_frame_) : first_frame;
        const auto skip = std::max<int64_t>(0, earliest - start);
        const auto count = std::min<int64_t>(frames, end_frame - start) - skip;
        if (bytes && count > 0 && !(flags & AUDCLNT_BUFFERFLAGS_SILENT)) {
            const auto* samples = reinterpret_cast<const int16_t*>(bytes) + skip * audio_channels;
            stats.late+=static_cast<unsigned>(std::clamp<int64_t>(timeline.cursor()-start-skip,0,count));
            stats.early+=static_cast<unsigned>(std::clamp<int64_t>(start+skip+count-end_frame,0,count));
            stats.mixed+=static_cast<unsigned>(count);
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
