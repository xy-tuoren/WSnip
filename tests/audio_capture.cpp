#include "win/audio_capture.hpp"
#include "win/diagnostic_log.hpp"
#include "win/recording_status.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>

using namespace wsnip;
using namespace wsnip::win;

namespace {
void check(bool value, const char* reason) {
    if (!value) throw std::runtime_error(reason);
}

struct Events {
    int mic{}, system{}, unexpected{};
} events;

// The fixture owns every COM object. A reference left over after the capture
// session closes is an error. No device enumerator is created by the OS.
struct Source final : IMMDevice, IAudioClient, IAudioCaptureClient {
    ULONG refs{1};
    HRESULT on_open{S_OK}, on_start{S_OK}, on_read{S_OK};
    int opens{}, starts{}, stops{}, resets{};
    bool loopback{}, running{}, available{}, silent{};
    static constexpr UINT32 frames = 8;
    UINT64 packet_time{};
    DWORD packet_flags{};
    std::array<int16_t, frames * audio_channels> data{};

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** result) override {
        *result = nullptr;
        if (id == __uuidof(IUnknown) || id == __uuidof(IMMDevice)) *result = static_cast<IMMDevice*>(this);
        if (id == __uuidof(IAudioClient)) *result = static_cast<IAudioClient*>(this);
        if (id == __uuidof(IAudioCaptureClient)) *result = static_cast<IAudioCaptureClient*>(this);
        if (!*result) return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs; }
    HRESULT STDMETHODCALLTYPE Activate(REFIID id, DWORD, PROPVARIANT*, void** result) override {
        ++opens;
        if (FAILED(on_open)) return on_open;
        return QueryInterface(id, result);
    }
    HRESULT STDMETHODCALLTYPE Initialize(AUDCLNT_SHAREMODE mode, DWORD flags, REFERENCE_TIME, REFERENCE_TIME,
                                         const WAVEFORMATEX* format, LPCGUID) override {
        loopback = (flags & AUDCLNT_STREAMFLAGS_LOOPBACK) != 0;
        return mode == AUDCLNT_SHAREMODE_SHARED && format && format->nSamplesPerSec == audio_rate &&
               format->nChannels == audio_channels && format->wBitsPerSample == 16 ? S_OK : E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE GetService(REFIID id, void** result) override { return QueryInterface(id, result); }
    HRESULT STDMETHODCALLTYPE Start() override {
        ++starts;
        running = SUCCEEDED(on_start);
        return on_start;
    }
    HRESULT STDMETHODCALLTYPE Stop() override { ++stops; running = false; return S_OK; }
    HRESULT STDMETHODCALLTYPE Reset() override { ++resets; available = false; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetNextPacketSize(UINT32* count) override {
        *count = available ? frames : 0;
        return running ? on_read : E_UNEXPECTED;
    }
    HRESULT STDMETHODCALLTYPE GetBuffer(BYTE** buffer, UINT32* count, DWORD* flags, UINT64*, UINT64* time) override {
        if (!available) return AUDCLNT_S_BUFFER_EMPTY;
        *buffer = silent ? nullptr : reinterpret_cast<BYTE*>(data.data());
        *count = frames;
        *flags = packet_flags | (silent ? AUDCLNT_BUFFERFLAGS_SILENT : 0);
        *time = packet_time;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ReleaseBuffer(UINT32 count) override {
        available = false;
        return count == frames ? S_OK : E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE OpenPropertyStore(DWORD, IPropertyStore**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetId(LPWSTR*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetState(DWORD*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetBufferSize(UINT32*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetStreamLatency(REFERENCE_TIME*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetCurrentPadding(UINT32*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE IsFormatSupported(AUDCLNT_SHAREMODE, const WAVEFORMATEX*, WAVEFORMATEX**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetMixFormat(WAVEFORMATEX**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDevicePeriod(REFERENCE_TIME*, REFERENCE_TIME*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetEventHandle(HANDLE) override { return E_NOTIMPL; }
};

struct Devices final : IMMDeviceEnumerator {
    Source output, mic;
    AudioTimeline timeline;
    Devices() {
        output.data.fill(1700);
        mic.data.fill(-400);
        events = {};
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE GetDefaultAudioEndpoint(EDataFlow flow, ERole role, IMMDevice** device) override {
        if (role != eMultimedia || (flow != eRender && flow != eCapture)) return E_INVALIDARG;
        *device = flow == eRender ? &output : &mic;
        (*device)->AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EnumAudioEndpoints(EDataFlow, DWORD, IMMDeviceCollection**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDevice(LPCWSTR, IMMDevice**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE RegisterEndpointNotificationCallback(IMMNotificationClient*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE UnregisterEndpointNotificationCallback(IMMNotificationClient*) override { return E_NOTIMPL; }

    void verify(RecordingAudioCapture& capture, int expected, RecordingAudio alert, bool draining = false) {
        output.packet_time = mic.packet_time = media_second + audio_media_time(timeline.cursor());
        output.available = mic.available = true;
        check(capture.running(), "Continue running after a disconnected device");
        check(capture.mix(timeline, media_second, 0, media_second, draining) == S_OK, "Retain the recording");
        check(capture.interrupted() == alert, "Report exactly which inputs were lost");
        std::array<int16_t, Source::frames * audio_channels> mixed{};
        check(timeline.read(timeline.cursor() + Source::frames, mixed) == mixed.size(), "Preserve audio duration even if all sources disappear");
        if (mixed.front() != expected)
            std::cerr << "Frame " << timeline.cursor() - Source::frames << " expected " << expected
                      << ", received " << mixed.front() << '\n';
        check(std::ranges::all_of(mixed, [=](auto sample) { return sample == expected; }), "Preserve every remaining sample");
    }
};

void loss(RecordingAudio missing, bool resume) {
    Devices devices;
    auto& out = devices.output;
    auto& mic = devices.mic;
    const bool no_output = missing != RecordingAudio::Microphone;
    const bool no_mic = missing != RecordingAudio::System;
    {
        RecordingAudioCapture capture;
        check(capture.open(RecordingAudio::Both, devices) == S_OK && capture.start() == S_OK, "Start both inputs");
        check(out.loopback && !mic.loopback, "Select loopback only for the render endpoint");
        devices.verify(capture, 1300, RecordingAudio::None);
        mic.silent = true;
        devices.verify(capture, 1700, RecordingAudio::None);
        mic.silent = false;
        if (resume) capture.stop();
        if (no_output) (resume ? out.on_start : out.on_read) = AUDCLNT_E_RESOURCES_INVALIDATED;
        if (no_mic) (resume ? mic.on_start : mic.on_read) = AUDCLNT_E_DEVICE_INVALIDATED;
        if (resume) check(capture.start() == S_OK, "Resume after losing one or both inputs while paused");
        const int expected = (no_output ? 0 : 1700) - (no_mic ? 0 : 400);
        devices.verify(capture, expected, missing);
        devices.verify(capture, expected, missing, true);
        capture.stop();
        check(capture.start() == S_OK, "Continue without selecting different devices on subsequent resumes");
        devices.verify(capture, expected, missing);
        capture.stop();
        check(out.opens == 1 && mic.opens == 1, "Never open a replacement endpoint");
        check(events.mic == int(no_mic) && events.system == int(no_output) && !events.unexpected,
              "Emit one numeric event for each lost endpoint");
    }
    check(!out.running && !mic.running && out.refs == 1 && mic.refs == 1, "Release both endpoint clients");
}

void missing_packets(bool fail_restart) {
    Devices devices;
    RecordingAudioCapture capture;
    check(capture.open(RecordingAudio::Both, devices) == S_OK && capture.start() == S_OK, "Start a stall test");
    if (fail_restart) devices.mic.on_start = AUDCLNT_E_DEVICE_INVALIDATED;
    // The real packet watchdog runs on the worker clock. No real endpoint
    // receives audio while testing the first missing-packet interval.
    Sleep(350);
    check(capture.mix(devices.timeline, media_second, 0, media_second, true) == S_OK &&
          !devices.mic.resets && !devices.output.resets, "Never reset while draining a segment");
    check(capture.mix(devices.timeline, media_second, 0, media_second, false) == S_OK &&
          capture.interrupted() == RecordingAudio::Microphone, "Mark the microphone after a packet gap");
    check(devices.mic.stops == 1 && devices.mic.resets == 1 && devices.mic.starts == 2 &&
          devices.mic.opens == 1 && !devices.output.resets, "Reset only the existing microphone client");
    if (fail_restart) {
        devices.verify(capture, 1700, RecordingAudio::Microphone);
        check(events.mic == 1 && !events.system && !events.unexpected, "Report an unsuccessful recovery once");
    } else {
        devices.mic.silent = true;
        devices.verify(capture, 1700, RecordingAudio::None);
        devices.mic.silent = false;
        devices.verify(capture, 1300, RecordingAudio::None);
        check(!events.mic && !events.unexpected, "Clear the interruption when delivery resumes, even with silence");
    }
}

void invalid_clock_after_gap(bool flagged) {
    Devices devices;
    RecordingAudioCapture capture;
    check(capture.open(RecordingAudio::Microphone, devices) == S_OK && capture.start() == S_OK, "Open timestamp test");
    const auto origin = recording_time() - media_second / 8;
    auto& mic = devices.mic;
    mic.packet_time = origin;
    mic.available = true;
    check(capture.mix(devices.timeline, origin, 0, media_second, false) == S_OK, "Read a timestamped packet");
    // Advance the writer beyond a gap, using silence to maintain duration.
    std::vector<int16_t> buffer(audio_rate * audio_channels);
    check(devices.timeline.read(audio_rate / 10, buffer) == audio_rate / 10 * audio_channels &&
          buffer.front() == -400, "The first packet is on time");
    const int64_t earliest = audio_frame_at(recording_time() - origin) - Source::frames;
    mic.packet_time = flagged ? origin : 0;
    mic.packet_flags = flagged ? AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR : 0;
    for (const auto level : {-800, -1200}) {
        mic.data.fill(static_cast<int16_t>(level));
        mic.available = true;
        check(capture.mix(devices.timeline, origin, 0, media_second, false) == S_OK, "Read an unstamped packet");
    }
    const auto first = devices.timeline.cursor();
    const auto size = devices.timeline.read(audio_rate, buffer);
    const auto data = std::span(buffer).first(size);
    const auto resumed = std::find(data.begin(), data.end(), -800);
    check(resumed != data.end(), "An invalid timestamp after a gap must not mute all later packets");
    check((resumed - data.begin()) / audio_channels + first >= earliest, "Never fill the preceding silence with later packets");
    check(std::count(data.begin(), data.end(), -800) == Source::frames * audio_channels &&
          std::count(data.begin(), data.end(), -1200) == Source::frames * audio_channels &&
          std::find(data.begin(), data.end(), -1200) - resumed == Source::frames * audio_channels,
          "Consecutive packets remain contiguous after resynchronizing");
}

void overlapping_packets(bool microphone) {
    Devices devices;
    RecordingAudioCapture capture;
    check(capture.open(RecordingAudio::Both, devices) == S_OK && capture.start() == S_OK, "Open timestamp overlap test");
    auto& source = microphone ? devices.mic : devices.output;
    const auto packet = [&](int start, int value, bool discontinuous = true) {
        source.packet_time = media_second + audio_media_time(start);
        source.data.fill(static_cast<int16_t>(value));
        source.packet_flags = discontinuous ? AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY : 0;
        source.available = true;
        check(capture.mix(devices.timeline, media_second, 0, media_second, false) == S_OK, "Mix a discontinuous packet");
    };
    // The other input legitimately shares the same eight samples.
    auto& other = microphone ? devices.output : devices.mic;
    other.available = true;
    other.data.fill(300);
    other.packet_time = media_second;
    packet(0, 1000);
    packet(4, 2000);
    packet(0, 3000);
    packet(4, 2500, false);
    packet(20, 4000);
    std::array<int16_t, 28 * audio_channels> result{};
    check(devices.timeline.read(28, result) == result.size(), "Read overlapping packets");
    for (size_t i = 0; i < result.size(); ++i) {
        const auto frame = i / audio_channels;
        const int expected = frame < 8 ? 1300 : frame < 12 ? 2000 : frame < 20 ? 0 : 4000;
        check(result[i] == expected, "Mix distinct endpoints only once at each timestamp and keep gaps silent");
    }
}

void first_start_and_errors() {
    Devices devices;
    {
        RecordingAudioCapture denied;
        devices.mic.on_open = E_ACCESSDENIED;
        check(denied.open(RecordingAudio::Microphone, devices) == recording_microphone_access_denied, "Report denied mic access");
        devices.mic.on_open = S_OK;
    }
    for (auto* source : {&devices.mic, &devices.output}) {
        RecordingAudioCapture capture;
        check(capture.open(RecordingAudio::Both, devices) == S_OK, "Open both test clients");
        source->on_start = AUDCLNT_E_DEVICE_INVALIDATED;
        check(capture.start() == AUDCLNT_E_DEVICE_INVALIDATED && !capture.running() && !devices.output.running,
              "Do not start a new movie missing a requested input");
        source->on_start = S_OK;
        check(capture.start() == S_OK, "Start the original clients once available");
        source->on_read = E_FAIL;
        AudioTimeline timeline;
        check(capture.mix(timeline, media_second, 0, media_second, false) == E_FAIL, "Do not mask unrelated read failures");
        source->on_read = S_OK;
        capture.stop();
    }
    check(!events.mic && !events.system && !events.unexpected, "Do not misreport startup or non-device errors");
}
} // namespace

void wsnip::win::log_diagnostic_event(DiagnosticEvent event, uint32_t status) noexcept {
    if (event == DiagnosticEvent::MicrophoneInterrupted && status == static_cast<uint32_t>(AUDCLNT_E_DEVICE_INVALIDATED))
        ++events.mic;
    else if (event == DiagnosticEvent::SystemAudioInterrupted && status == static_cast<uint32_t>(AUDCLNT_E_RESOURCES_INVALIDATED))
        ++events.system;
    else ++events.unexpected;
}

int main() try {
    for (bool variant : {false, true}) {
        overlapping_packets(variant);
        invalid_clock_after_gap(variant);
    }
    first_start_and_errors();
    missing_packets(false);
    missing_packets(true);
    for (bool resume : {false, true})
        for (auto source : {RecordingAudio::System, RecordingAudio::Microphone, RecordingAudio::Both}) loss(source, resume);
    std::cout << "WASAPI setup, packet timing, mixing, silence, device loss, pause and cleanup passed\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
