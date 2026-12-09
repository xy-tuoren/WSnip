#include "core/barcode.hpp"
#include "win/barcode_actions.hpp"
#include "win/image_io.hpp"

#include <chrono>
#include <cstdio>
#include <stdexcept>

namespace {
using namespace wsnip;
using namespace wsnip::win;

void require(bool passed, const char* message) {
    if (!passed) throw std::runtime_error(message);
}

void check_codes(const Image& fixture) {
    constexpr std::array expected{"麦截 / WSnip", "5901234123457", "96385074", "WSNIP128", "WSNIP-39",
                                  "01234565", "Normal Aztec", "Test PDF 417", "A small Data Matrix"};
    require(fixture.width() == 999 && fixture.height() == 900, "barcode fixture loads through WIC");
    const Rect area{83, 71, 83 + fixture.width(), 71 + fixture.height()};
    Image padded(area.right + 90, area.bottom + 75, 0xffffffff);
    for (int y = 0; y < fixture.height(); ++y)
        std::copy_n(fixture.row(y), fixture.width(), padded.row(y + area.top) + area.left);
    for (int index = 0; index < static_cast<int>(expected.size()); ++index) {
        const Rect tile{333 * (index % 3), 300 * (index / 3), 333 * (index % 3 + 1), 300 * (index / 3 + 1)};
        const auto roi = tile.offset(area.left, area.top);
        const auto codes = read_barcodes(padded, roi);
        if (codes.size() != 1 || codes.front().payload != expected[index])
            throw std::runtime_error("failed to decode tile " + std::to_string(index));
        const auto& found = codes.front();
        require(intersect(found.bounds, roi) == found.bounds && !found.bounds.empty(), "selected image bounds map back to screen pixels");
        require(found.qr == (index == 0), "QR label identifies only QR formats");
    }
    const auto multiple = read_barcodes(padded, {area.left, area.top, area.right, area.top + 600});
    require(multiple.size() == 6, "one selection recognizes multiple codes");
    require(read_barcodes(padded, area).size() == max_barcode_hits, "with nine signals, automatic scan caps results at eight");
    require(read_barcodes(padded, {0, 0, 80, 80}).empty(), "selection excludes codes outside it");
    std::stop_source canceled;
    canceled.request_stop();
    require(read_barcodes(padded, area, canceled.get_token()).empty(), "canceled request skips decoding");

    Image large(3391, 3100, 0xffffffff);
    const Rect qr_area{1400, 850, 2399, 1750};
    for (int y = 0; y < 300; ++y) {
        for (int x = 0; x < 333; ++x) {
            for (int dy = 0; dy < 3; ++dy)
                std::fill_n(large.row(qr_area.top + y * 3 + dy) + qr_area.left + x * 3, 3, fixture.row(y)[x]);
        }
    }
    const auto codes = read_barcodes(large, large.bounds());
    require(codes.size() == 1 && codes.front().payload == expected[0] &&
        intersect(codes.front().bounds, qr_area) == codes.front().bounds,
        "large selections downsample and map codes to the original image");

    Image scrolling(333, 5000, 0xffffffff);
    for (int y = 0; y < 300; ++y) std::copy_n(fixture.row(y), scrolling.width(), scrolling.row(y + 4860 - 300));
    const auto tail = read_barcodes(scrolling, scrolling.bounds());
    require(tail.size() == 1 && tail.front().payload == expected[0] && tail.front().bounds.top >= 4560,
        "small QR codes remain readable near the end of a long screenshot");
}

void check_payloads() {
    const auto web = parse_barcode_payload(" HTTPS://example.com/page?tag=foo&mode=bar \r\n");
    require(web.kind == BarcodeContent::Web && web.link == L"HTTPS://example.com/page?tag=foo&mode=bar" &&
        web.preview == L"example.com", "HTTP and HTTPS are explicit browser actions with a visible host");
    for (const auto value : {"file:///C:/test", "javascript:alert(1)", "https:///bad-host", "https://user@evil.example/",
                             "https://good.example\\@evil.example/", "https://exa%6dple.com/", "https://example.com/a\r\nb"}) {
        const auto unsafe = parse_barcode_payload(value);
        require(unsafe.kind == BarcodeContent::Text && unsafe.link.empty(), "non-web and ambiguous links stay copy-only");
    }
    const auto wifi = parse_barcode_payload("WIFI:T:WPA;S:Lab\\;24;P:secret\\:1;H:false;;");
    require(wifi.kind == BarcodeContent::Wifi && wifi.primary_copy == L"secret:1" &&
        wifi.preview == L"Wi-Fi · Lab;24" && wifi.link.empty(), "Wi-Fi exposes the name, with an explicit password copy");
    const auto email = parse_barcode_payload("mailto:demo@example.com?subject=Test");
    require(email.kind == BarcodeContent::Email && email.primary_copy == L"demo@example.com" && !email.link.empty(),
        "email offers address copy and compose");
    require(parse_barcode_payload("tel:+1-202-555-0147").kind == BarcodeContent::Phone, "valid phone action");
    require(parse_barcode_payload("tel:help").link.empty(), "invalid phone remains copy-only");
    require(parse_barcode_payload("麦截 🌗").primary_copy == L"麦截 🌗", "UTF-8 survives Windows clipboard conversion");
}
} // namespace

int main(int argc, char** argv) {
    const auto started = std::chrono::steady_clock::now();
    if (argc != 2 || FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 2;
    int status = 0;
    try {
        check_codes(load_image(argv[1]));
        check_payloads();
        const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
        std::printf("Barcode decoding and actions passed (%lld ms).\n", static_cast<long long>(millis.count()));
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        status = 1;
    }
    CoUninitialize();
    return status;
}
