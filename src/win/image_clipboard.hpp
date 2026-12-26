#pragma once

#include "win/image_io.hpp"

#include <memory>
#include <string>
#include <string_view>

namespace wsnip::win {

HRESULT make_image_clipboard_data(std::shared_ptr<const Image> image, ComPtr<IDataObject>& object,
                                  std::wstring_view filename_template = {});

class CaptureClipboard {
public:
    enum class Copy { Adaptive, WithPath };

    void open(HWND owner, bool adaptive = true);
    bool copy(HWND owner, std::shared_ptr<const Image> image, uint64_t* ticket = nullptr,
              Copy mode = Copy::Adaptive);
    // Paste follows the current clipboard. A snapshot must still match its receipt.
    std::shared_ptr<const Image> paste(HWND owner) const;
    std::shared_ptr<const Image> snapshot(HWND owner, uint64_t ticket) const;
    bool message(UINT message, WPARAM parameter, LPARAM value);
    void set_adaptive(bool enabled);
    void set_filename_template(std::wstring pattern);
    void close(HWND owner);

private:
    static void CALLBACK focus_event(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);
    std::shared_ptr<const Image> owned_image() const;
    void changed();
    void refresh_focus();
    void post_refresh();
    void stop_watching();
    void watch_foreground();
    void watch_editor(DWORD process);
    void request_projection(bool with_path);
    void retry_projection();
    bool project(bool with_path);

    ComPtr<IDataObject> current_;
    uint64_t ticket_{};
    DWORD eager_sequence_{};
    HWND owner_{};
    HWND announced_foreground_{};
    HWND probed_window_{};
    HWINEVENTHOOK foreground_hook_{};
    HWINEVENTHOOK editor_hook_{};
    DWORD editor_process_{};
    WPARAM probe_{};
    uint64_t focus_revision_{};
    uint64_t probe_revision_{};
    uint64_t projection_revision_{};
    unsigned foreground_retries_{};
    unsigned projection_retries_{};
    bool listening_{};
    bool adaptive_{true};
    bool forced_path_{};
    bool refresh_posted_{};
    bool requested_path_{};
    std::wstring filename_template_;
};

} // namespace wsnip::win
