#pragma once

#include "core/recording_overlay.hpp"
#include "win/graphics.hpp"

namespace wsnip::win {

// Each owning thread has a separate render target. Preview and export draw
// the same immutable overlay description with the same source coordinates.
class RecordingCompositor {
public:
    bool render(const RecordingOverlay& overlay, Point source, Point size, int dpi, int64_t time, bool hit_surface);
    bool blend(Image& image) const;
    bool present(HWND window, Rect placement);

private:
    bool open(Point size);
    Graphics graphics_;
    ComPtr<IWICBitmap> canvas_;
    ComPtr<ID2D1RenderTarget> target_;
    BgraDib presentation_;
    Point size_;
    Rect coverage_;
};

class GdiRecordingPointer {
public:
    bool sample(Rect region);
    bool visible() const { return visible_; }
    uint64_t revision() const { return revision_; }
    void draw(Image& image, Point source);

private:
    BgraDib bitmap_;
    HCURSOR cursor_{};
    Point origin_;
    Point hotspot_;
    Point size_;
    bool visible_{};
    uint64_t revision_{};
};

} // namespace wsnip::win
