#pragma once

#include "core/document.hpp"
#include "win/capture_watermark.hpp"

#include <stop_token>
#include <unordered_map>

namespace wsnip::win {

class EffectBitmaps {
public:
    void set_masks(std::vector<SolidMask> masks);
    ID2D1Bitmap* get(Painter& pen, const std::shared_ptr<const Mark>& mark, const Image& source,
                      Rect placement, float image_scale);
    void clear() { cache_.clear(); masks_.clear(); bytes_ = 0; }
private:
    struct Entry {
        std::weak_ptr<const Mark> key;
        ComPtr<ID2D1Bitmap> bitmap;
        size_t bytes{};
    };
    std::unordered_map<const Mark*, Entry> cache_;
    std::vector<SolidMask> masks_;
    size_t bytes_{};
};

struct FinishStyle {
    int radius{};
    CaptureWatermark watermark;
};

void draw_mark(Painter& pen, const Mark& mark, Rect selection, float opacity = 1.0f, float ui_scale = 1.0f);
void draw_marks(Painter& pen, const Document& document, const Image& source, Rect selection,
                EffectBitmaps& effects, const Mark* pending = nullptr, std::optional<size_t> skip = {},
                const Image* source_preview = nullptr, Rect visible_source = {});
Image render_export(const Graphics& graphics, const Image& frozen, Rect selection, const Document& document,
                    const FinishStyle& style = {}, std::stop_token stop = {});

} // namespace wsnip::win
