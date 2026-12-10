#include "win/color_card.hpp"

#include "core/color_text.hpp"
#include "win/graphics.hpp"

namespace wsnip::win {
namespace {
constexpr Rect card_bounds{0, 0, 224, 92};
constexpr Rect swatch_bounds{12, 12, 80, 80};

ComPtr<IDWriteTextFormat> style(const Graphics& graphics, PCWSTR family, float size, DWRITE_FONT_WEIGHT weight) {
    ComPtr<IDWriteTextFormat> format;
    if (FAILED(graphics.type->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                              DWRITE_FONT_STRETCH_NORMAL, size, L"", &format))) return {};
    if (FAILED(format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP))) return {};
    return format;
}
} // namespace

Image render_color_card(uint32_t pixel, int dpi) {
    const int width = MulDiv(card_bounds.width(), dpi, 96);
    const int height = MulDiv(card_bounds.height(), dpi, 96);
    if (width <= 0 || height <= 0 || static_cast<uint64_t>(width) * height > Image::max_pixels) return {};
    const auto wic = imaging_factory();
    Graphics graphics;
    if (!wic || !graphics.open()) return {};
    const auto heading = style(graphics, L"Consolas", 15, DWRITE_FONT_WEIGHT_BOLD);
    const auto details = style(graphics, L"Segoe UI", 11.5f, DWRITE_FONT_WEIGHT_MEDIUM);
    if (!heading || !details) return {};

    ComPtr<IWICBitmap> surface;
    if (FAILED(wic->CreateBitmap(width, height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &surface))) return {};
    const float resolution = static_cast<float>(dpi);
    const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), resolution, resolution);
    ComPtr<ID2D1RenderTarget> target;
    if (FAILED(graphics.d2d->CreateWicBitmapRenderTarget(surface.Get(), properties, &target))) return {};
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    target->BeginDraw();
    target->Clear(color(0));
    Painter painter(*target.Get(), graphics);
    painter.round(card_bounds, 8, color(0xf51f2025));
    painter.round(swatch_bounds, 8, color(pixel | 0xff000000));
    painter.round_border(swatch_bounds, 8, color(0x38ffffff));
    const auto line = [&](ColorFormat format, IDWriteTextFormat* font, int top, int height, uint32_t ink) {
        const auto label = format_color(pixel, format);
        if (auto brush = painter.brush(color(ink))) {
            target->DrawText(label.c_str(), static_cast<UINT32>(label.size()), font, box({92, top, 215, top + height}),
                             brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    };
    line(ColorFormat::Hex, heading.Get(), 14, 24, 0xffffffff);
    line(ColorFormat::RgbLabel, details.Get(), 41, 18, 0xffc7c7c7);
    line(ColorFormat::HslLabel, details.Get(), 61, 18, 0xffc7c7c7);
    if (FAILED(target->EndDraw())) return {};
    Image card(width, height, 0);
    if (FAILED(surface->CopyPixels(nullptr, static_cast<UINT>(width * 4), static_cast<UINT>(card.pixels().size_bytes()),
                                   reinterpret_cast<BYTE*>(card.pixels().data())))) return {};
    return card;
}

} // namespace wsnip::win
