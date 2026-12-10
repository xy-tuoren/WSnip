#pragma once

#include "win/preferences.hpp"

#include <functional>
#include <memory>

namespace wsnip::win {

inline constexpr UINT recording_process_request = WM_APP + 24;
inline constexpr UINT recording_process_done = WM_APP + 25;

class RecordingProcess {
public:
    RecordingProcess();
    ~RecordingProcess();
    bool start(HWND tray, Rect region, const Preferences& prefs);
    bool matches(WPARAM ticket) const;
    bool editing() const;
    void activate(bool focus_only) const;
    void close();
    HRESULT result() const;
    void receive(Preferences& prefs, const std::function<bool(Image)>& pin,
                 const std::function<void(const std::filesystem::path&)>& saved,
                 const std::function<HRESULT(const std::filesystem::path&, bool)>& copy);

private:
    struct Running;
    std::shared_ptr<Running> running_;
};

std::optional<int> run_recording_process(std::wstring_view command_line);

} // namespace wsnip::win
