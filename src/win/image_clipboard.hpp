#pragma once

#include "win/image_io.hpp"

namespace wsnip::win {

HRESULT make_image_clipboard_data(const Image& image, ComPtr<IDataObject>& object);

class CaptureClipboard {
public:
    void open(HWND owner);
    bool copy(HWND owner, const Image& image, uint64_t* ticket = nullptr);
    Image snapshot(HWND owner, uint64_t ticket) const;
    void changed();
    void close(HWND owner);

private:
    ComPtr<IDataObject> current_;
    uint64_t ticket_{};
    DWORD eager_sequence_{};
    bool listening_{};
};

} // namespace wsnip::win
