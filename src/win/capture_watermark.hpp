#pragma once

#include "win/graphics.hpp"

#include <string>

namespace wsnip::win {

enum class WatermarkMode { Corner, Tiled };

struct WatermarkPreset {
    WatermarkMode mode{WatermarkMode::Corner};
    int size_level{40};
    int opacity{78};
    bool include_date{};
    bool operator==(const WatermarkPreset&) const = default;
};

inline constexpr size_t watermark_text_limit = 120;

struct CaptureWatermark {
    std::wstring text;
    WatermarkPreset preset;
    bool empty() const { return text.empty(); }
};

struct WatermarkLayout {
    Rect region;
    Point label;
    ComPtr<IDWriteTextLayout> text;
    D2D1_COLOR_F ink{};
    D2D1_COLOR_F contrast{};
    WatermarkMode mode{WatermarkMode::Corner};
    float size{};
    int corner_radius{};
};

CaptureWatermark resolve_watermark(std::wstring_view text, WatermarkPreset preset, const SYSTEMTIME& local_date);
float watermark_size_scale(int level);
WatermarkLayout layout_watermark(const Graphics& graphics, const Image& image, Rect region, const CaptureWatermark& watermark, int corner_radius = 0);
void draw_watermark(Painter& pen, const WatermarkLayout& layout, Rect visible);

} // namespace wsnip::win
