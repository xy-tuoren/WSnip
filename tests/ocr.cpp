#include "win/annotation_view.hpp"
#include "win/ocr_engine.hpp"

#include <iostream>

using namespace wsnip;
using namespace wsnip::win;

int main() {
    std::stop_source stopped;
    stopped.request_stop();
    if (recognize_text({}, stopped.get_token()).status != OcrStatus::Canceled) return 1;

    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 2;
    struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
    Graphics graphics;
    if (!graphics.open()) return 2;
    Image blank(640, 8250, 0xffffffffu);
    Document labels;
    constexpr int count = 24;
    constexpr int row_spacing = 337;
    for (int i = 0; i < count; ++i) {
        Mark text;
        text.tool = Tool::Text;
        text.from = text.to = {48, 110 + i * row_spacing};
        text.text = L"WINDOWS SCREEN CAPTURE";
        text.size = 37;
        text.color = 0xff141414u;
        labels.push(std::move(text));
    }
    const auto image = render_export(graphics, blank, blank.bounds(), labels);
    if (image.empty()) return 2;
    if (recognize_text(image, {}, L"zxx").status != OcrStatus::Unavailable) {
        std::cerr << "An absent explicit OCR language must report Unavailable\n";
        return 3;
    }
    auto result = recognize_text(image, {}, L"en-US");
    if (result.status == OcrStatus::Unavailable) result = recognize_text(image);
    if (result.status == OcrStatus::Unavailable) {
        std::cout << "The Windows OCR engine has no installed language pack\n";
        return 77;
    }
    if (result.status != OcrStatus::Complete || result.lines.size() != count) {
        std::cerr << "Long-image recognition returned " << result.lines.size() << " of " << count
                  << " lines with status " << static_cast<int>(result.status) << '\n';
        return 4;
    }
    for (int i = 0; i < count; ++i) {
        const auto& line = result.lines[i];
        const int expected_top = 110 + i * row_spacing;
        if (line.text.find(L"SCREEN CAPTURE") == std::wstring::npos ||
            line.bounds.left < 47 || line.bounds.left > 80 ||
            line.bounds.top < expected_top || line.bounds.bottom > expected_top + 80) {
            std::wcerr << L"Unexpected text or original-image bounds on line " << i << L": " << line.text
                       << L" at " << line.bounds.left << L", " << line.bounds.top << L"–" << line.bounds.bottom << L'\n';
            return 5;
        }
    }
    std::cout << "Windows OCR recognized and aligned all " << count << " lines of a long image\n";
}
