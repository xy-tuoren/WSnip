#include "win/collage_decoration.hpp"

#include <cmath>

namespace wsnip::win {
namespace {
constexpr float tile_angle = -24.0f;
constexpr float tile_sin = 0.406737f;
constexpr float tile_cos = 0.913545f;

struct TextSticker {
    std::wstring_view text;
    float font;
    int width_limit;
    uint32_t fill;
    uint32_t ink;
    bool rotate{};
};

Image draw_sticker(IWICImagingFactory& wic, const Graphics& graphics, TextSticker sticker) {
    auto layout = graphics.layout(sticker.text, sticker.font, true);
    DWRITE_TEXT_METRICS metrics{};
    if (!layout || FAILED(layout->GetMetrics(&metrics))) return {};
    const auto width = [&] { return metrics.widthIncludingTrailingWhitespace + sticker.font * 1.2f + 4; };
    if (width() > sticker.width_limit) {
        sticker.font = std::max(0.1f, sticker.font * (sticker.width_limit - 4) / (width() - 4));
        layout = graphics.layout(sticker.text, sticker.font, true);
        if (!layout || FAILED(layout->GetMetrics(&metrics))) return {};
    }
    const auto h = static_cast<int>(std::ceil(metrics.height + sticker.font * 0.45f + 4));
    const auto w = std::min(sticker.width_limit, std::max(h, static_cast<int>(std::ceil(width()))));
    const int stamp_w = sticker.rotate ? static_cast<int>(std::ceil(w * tile_cos + h * tile_sin)) + 2 : w;
    const int stamp_h = sticker.rotate ? static_cast<int>(std::ceil(h * tile_cos + w * tile_sin)) + 2 : h;
    ComPtr<IWICBitmap> bitmap;
    if (FAILED(wic.CreateBitmap(stamp_w, stamp_h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap))) return {};
    ComPtr<ID2D1RenderTarget> renderer;
    const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    if (FAILED(graphics.d2d->CreateWicBitmapRenderTarget(bitmap.Get(), properties, &renderer))) return {};
    renderer->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    renderer->BeginDraw();
    renderer->Clear(D2D1::ColorF(0x0, 0.0f));
    if (sticker.rotate) {
        renderer->SetTransform(D2D1::Matrix3x2F::Rotation(tile_angle, D2D1::Point2F(w / 2.0f, h / 2.0f)) *
                               D2D1::Matrix3x2F::Translation((stamp_w - w) / 2.0f, (stamp_h - h) / 2.0f));
    }
    Painter pen(*renderer.Get(), graphics);
    if (sticker.fill) pen.round({1, 1, w - 1, h - 1}, (h - 2) / 2.0f, color(sticker.fill));
    const auto point = D2D1::Point2F((w - metrics.widthIncludingTrailingWhitespace) / 2.0f,
                                   (h - metrics.height) / 2.0f);
    if (const auto brush = pen.brush(color(sticker.ink))) renderer->DrawTextLayout(point, layout.Get(), brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    else { renderer->EndDraw(); return {}; }
    if (FAILED(renderer->EndDraw())) return {};
    Image sticker_image(stamp_w, stamp_h, 0);
    if (FAILED(bitmap->CopyPixels(nullptr, static_cast<UINT>(stamp_w * 4), static_cast<UINT>(sticker_image.pixels().size_bytes()),
                                  reinterpret_cast<BYTE*>(sticker_image.pixels().data())))) return {};
    return sticker_image;
}

bool is_dark_background(const CollageOptions& options) {
    using B = CollageBackground;
    if (options.background == B::Custom) {
        const auto rgb = options.custom_background;
        return ((rgb >> 16) & 255u) * 299 + ((rgb >> 8) & 255u) * 587 + (rgb & 255u) * 114 < 112000;
    }
    return options.background == B::Dark || options.background == B::Gradient || options.background == B::Sunset ||
           options.background == B::Mint || options.background == B::Obsidian;
}

bool draw_badges(IWICImagingFactory& wic, const Graphics& graphics, Image& image, const CollagePlan& plan,
                 const CollageText& decoration, std::stop_token stop) {
    if (decoration.badge == CollageBadge::None) return true;
    for (size_t i = 0; i < plan.tiles.size(); ++i) {
        if (stop.stop_requested()) return false;
        const auto tile = plan.tiles[i].destination;
        const auto ref = std::min(tile.width(), tile.height());
        const auto margin = static_cast<int>(std::lround(std::max(ref * 0.032, plan.scale * 8)));
        const auto font = static_cast<float>(std::clamp(ref * 0.055, plan.scale * 10, plan.scale * 22));
        const auto limit = std::min(512, tile.width() - 2 * margin);
        if (font < 3 || limit < 12 || tile.height() - 2 * margin < font * 1.65f + 4) continue;
        std::wstring label;
        const bool comparison = decoration.badge == CollageBadge::Comparison;
        const bool before = comparison && i == 0;
        const bool after = comparison && i && i + 1 == plan.tiles.size();
        if (before) label = decoration.chinese ? L"修改前" : L"Before";
        else if (after) label = decoration.chinese ? L"修改后" : L"After";
        else label = std::to_wstring(i + 1);
        const auto fill = !comparison || after ? 0xe01475f5u : 0xcc141924u;
        const auto stamp = draw_sticker(wic, graphics, {label, font, limit, fill, 0xfcffffffu});
        if (stamp.empty()) return false;
        blend_collage_layer(image, stamp, {tile.left + margin, tile.top + margin}, stop);
    }
    return !stop.stop_requested();
}

bool draw_watermark(IWICImagingFactory& wic, const Graphics& graphics, Image& image, const CollageOptions& options,
                    const CollageText& decoration, std::stop_token stop) {
    if (decoration.watermark == CollageWatermark::None) return true;
    const std::wstring_view raw = decoration.text;
    const auto start = raw.find_first_not_of(L" \t\r\n");
    const auto text = start == raw.npos ? std::wstring_view(L"WSnip") : raw.substr(start, raw.find_last_not_of(L" \t\r\n") - start + 1);
    const auto ref = std::min(image.width(), image.height());
    if (ref < 24) return true;
    const bool dark = is_dark_background(options);
    if (decoration.watermark == CollageWatermark::Corner) {
        const auto margin = std::max(2, static_cast<int>(std::lround(ref * 0.028)));
        const auto font = std::clamp(ref * 0.030f, 3.5f, 156.0f);
        const auto limit = std::min(1800, image.width() - 2 * margin);
        const auto stamp = draw_sticker(wic, graphics, {text, font, limit, dark ? 0x9910141fu : 0x8010141fu, 0xecffffffu});
        if (stamp.empty()) return false;
        blend_collage_layer(image, stamp, {image.width() - margin - stamp.width(), image.height() - margin - stamp.height()}, stop);
    } else {
        const auto font = std::clamp(ref * 0.042f, 3.5f, 184.0f);
        const auto limit = std::min(1800, std::max(24, image.width() * 2 / 3));
        const auto stamp = draw_sticker(wic, graphics, {text, font, limit, 0, dark ? 0x3dffffffu : 0x33191f2eu, true});
        if (stamp.empty()) return false;
        const auto x_step = std::max(static_cast<int>(std::lround(font * 6)), stamp.width() + static_cast<int>(std::lround(font * 2.4f)));
        const auto y_step = std::max(static_cast<int>(std::lround(font * 3.8f)), stamp.height());
        const int start_y = ((image.height() - stamp.height()) / 2) % y_step - y_step;
        const int center_x = ((image.width() - stamp.width()) / 2) % x_step - x_step;
        for (int y = start_y, row = 0; y < image.height(); y += y_step, ++row) {
            if (stop.stop_requested()) return false;
            for (int x = center_x + (row % 2) * x_step / 2; x < image.width(); x += x_step)
                blend_collage_layer(image, stamp, {x, y}, stop);
        }
    }
    return !stop.stop_requested();
}
} // namespace

bool decorate_collage(IWICImagingFactory& wic, Image& image, const CollagePlan& plan, const CollageOptions& options,
                      const CollageText& decoration, std::stop_token stop) {
    if (!decoration.active()) return true;
    if (image.empty() || !std::isfinite(plan.scale) || plan.scale <= 0 || stop.stop_requested()) return false;
    Graphics graphics;
    return graphics.open() && draw_badges(wic, graphics, image, plan, decoration, stop) &&
        draw_watermark(wic, graphics, image, options, decoration, stop);
}

} // namespace wsnip::win
