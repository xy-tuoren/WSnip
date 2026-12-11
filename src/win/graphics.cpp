#include "win/graphics.hpp"

#include "core/recording.hpp"

#include <cmath>
#include <stdexcept>

namespace wsnip::win {

HBITMAP fit_thumbnail_bitmap(const Image& image, Point slot) {
    if (image.empty() || slot.x <= 0 || slot.y <= 0) return nullptr;
    const auto area = aspect_fit_rect({0, 0, slot.x, slot.y}, {image.width(), image.height()});
    const auto scaled = scale_recording_frame(image, {area.width(), area.height()});
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = slot.x;
    info.bmiHeader.biHeight = -slot.y;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* data{};
    const auto bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &data, nullptr, 0);
    if (!bitmap) return nullptr;
    auto* pixels = static_cast<uint32_t*>(data);
    std::fill_n(pixels, static_cast<size_t>(slot.x) * slot.y, 0u);
    for (int y = 0; y < scaled.height(); ++y) {
        std::copy_n(scaled.row(y), scaled.width(), pixels + (area.top + y) * slot.x + area.left);
    }
    return bitmap;
}

bool Graphics::open() {
    return SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf())) &&
        SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                      reinterpret_cast<IUnknown**>(type.GetAddressOf())));
}

ComPtr<IDWriteTextLayout> Graphics::layout(std::wstring_view text, float size, bool semibold,
                                          float width, float height) const {
    ComPtr<IDWriteTextFormat> format;
    const auto weight = semibold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
    if (FAILED(type->CreateTextFormat(L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                      DWRITE_FONT_STRETCH_NORMAL, size, L"", &format))) return {};
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    ComPtr<IDWriteTextLayout> result;
    type->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), format.Get(), width, height, &result);
    return result;
}

ComPtr<IWICImagingFactory> imaging_factory() {
    ComPtr<IWICImagingFactory> factory;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    return factory;
}

ComPtr<ID2D1Bitmap> make_bitmap(ID2D1RenderTarget& target, const Image& image) {
    return make_bitmap(target, image, image.bounds());
}

ComPtr<ID2D1Bitmap> make_bitmap(ID2D1RenderTarget& target, const Image& image, Rect source) {
    ComPtr<ID2D1Bitmap> result;
    source = intersect(source, image.bounds());
    if (source.empty() || static_cast<UINT32>(std::max(source.width(), source.height())) > target.GetMaximumBitmapSize()) return result;
    const auto bitmap_size = D2D1::SizeU(static_cast<UINT32>(source.width()), static_cast<UINT32>(source.height()));
    const auto properties = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                                                                     D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    target.CreateBitmap(bitmap_size, image.row(source.top) + source.left,
                        static_cast<UINT32>(image.width() * sizeof(uint32_t)), properties, &result);
    return result;
}

bool WindowSurface::open(const Graphics& graphics, HWND window, const Image& image, bool full_source) {
    RECT client{};
    GetClientRect(window, &client);
    if (client.right <= 0 || client.bottom <= 0) return false;
    const auto size = D2D1::SizeU(static_cast<UINT32>(client.right), static_cast<UINT32>(client.bottom));
    if (target && target->GetPixelSize().width == size.width && target->GetPixelSize().height == size.height) return true;
    if (target && SUCCEEDED(target->Resize(size))) return true;
    reset();
    const auto first = GetEnvironmentVariableW(L"WSNIP_PROBE_SOFTWARE_TARGET", nullptr, 0)
        ? D2D1_RENDER_TARGET_TYPE_SOFTWARE : D2D1_RENDER_TARGET_TYPE_DEFAULT;
    for (const auto kind : {first, D2D1_RENDER_TARGET_TYPE_SOFTWARE}) {
        const auto properties = D2D1::RenderTargetProperties(kind, D2D1::PixelFormat(), 96, 96);
        const auto window_properties = D2D1::HwndRenderTargetProperties(window, size, D2D1_PRESENT_OPTIONS_RETAIN_CONTENTS);
        if (FAILED(graphics.d2d->CreateHwndRenderTarget(properties, window_properties, &target))) continue;
        target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        if (!full_source) return true;
        bitmap = make_bitmap(*target.Get(), image);
        if (bitmap) return true;
        reset();
    }
    return false;
}

void WindowSurface::reset() {
    bitmap.Reset();
    target.Reset();
}

BgraDib::~BgraDib() { reset(); }

void BgraDib::reset() {
    if (old_ && old_ != HGDI_ERROR) SelectObject(dc_, old_);
    if (bitmap_) DeleteObject(bitmap_);
    if (dc_) DeleteDC(dc_);
    old_ = nullptr;
    bitmap_ = nullptr;
    dc_ = nullptr;
    pixels_ = nullptr;
    size_ = {};
}

