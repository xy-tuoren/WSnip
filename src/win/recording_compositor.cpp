#include "win/recording_compositor.hpp"

#include "win/annotation_view.hpp"

#include <cmath>
#include <cstring>

namespace wsnip::win {
namespace {
Rect draw_ink(Painter& pen, const Mark& mark, Rect selection, float opacity, float scale) {
    auto coverage = mark.bounds();
    if (mark.tool == Tool::Number && mark.from != mark.to) {
        Mark arrow;
        arrow.tool = Tool::Arrow;
        arrow.color = mark.color;
        arrow.size = std::max(2.0f, 2.5f * scale);
        arrow.from = mark.from;
        arrow.to = mark.to;
        draw_mark(pen, arrow, selection, opacity, scale);
        coverage = unite(coverage, arrow.bounds());
    }
    draw_mark(pen, mark, selection, opacity, scale);
    if (mark.tool == Tool::Spotlight) return selection;
    if (mark.tool == Tool::Text) {
        const auto text = pen.measure(mark.text, mark.size, true);
        coverage = {mark.from.x, mark.from.y, mark.from.x + text.x + static_cast<int>(std::ceil(18 * scale)),
                    mark.from.y + text.y + static_cast<int>(std::ceil(10 * scale))};
    }
    // Include stroke thickness, joins and arrowhead tips in the blend area.
    return coverage.inflated(static_cast<int>(std::ceil(6 + mark.size * 3)));
}

Rect draw_overlay(Painter& pen, const RecordingOverlay& overlay, Rect selection, float scale, int64_t time) {
    Rect coverage;
    for (const auto& click : overlay.clicks) {
        const auto age = time - click.time;
        if (age < 0 || age >= ripple_duration) continue;
        const auto progress = static_cast<float>(age) / ripple_duration;
        const float radius = (8 + 20 * progress) * scale;
        auto fill = color(click.secondary ? 0xff40a4ff : 0xffff4c6c);
        fill.a = (1 - progress) * 0.85f;
        pen.ring(click.position, radius, fill, 2 * scale);
        fill.a *= 0.24f;
        pen.circle(click.position, radius, fill);
        const auto edge = static_cast<int>(std::ceil(radius + 2 * scale));
        coverage = unite(coverage, Rect{click.position.x, click.position.y, click.position.x + 1, click.position.y + 1}.inflated(edge));
    }
    if (overlay.ink) for (const auto& item : *overlay.ink) {
        const auto opacity = item.opacity(time);
        if (opacity > 0) coverage = unite(coverage, draw_ink(pen, *item.mark, selection, opacity, scale));
    }
    if (overlay.draft && overlay.draft->has_shape())
        coverage = unite(coverage, draw_ink(pen, *overlay.draft, selection, 1, scale));
    if (overlay.badge) {
        const auto& badge = *overlay.badge;
        const auto age = time - badge.time;
        if (age >= 0 && age < badge_duration) {
            const auto alpha = std::min(1.0f, static_cast<float>(badge_duration - age) / (26 * media_second / 100));
            const auto fits = std::clamp(selection.width() / (175 * scale), 0.15f, 1.0f);
            const auto font = 15 * scale * fits;
            const auto text = pen.measure(badge.label, font, true);
            const int padding = std::max(2, static_cast<int>(10 * scale * fits));
            const int width = text.x + padding * 2, height = text.y + padding;
            const int x = (selection.width() - width) / 2;
            const auto bottom = selection.bottom - std::min(selection.height() / 8, static_cast<int>(16 * scale));
            const Rect capsule{x, bottom - height, x + width, bottom};
            pen.round(capsule, height / 2.0f, D2D1::ColorF(0x121823, alpha * 0.88f));
            pen.centered(capsule, badge.label, font, D2D1::ColorF(0xffffff, alpha), true);
            coverage = unite(coverage, capsule.inflated(2));
        }
    }
    return coverage;
}

uint32_t over_opaque(uint32_t pixel, uint32_t background) {
    const auto below = 255u - (pixel >> 24);
    if (below == 255) return background;
    if (!below) return pixel;
    uint32_t result = 0xff000000;
    for (unsigned channel : {0u, 8u, 16u}) {
        const auto value = ((pixel >> channel) & 255u) + (((background >> channel) & 255u) * below + 127u) / 255u;
        result |= std::min(255u, value) << channel;
    }
    return result;
}
} // namespace

RecordingBitmap::~RecordingBitmap() { reset(); }

void RecordingBitmap::reset() {
    if (old_ && old_ != HGDI_ERROR) SelectObject(dc_, old_);
    if (bitmap_) DeleteObject(bitmap_);
    if (dc_) DeleteDC(dc_);
    old_ = nullptr;
    bitmap_ = nullptr;
    dc_ = nullptr;
    pixels_ = nullptr;
    size_ = {};
}

bool RecordingBitmap::resize(Point size) {
    if (size == size_ && pixels_) return true;
    reset();
    if (size.x <= 0 || size.y <= 0) return false;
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

bool RecordingCompositor::open(Point size) {
    if (target_ && size == size_) return true;
    if (size.x <= 0 || size.y <= 0 || static_cast<uint64_t>(size.x) * size.y > Image::max_pixels) return false;
    if ((!graphics_.d2d || !graphics_.type) && !graphics_.open()) return false;
    target_.Reset();
    canvas_.Reset();
    const auto wic = imaging_factory();
    if (!wic || FAILED(wic->CreateBitmap(size.x, size.y, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &canvas_)))
        return false;
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    if (FAILED(graphics_.d2d->CreateWicBitmapRenderTarget(canvas_.Get(), props, &target_))) return false;
    target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    size_ = size;
    return true;
}

bool RecordingCompositor::render(const RecordingOverlay& overlay, Point source, Point size, int dpi, int64_t time, bool hit_surface) {
    if (source.x <= 0 || source.y <= 0 || !open(size)) return false;
    const auto geometry = D2D1::Matrix3x2F::Scale(static_cast<float>(size.x) / source.x, static_cast<float>(size.y) / source.y);
    Painter pen(*target_.Get(), graphics_);
    target_->BeginDraw();
    // Layered windows hit-test on alpha. In draw mode give unpainted pixels
    // enough coverage for input while leaving the live desktop visible.
    target_->Clear(D2D1::ColorF(0u, hit_surface ? 1.0f / 255 : 0.0f));
    target_->SetTransform(geometry);
    const auto coverage = draw_overlay(pen, overlay, {0, 0, source.x, source.y}, dpi / 96.0f, time);
    if (FAILED(target_->EndDraw())) { target_.Reset(); return false; }
    const auto scaled = [&](int p, int extent, int original) { return static_cast<float>(p) * extent / original; };
    coverage_ = coverage.empty() ? Rect{} : intersect({0, 0, size.x, size.y}, {
        static_cast<int>(std::floor(scaled(coverage.left, size.x, source.x))),
        static_cast<int>(std::floor(scaled(coverage.top, size.y, source.y))),
        static_cast<int>(std::ceil(scaled(coverage.right, size.x, source.x))),
        static_cast<int>(std::ceil(scaled(coverage.bottom, size.y, source.y)))});
    return true;
}

bool RecordingCompositor::blend(Image& image) const {
    if (coverage_.empty()) return true;
    if (image.width() != size_.x || image.height() != size_.y) return false;
    WICRect part{coverage_.left, coverage_.top, coverage_.width(), coverage_.height()};
    ComPtr<IWICBitmapLock> lock;
    UINT stride{}, bytes{};
    BYTE* pixels{};
    if (FAILED(canvas_->Lock(&part, WICBitmapLockRead, &lock)) || FAILED(lock->GetStride(&stride)) ||
        FAILED(lock->GetDataPointer(&bytes, &pixels))) return false;
    const auto row_bytes = static_cast<size_t>(part.Width) * sizeof(uint32_t);
    if (stride < row_bytes || bytes < static_cast<size_t>(part.Height - 1) * stride + row_bytes) return false;
    for (int y = 0; y < part.Height; ++y) {
        const auto* top = reinterpret_cast<const uint32_t*>(pixels + static_cast<size_t>(y) * stride);
        auto* bottom = image.row(part.Y + y) + part.X;
        for (int x = 0; x < part.Width; ++x) bottom[x] = over_opaque(top[x], bottom[x]);
    }
    return true;
}

bool RecordingCompositor::present(HWND window, Rect placement) {
    if (!presentation_.resize(size_) || FAILED(canvas_->CopyPixels(nullptr, size_.x * 4,
            static_cast<UINT>(static_cast<size_t>(size_.x) * size_.y * 4), reinterpret_cast<BYTE*>(presentation_.pixels())))) return false;
    POINT origin{placement.left, placement.top}, from{};
    SIZE size{size_.x, size_.y};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    return UpdateLayeredWindow(window, nullptr, &origin, &size, presentation_.dc(), &from, 0, &blend, ULW_ALPHA) != FALSE;
}

bool GdiRecordingPointer::sample(Rect region) {
    CURSORINFO current{};
    current.cbSize = sizeof(current);
    const bool showing = GetCursorInfo(&current) && (current.flags & CURSOR_SHOWING) && !(current.flags & CURSOR_SUPPRESSED);
    if (showing && current.hCursor != cursor_) {
        size_ = {};
        ICONINFO info{};
        if (GetIconInfo(current.hCursor, &info)) {
            BITMAP details{};
            if (GetObjectW(info.hbmColor ? info.hbmColor : info.hbmMask, sizeof(details), &details)) {
                size_ = {static_cast<int>(details.bmWidth), static_cast<int>(details.bmHeight / (info.hbmColor ? 1 : 2))};
                hotspot_ = {static_cast<int>(info.xHotspot), static_cast<int>(info.yHotspot)};
            }
            if (info.hbmColor) DeleteObject(info.hbmColor);
            if (info.hbmMask) DeleteObject(info.hbmMask);
        }
    }
    const Point origin{current.ptScreenPos.x - region.left - hotspot_.x, current.ptScreenPos.y - region.top - hotspot_.y};
    const bool visible = showing && size_.x > 0 && size_.y > 0 && !intersect({0, 0, region.width(), region.height()},
                         {origin.x, origin.y, origin.x + size_.x, origin.y + size_.y}).empty();
    const bool changed = visible != visible_ || (visible && (origin != origin_ || current.hCursor != cursor_));
    if (changed) ++revision_;
    cursor_ = showing ? current.hCursor : nullptr;
    visible_ = visible;
    origin_ = origin;
    return changed;
}

void GdiRecordingPointer::draw(Image& image, Point source) {
    if (!visible_) return;
    const Point at{MulDiv(origin_.x, image.width(), source.x), MulDiv(origin_.y, image.height(), source.y)};
    const Point size{std::max(1, MulDiv(size_.x, image.width(), source.x)), std::max(1, MulDiv(size_.y, image.height(), source.y))};
    const auto part = intersect(image.bounds(), {at.x, at.y, at.x + size.x, at.y + size.y});
    if (part.empty() || !bitmap_.resize({part.width(), part.height()})) return;
    const auto row_bytes = static_cast<size_t>(part.width()) * 4;
    for (int y = 0; y < part.height(); ++y)
        std::memcpy(bitmap_.pixels() + static_cast<size_t>(y) * part.width(), image.row(part.top + y) + part.left, row_bytes);
    if (!DrawIconEx(bitmap_.dc(), at.x - part.left, at.y - part.top, cursor_, size.x, size.y, 0, nullptr, DI_NORMAL)) return;
    GdiFlush();
    for (int y = 0; y < part.height(); ++y) {
        auto* to = image.row(part.top + y) + part.left;
        const auto* from = bitmap_.pixels() + static_cast<size_t>(y) * part.width();
        for (int x = 0; x < part.width(); ++x) to[x] = from[x] | 0xff000000;
    }
}

} // namespace wsnip::win
