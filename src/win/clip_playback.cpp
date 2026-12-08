#include "win/clip_playback.hpp"

#include <mfapi.h>
#include <shlwapi.h>
#include <ocidl.h>
#include <wininet.h>
#include <atomic>
#include <cmath>
#include <new>

namespace wsnip::win {
namespace {
class PlaybackEvents final : public IMFMediaEngineNotify {
public:
    explicit PlaybackEvents(HWND window) : window_(window) {}
    void detach() { window_.store(nullptr); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (iid != IID_IUnknown && iid != IID_IMFMediaEngineNotify) return E_NOINTERFACE;
        *result = static_cast<IMFMediaEngineNotify*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto left = --references_;
        if (!left) delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE EventNotify(DWORD event, DWORD_PTR, DWORD) override {
        switch (event) {
        case MF_MEDIA_ENGINE_EVENT_CANPLAY:
        case MF_MEDIA_ENGINE_EVENT_ENDED:
        case MF_MEDIA_ENGINE_EVENT_ERROR:
        case MF_MEDIA_ENGINE_EVENT_SEEKED:
            if (const auto window = window_.load()) PostMessageW(window, clip_playback_event, event, 0);
            break;
        }
        return S_OK;
    }
private:
    std::atomic<ULONG> references_{1};
    std::atomic<HWND> window_;
};
} // namespace

ClipPlayback::~ClipPlayback() {
    if (events_) static_cast<PlaybackEvents*>(events_.Get())->detach();
    if (engine_) engine_->Shutdown();
}

bool ClipPlayback::open(HWND controller, HWND viewport, const std::filesystem::path& path) {
    if (FAILED(runtime_.open(true))) return false;
    ComPtr<IMFMediaEngineClassFactory> factory;
    ComPtr<IMFAttributes> attrs;
    auto* events = new (std::nothrow) PlaybackEvents(controller);
    if (!events) return false;
    events_.Attach(events);
    if (FAILED(CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER,
            IID_IMFMediaEngineClassFactory, reinterpret_cast<void**>(factory.GetAddressOf()))) ||
        FAILED(MFCreateAttributes(&attrs, 2)) || FAILED(attrs->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, events_.Get())) ||
        FAILED(attrs->SetUINT64(MF_MEDIA_ENGINE_PLAYBACK_HWND, reinterpret_cast<UINT_PTR>(viewport))) ||
        FAILED(factory->CreateInstance(0, attrs.Get(), &engine_))) return false;
    wchar_t url[INTERNET_MAX_URL_LENGTH]{};
    DWORD length = static_cast<DWORD>(std::size(url));
    if (FAILED(UrlCreateFromPathW(path.c_str(), url, &length, 0))) return false;
    auto source = SysAllocString(url);
    if (!source) return false;
    const auto status = engine_->SetSource(source);
    SysFreeString(source);
    return SUCCEEDED(status);
}

bool ClipPlayback::play() const { return engine_ && SUCCEEDED(engine_->Play()); }
void ClipPlayback::pause() const { if (engine_) engine_->Pause(); }
void ClipPlayback::mute(bool enabled) const { if (engine_) engine_->SetMuted(enabled); }

bool ClipPlayback::set_speed(ClipSpeed speed) const {
    if (!engine_) return false;
    const auto [n, d] = clip_rate(speed);
    const double rate = static_cast<double>(n) / d;
    return engine_->GetPlaybackRate() == rate || SUCCEEDED(engine_->SetPlaybackRate(rate));
}

bool ClipPlayback::seek(int64_t time) const {
    return engine_ && SUCCEEDED(engine_->SetCurrentTime(static_cast<double>(time) / media_second));
}

int64_t ClipPlayback::position() const {
    const double seconds = engine_ ? engine_->GetCurrentTime() : 0;
    return std::isfinite(seconds) && seconds > 0 && seconds < 1'000'000'000 ? static_cast<int64_t>(seconds * media_second) : 0;
}

void ClipPlayback::resize(Rect viewport, const MFVideoNormalizedRect* crop) const {
    if (!engine_ || viewport.empty()) return;
    ComPtr<IMFMediaEngineEx> advanced;
    if (FAILED(engine_->QueryInterface(IID_IMFMediaEngineEx, reinterpret_cast<void**>(advanced.GetAddressOf())))) return;
    const auto display = native(viewport);
    const MFARGB black{0, 0, 0, 255};
    advanced->UpdateVideoStream(crop, &display, &black);
}

} // namespace wsnip::win
