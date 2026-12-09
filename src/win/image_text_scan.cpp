#include "win/image_text_scan.hpp"
#include "win/ocr_engine.hpp"

namespace wsnip::win {
namespace {
constexpr GUID accessibility_services{0xb5f8350b, 0x0548, 0x48b1, {0xa6, 0xee, 0x88, 0xbd, 0, 0xb4, 0xa5, 0xe7}};
constexpr GUID accessibility_name{0x608d3df8, 0x8128, 0x4aa7, {0xa4, 0x28, 0xf5, 0x5e, 0x49, 0x26, 0x72, 0x91}};
constexpr GUID accessibility_description{0x4d48dfe4, 0xbd3f, 0x491f, {0xa6, 0x48, 0x49, 0x2d, 0x6f, 0x20, 0xc5, 0x88}};
constexpr GUID accessibility_value{0x123fe443, 0x211a, 0x4615, {0x95, 0x27, 0xc4, 0x5a, 0x7e, 0x93, 0x71, 0x7a}};
constexpr std::array accessibility_properties{accessibility_name, accessibility_description, accessibility_value};
std::atomic_uint active_scans{};
WPARAM next_ticket = 0; // Accessed only on the GUI thread.
} // namespace

struct ImageTextScan::Request {
    HWND window;
    UINT message;
    std::shared_ptr<ImageTextScan> scan;
    std::shared_ptr<const Image> image;
    OcrLanguage language;
};

void CALLBACK ImageTextScan::recognize(PTP_CALLBACK_INSTANCE, void* context) noexcept {
    const std::unique_ptr<Request> request(static_cast<Request*>(context));
    auto& scan = *request->scan;
    const auto stop = scan.stop_.get_token();
    try {
        std::wstring_view tag;
        if (request->language == OcrLanguage::Chinese) tag = L"zh-Hans";
        else if (request->language == OcrLanguage::English) tag = L"en-US";
        if (!stop.stop_requested()) {
            auto result = recognize_image_words(*request->image, stop, tag);
            if (result.status == OcrStatus::Complete) scan.text_.load(result.lines);
        }
    } catch (...) {
        scan.text_ = {};
    }
    request->image.reset();
    --active_scans;
    scan.ready_.store(true, std::memory_order_release);
    if (!stop.stop_requested()) PostMessageW(request->window, request->message, scan.ticket_, 0);
}

std::shared_ptr<ImageTextScan> ImageTextScan::start(HWND window, UINT message, std::shared_ptr<const Image> image,
                                                    OcrLanguage language) {
    if (!image || active_scans.load() >= 2) return {};
    auto scan = std::make_shared<ImageTextScan>();
    scan->ticket_ = ++next_ticket;
    // Only the GUI thread starts scans. A canceled worker releases its slot
    // after it has finished using the shared image.
    auto* request = new Request{window, message, scan, std::move(image), language};
    ++active_scans;
    if (TrySubmitThreadpoolCallback(recognize, request, nullptr)) return scan;
    --active_scans;
    delete request;
    return {};
}

bool ImageTextScan::take(WPARAM ticket, ImageText& destination) {
    if (ticket != ticket_ || !ready_.load(std::memory_order_acquire)) return false;
    destination = std::move(text_);
    return true;
}

void ImageTextAccessibility::attach(HWND window, const wchar_t* name, const wchar_t* instructions) {
    if (service_ || FAILED(CoCreateInstance(accessibility_services, nullptr, CLSCTX_INPROC_SERVER,
            IID_IAccPropServices, reinterpret_cast<void**>(service_.GetAddressOf())))) return;
    service_->SetHwndPropStr(window, OBJID_CLIENT, CHILDID_SELF, accessibility_name, name);
    service_->SetHwndPropStr(window, OBJID_CLIENT, CHILDID_SELF, accessibility_description, instructions);
}

void ImageTextAccessibility::announce(HWND window, std::wstring_view selection) {
    if (!service_) return;
    auto snippet = selection.substr(0, 2048);
    if (!snippet.empty() && snippet.back() >= 0xd800 && snippet.back() <= 0xdbff) snippet.remove_suffix(1);
    const std::wstring value(snippet);
    service_->SetHwndPropStr(window, OBJID_CLIENT, CHILDID_SELF, accessibility_value, value.c_str());
    NotifyWinEvent(EVENT_OBJECT_VALUECHANGE, window, OBJID_CLIENT, CHILDID_SELF);
}

void ImageTextAccessibility::clear(HWND window) {
    if (service_ && window) service_->ClearHwndProps(window, OBJID_CLIENT, CHILDID_SELF, accessibility_properties.data(),
        static_cast<int>(accessibility_properties.size()));
    service_.Reset();
}

uint32_t image_text_highlight() {
    if (!high_contrast()) return 0x804178ed;
    const auto highlight = GetSysColor(COLOR_HIGHLIGHT);
    return 0xc0000000 | (uint32_t{GetRValue(highlight)} << 16) | (uint32_t{GetGValue(highlight)} << 8) | GetBValue(highlight);
}

void paint_image_text(Painter& painter, const ImageText& text, Point image_size, Rect placement) {
    const auto selected = text.selected();
    if (selected.empty()) return;
    const auto fill = color(image_text_highlight());
    for (const auto& word : selected) painter.fill(image_text_placement(word.bounds, image_size, placement), fill);
}

} // namespace wsnip::win
