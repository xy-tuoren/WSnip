#include "win/capture_watermark.hpp"

#include <cmath>
#include <cwchar>

namespace wsnip::win {
namespace {

bool dark_background(const Image& source, Rect region) {
    constexpr int samples = 6;
    float total{};
    for (int row = 0; row < samples; ++row) {
        const int y = region.top + ((region.height() - 1) * (2 * row + 1)) / (2 * samples);
        for (int column = 0; column < samples; ++column) {
            const int x = region.left + ((region.width() - 1) * (2 * column + 1)) / (2 * samples);
            const auto pixel = source.row(y)[x];
            const float r = static_cast<float>((pixel >> 16) & 255);
            const float g = static_cast<float>((pixel >> 8) & 255);
            const float b = static_cast<float>(pixel & 255);
            const float transparency = 255.0f - static_cast<float>(pixel >> 24);
            total += 0.2126f * r + 0.7152f * g + 0.0722f * b + transparency * 0.5f;
        }
    }
    return total < 0.52f * 255 * samples * samples;
}

Point text_extent(IDWriteTextLayout& text) {
    DWRITE_TEXT_METRICS metrics{};
    if (FAILED(text.GetMetrics(&metrics))) return {};
    return {static_cast<int>(std::ceil(metrics.width)), static_cast<int>(std::ceil(metrics.height))};
}

void draw_text(Painter& pen, const WatermarkLayout& layout, Point point) {
    auto& target = pen.target();
    const float x = static_cast<float>(point.x), y = static_cast<float>(point.y);
    if (auto* shadow = pen.brush(layout.contrast))
        target.DrawTextLayout(D2D1::Point2F(x + 1, y + 1), layout.text.Get(), shadow);
    if (auto* ink = pen.brush(layout.ink))
        target.DrawTextLayout(D2D1::Point2F(x, y), layout.text.Get(), ink);
}

void draw_tiled(Painter& pen, const WatermarkLayout& layout, Rect visible) {
    const auto& region = layout.region;
    const int step_x = std::max(48, layout.label.x + static_cast<int>(std::ceil(layout.size * 2.8f)));
    const int step_y = std::max({32, layout.label.y + 5, static_cast<int>(std::ceil(layout.size * 3.8f))});
    const int extent = layout.label.x / 2 + layout.label.y + 3; // Conservative radius of the rotated label.
    const auto centers = visible.inflated(extent);
    const int first_row = std::max(-1, (centers.top - region.top) / step_y - 1);
    const int last_row = std::min(region.height() / step_y + 1, (centers.bottom - region.top) / step_y + 1);
    auto& target = pen.target();
    D2D1_MATRIX_3X2_F base{};
    target.GetTransform(&base);
    for (int row = first_row; row <= last_row; ++row) {
        const int y = region.top + row * step_y + step_y / 2;
        const int origin = region.left + ((row % 2 != 0) ? 0 : step_x / 2);
        const int first_col = std::max(-1, (centers.left - origin) / step_x - 1);
        const int last_col = std::min(region.width() / step_x + 1, (centers.right - origin) / step_x + 1);
        for (int column = first_col; column <= last_col; ++column) {
            const int x = origin + column * step_x;
            if (!centers.contains({x, y})) continue;
            const auto turn = D2D1::Matrix3x2F::Rotation(-24.0f, D2D1::Point2F(static_cast<float>(x), static_cast<float>(y)));
            target.SetTransform(turn * base);
            draw_text(pen, layout, {x - layout.label.x / 2, y - layout.label.y / 2});
        }
    }
    target.SetTransform(base);
}
} // namespace

CaptureWatermark resolve_watermark(std::wstring_view text, WatermarkPreset preset, const SYSTEMTIME& local_date) {
    const auto start = text.find_first_not_of(L" \t\r\n\u3000");
    const auto end = text.find_last_not_of(L" \t\r\n\u3000");
    std::wstring label = start == text.npos ? L"WSnip" : std::wstring(text.substr(start, end - start + 1));
    for (auto& character : label) if (character == L'\t' || character == L'\r' || character == L'\n') character = L' ';
    if (preset.include_date) {
        wchar_t date[24]{};
        swprintf_s(date, L" · %04u-%02u-%02u", static_cast<unsigned>(local_date.wYear),
                   static_cast<unsigned>(local_date.wMonth), static_cast<unsigned>(local_date.wDay));
        label += date;
    }
    return {std::move(label), preset};
}

float watermark_size_scale(int level) {
    const int size = std::clamp(level, 1, 100);
    if (size <= 40) return std::pow(0.32f, static_cast<float>(40 - size) / 39);
    return std::pow(5.8f, static_cast<float>(size - 40) / 60);
}

WatermarkLayout layout_watermark(const Graphics& graphics, const Image& image, Rect region, const CaptureWatermark& watermark, int corner_radius) {
    region = intersect(region, image.bounds());
    if (region.empty() || watermark.empty()) return {};
    const int short_side = std::min(region.width(), region.height());
    const float base_size = std::clamp(static_cast<float>(short_side) * 0.04f, 12.0f, 32.0f);
    const float available = std::max(1.0f, static_cast<float>(region.width()) * 0.90f);
    float size = std::clamp(base_size * watermark_size_scale(watermark.preset.size_level), 1.0f,
                            std::max(1.0f, static_cast<float>(short_side) * 0.65f));
    auto text = graphics.layout(watermark.text, size, true, 32000.0f);
    if (!text) return {};
    auto measured = text_extent(*text.Get());
    if (static_cast<float>(measured.x) > available && size > 1.0f) {
        size = std::max(1.0f, size * available / static_cast<float>(measured.x));
        text = graphics.layout(watermark.text, size, true, 32000.0f);
        if (!text) return {};
        measured = text_extent(*text.Get());
    }
    if (measured.x <= 0 || measured.y <= 0) return {};
    const bool dark = dark_background(image, region);
    const float alpha = static_cast<float>(std::clamp(watermark.preset.opacity, 15, 100)) / 100;
    auto ink = color(dark ? 0xfff9fbff : 0xff121822);
    ink.a = alpha;
    auto contrast = color(dark ? 0xff121822 : 0xfff9fbff);
    contrast.a = alpha * (watermark.preset.mode == WatermarkMode::Corner ? 0.34f : 0.45f);
    return {region, measured, std::move(text), ink, contrast, watermark.preset.mode, size, std::max(0, corner_radius)};
}

void draw_watermark(Painter& pen, const WatermarkLayout& layout, Rect visible) {
    if (!layout.text) return;
    visible = intersect(layout.region, visible);
    if (visible.empty()) return;
    pen.target().PushAxisAlignedClip(box(layout.region), D2D1_ANTIALIAS_MODE_ALIASED);
    if (layout.mode == WatermarkMode::Corner) {
        const auto& region = layout.region;
        const int pad = std::max(1, static_cast<int>(std::ceil(layout.size * 0.30f)));
        // Inset corner watermark diagonally clear of rounded corner arcs (1 - sqrt(2)/2 ≈ 0.2929).
        const int clamped_r = std::min({layout.corner_radius, region.width() / 2, region.height() / 2});
        const int safe_inset = clamped_r > 0 ? static_cast<int>(std::ceil(clamped_r * 0.2929f)) : 0;
        const auto x = std::max(region.left + pad, region.right - layout.label.x - pad * 3 - safe_inset);
        const auto y = std::max(region.top + pad, region.bottom - layout.label.y - pad * 2 - safe_inset);
        const Rect background{x - pad, y - pad, x + layout.label.x + pad, y + layout.label.y + pad};
        if (!intersect(background, visible).empty()) {
            pen.round(background, static_cast<float>(pad), layout.contrast);
            draw_text(pen, layout, {x, y});
        }
    } else draw_tiled(pen, layout, visible);
    pen.target().PopAxisAlignedClip();
}

} // namespace wsnip::win
