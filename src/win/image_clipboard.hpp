#pragma once

#include "win/image_io.hpp"

namespace wsnip::win {

HRESULT make_image_clipboard_data(const Image& image, ComPtr<IDataObject>& object);

class CaptureClipboard {
public:
    void open(HWND owner);
    bool copy(HWND owner, const Image& image);
    void changed();
    void close(HWND owner);

private:
    ComPtr<IDataObject> current_;
    bool listening_{};
};

} // namespace wsnip::win
