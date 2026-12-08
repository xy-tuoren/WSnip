#pragma once

#include "core/recording_overlay.hpp"
#include "win/graphics.hpp"

namespace wsnip::win {

class RecordingBitmap {
public:
    ~RecordingBitmap();
    RecordingBitmap() = default;
    RecordingBitmap(const RecordingBitmap&) = delete;
    RecordingBitmap& operator=(const RecordingBitmap&) = delete;
    bool resize(Point size);
    HDC dc() const { return dc_; }
    uint32_t* pixels() const { return pixels_; }

private:
    void reset();
    HDC dc_{};
    HBITMAP bitmap_{};
    HGDIOBJ old_{};
    uint32_t* pixels_{};
    Point size_;
};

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
    RecordingBitmap presentation_;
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
    RecordingBitmap bitmap_;
    HCURSOR cursor_{};
    Point origin_;
    Point hotspot_;
    Point size_;
    bool visible_{};
    uint64_t revision_{};
};

} // namespace wsnip::win
