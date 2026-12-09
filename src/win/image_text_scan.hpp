#pragma once

#include "core/image_text.hpp"
#include "win/preferences.hpp"

#include <atomic>
#include <memory>
#include <oleacc.h>
#include <stop_token>

namespace wsnip::win {

// The request owns a read-only image reference. The window can cancel and
// release its scan without waiting for Windows OCR or copying those pixels.
class ImageTextScan {
public:
    static std::shared_ptr<ImageTextScan> start(HWND window, UINT message, std::shared_ptr<const Image> image,
                                                OcrLanguage language);
    void cancel() { stop_.request_stop(); }
    bool take(WPARAM ticket, ImageText& destination);

private:
    struct Request;
    static void CALLBACK recognize(PTP_CALLBACK_INSTANCE, void* context) noexcept;
    WPARAM ticket_{};
    std::stop_source stop_;
    std::atomic_bool ready_{};
    ImageText text_;
};

class ImageTextAccessibility {
public:
    void attach(HWND window, const wchar_t* name, const wchar_t* instructions);
    void announce(HWND window, std::wstring_view selection);
    void clear(HWND window);

private:
    ComPtr<IAccPropServices> service_;
};

uint32_t image_text_highlight();
void paint_image_text(Painter& painter, const ImageText& text, Point image_size, Rect placement);

} // namespace wsnip::win