bool BgraDib::resize(Point size) {
    if (size == size_ && pixels_) return true;
    reset();
    if (size.x <= 0 || size.y <= 0 || static_cast<uint64_t>(size.x) * size.y > Image::max_pixels) return false;
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), size.x, -size.y, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    dc_ = CreateCompatibleDC(nullptr);
    void* storage{};
    if (dc_) bitmap_ = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &storage, nullptr, 0);
    if (bitmap_) old_ = SelectObject(dc_, bitmap_);
    if (!storage || !old_ || old_ == HGDI_ERROR) { reset(); return false; }
    pixels_ = static_cast<uint32_t*>(storage);
    size_ = size;
    return true;
}

bool system_dark() {
    DWORD light = 1;
    DWORD bytes = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &bytes);
    return light == 0;
}

bool dark_appearance(Appearance appearance) {
    return appearance == Appearance::Dark || (appearance == Appearance::System && system_dark());
}

bool high_contrast() {
    HIGHCONTRASTW contrast{};
    contrast.cbSize = sizeof(contrast);
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
           (contrast.dwFlags & HCF_HIGHCONTRASTON);
}

D2D1_COLOR_F color(uint32_t argb) { return D2D1::ColorF(argb & 0xffffff, (argb >> 24) / 255.0f); }

Palette Palette::load(Appearance appearance) {
    if (high_contrast()) {
        const auto system_color = [](int index) {
            const auto value = GetSysColor(index);
            return D2D1::ColorF(GetRValue(value) / 255.0f, GetGValue(value) / 255.0f, GetBValue(value) / 255.0f);
        };
        const auto bg = system_color(COLOR_WINDOW);
        const auto fg = system_color(COLOR_WINDOWTEXT);
        const auto highlight = system_color(COLOR_HIGHLIGHT);
        return {bg, fg, fg, fg, bg, bg, highlight, highlight, system_color(COLOR_HIGHLIGHTTEXT), true};
    }
    if (dark_appearance(appearance)) {
        return {color(0xff262b35), color(0xff454e5e), color(0xfff5f7fb), color(0xffa6b2c5),
                color(0xff3b4353), color(0xff2c4972), color(0xff77bbff), color(0xff1558ce), color(0xffffffff)};
    }
    return {color(0xfff9fafc), color(0xffd5dbe5), color(0xff1a2333), color(0xff536074),
            color(0xffe7edf6), color(0xffdceaff), color(0xff0964ef), color(0xff155bdb), color(0xffffffff)};
}

Painter::Painter(ID2D1RenderTarget& target, const Graphics& graphics) : target_(target), graphics_(graphics) {
    if (FAILED(target_.CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &brush_)))
        throw std::runtime_error("could not allocate a Direct2D brush");
}

ID2D1SolidColorBrush* Painter::brush(D2D1_COLOR_F fill) {
    brush_->SetColor(fill);
    return brush_.Get();
}

void Painter::fill(Rect area, D2D1_COLOR_F fill) { target_.FillRectangle(box(area), brush(fill)); }
void Painter::border(Rect area, D2D1_COLOR_F ink, float thickness) { target_.DrawRectangle(box(area), brush(ink), thickness); }
void Painter::round(Rect area, float radius, D2D1_COLOR_F fill) {
    target_.FillRoundedRectangle(D2D1::RoundedRect(box(area), radius, radius), brush(fill));
}
void Painter::round_border(Rect area, float radius, D2D1_COLOR_F ink, float thickness) {
    target_.DrawRoundedRectangle(D2D1::RoundedRect(box(area), radius, radius), brush(ink), thickness);
}
void Painter::line(Point from, Point to, D2D1_COLOR_F ink, float thickness) {
    target_.DrawLine(vector(from), vector(to), brush(ink), thickness);
}
void Painter::circle(Point center, float radius, D2D1_COLOR_F fill) {
    target_.FillEllipse(D2D1::Ellipse(vector(center), radius, radius), brush(fill));
}
void Painter::ring(Point center, float radius, D2D1_COLOR_F ink, float thickness) {
    target_.DrawEllipse(D2D1::Ellipse(vector(center), radius, radius), brush(ink), thickness);
}

Point Painter::measure(std::wstring_view value, float size, bool semibold) const {
    DWRITE_TEXT_METRICS metrics{};
    const auto layout = graphics_.layout(value, size, semibold);
    if (layout) layout->GetMetrics(&metrics);
    return {static_cast<int>(std::ceil(metrics.widthIncludingTrailingWhitespace)),
            static_cast<int>(std::ceil(metrics.height))};
}

void Painter::text(Point origin, std::wstring_view value, float size, D2D1_COLOR_F ink, bool semibold) {
    if (value.empty()) return;
    const auto layout = graphics_.layout(value, size, semibold);
    if (layout) target_.DrawTextLayout(vector(origin), layout.Get(), brush(ink));
}

void Painter::centered(Rect area, std::wstring_view value, float size, D2D1_COLOR_F ink, bool semibold) {
    const auto dimensions = measure(value, size, semibold);
    text({area.left + (area.width() - dimensions.x) / 2, area.top + (area.height() - dimensions.y) / 2},
         value, size, ink, semibold);
}

} // namespace wsnip::win
