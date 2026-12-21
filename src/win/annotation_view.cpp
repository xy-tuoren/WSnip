#include "win/annotation_view.hpp"

#include <array>
#include <cmath>
#include <cstring>
#include <vector>

namespace wsnip::win {
namespace {
bool pixel_effect(Tool tool) { return tool == Tool::Mosaic || tool == Tool::Blur; }

int mosaic_block(const Mark& mark) { return std::clamp(static_cast<int>(mark.size * 3), 5, 128); }
int blur_radius(const Mark& mark) { return std::clamp(static_cast<int>(mark.size * 1.5f), 3, 40); }

Image effect_patch(const Image& source, const Mark& mark, Rect bounds, Rect visible) {
    Rect sampled;
    if (mark.tool == Tool::Mosaic) {
        const int block = mosaic_block(mark);
        const auto floor = [block](int position) { return position / block * block; };
        const auto ceil = [block](int position) { return (position + block - 1) / block * block; };
        sampled = {bounds.left + floor(visible.left - bounds.left), bounds.top + floor(visible.top - bounds.top),
                   bounds.left + ceil(visible.right - bounds.left), bounds.top + ceil(visible.bottom - bounds.top)};
    } else {
        // Each of the three separable passes expands the required neighborhood by one radius.
        sampled = visible.inflated(3 * blur_radius(mark));
    }
    sampled = intersect(sampled, bounds);
    auto result = mark.tool == Tool::Mosaic ? mosaic(source, sampled, mosaic_block(mark)) : blur(source, sampled, blur_radius(mark));
    if (sampled == visible) return result;
    return result.crop(visible.offset(-sampled.left, -sampled.top));
}

Rect preview_patch(Rect bounds, const Image& full, const Image& proxy) {
    const int left = std::min(MulDiv(bounds.left, proxy.width(), full.width()), proxy.width() - 1);
    const int top = std::min(MulDiv(bounds.top, proxy.height(), full.height()), proxy.height() - 1);
    return {left, top, std::clamp(MulDiv(bounds.right, proxy.width(), full.width()), left + 1, proxy.width()),
            std::clamp(MulDiv(bounds.bottom, proxy.height(), full.height()), top + 1, proxy.height())};
}

void filled_arrow_head(Painter& pen, Point start, Point end, D2D1_COLOR_F ink, float width) {
    const auto length = static_cast<float>(std::hypot(end.x - start.x, end.y - start.y));
    if (length < 2) return;
    const float dx = (end.x - start.x) / length;
    const float dy = (end.y - start.y) / length;
    const float head = std::min(length, std::clamp(width * 4.25f, 10.0f, 48.0f));
    const auto cx = end.x - dx * head;
    const auto cy = end.y - dy * head;
    ComPtr<ID2D1PathGeometry> geometry;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(pen.graphics().d2d->CreatePathGeometry(&geometry)) || FAILED(geometry->Open(&sink))) return;
    sink->BeginFigure(vector(end), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(cx + dy * head * 0.42f, cy - dx * head * 0.42f));
    sink->AddLine(D2D1::Point2F(cx - dy * head * 0.42f, cy + dx * head * 0.42f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (SUCCEEDED(sink->Close())) pen.target().FillGeometry(geometry.Get(), pen.brush(ink));
}

void draw_arrow(Painter& pen, Point start, Point end, D2D1_COLOR_F ink, float width) {
    const auto length = static_cast<float>(std::hypot(end.x - start.x, end.y - start.y));
    if (length < 2) return;
    const float dx = (end.x - start.x) / length;
    const float dy = (end.y - start.y) / length;
    const float head = std::min(length, std::clamp(width * 4.25f, 10.0f, 48.0f));
    // Shorten the shaft into the arrowhead base so thick strokes never poke through the tip.
    const float shaft_trim = head * 0.72f;
    if (length > shaft_trim) {
        const auto shaft_end = D2D1::Point2F(end.x - dx * shaft_trim, end.y - dy * shaft_trim);
        pen.target().DrawLine(vector(start), shaft_end, pen.brush(ink), width);
    }
    filled_arrow_head(pen, start, end, ink, width);
}

void draw_stroke(Painter& pen, const Mark& mark, D2D1_COLOR_F ink, float width) {
    if (mark.path.empty()) return;
    if (mark.path.size() == 1) {
        pen.circle(mark.path.front(), width / 2, ink);
        return;
    }
    ComPtr<ID2D1PathGeometry> geometry;
    ComPtr<ID2D1GeometrySink> sink;
    ComPtr<ID2D1StrokeStyle> style;
    const auto props = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                   D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
    if (FAILED(pen.graphics().d2d->CreatePathGeometry(&geometry)) || FAILED(geometry->Open(&sink))) return;
    sink->BeginFigure(vector(mark.path.front()), D2D1_FIGURE_BEGIN_HOLLOW);
    if (mark.path.size() == 2) {
        sink->AddLine(vector(mark.path[1]));
    } else {
        // Quadratic Bezier midpoint smoothing (matching MSnip's smooth stroke rendering).
        for (size_t i = 1; i + 1 < mark.path.size(); ++i) {
            const auto p1 = vector(mark.path[i]);
            const auto p2 = vector(mark.path[i + 1]);
            const auto mid = D2D1::Point2F((p1.x + p2.x) * 0.5f, (p1.y + p2.y) * 0.5f);
            sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(p1, mid));
        }
        sink->AddLine(vector(mark.path.back()));
    }
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    if (FAILED(sink->Close())) return;
    pen.graphics().d2d->CreateStrokeStyle(props, nullptr, 0, &style);
    pen.target().DrawGeometry(geometry.Get(), pen.brush(ink), width, style.Get());
}

void draw_spotlights(Painter& pen, Rect selection, std::span<const Rect> cutouts, float opacity = 1.0f) {
    if (selection.empty()) return;
    auto shade = color(0x7a000000);
    shade.a *= opacity;
    if (cutouts.empty()) {
        pen.fill(selection, shade);
        return;
    }
    std::vector<ComPtr<ID2D1Geometry>> geoms;
    geoms.reserve(cutouts.size() + 1);
    ComPtr<ID2D1RectangleGeometry> outer;
    if (SUCCEEDED(pen.graphics().d2d->CreateRectangleGeometry(box(selection), &outer))) {
        geoms.push_back(outer);
    }
    std::vector<Rect> valid_cutouts;
    valid_cutouts.reserve(cutouts.size());
    for (const auto& raw : cutouts) {
        const auto gap = intersect(selection, raw);
        if (gap.empty()) continue;
        valid_cutouts.push_back(gap);
        const float r = std::min({6.0f, gap.width() * 0.25f, gap.height() * 0.25f});
        ComPtr<ID2D1RoundedRectangleGeometry> hole;
        if (SUCCEEDED(pen.graphics().d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(box(gap), r, r), &hole))) {
            geoms.push_back(hole);
        }
    }
    if (geoms.size() >= 2) {
        std::vector<ID2D1Geometry*> raw_ptrs;
        raw_ptrs.reserve(geoms.size());
        for (const auto& g : geoms) raw_ptrs.push_back(g.Get());
        ComPtr<ID2D1GeometryGroup> group;
        if (SUCCEEDED(pen.graphics().d2d->CreateGeometryGroup(
                D2D1_FILL_MODE_ALTERNATE, raw_ptrs.data(), static_cast<UINT32>(raw_ptrs.size()), &group))) {
            pen.target().FillGeometry(group.Get(), pen.brush(shade));
            auto rim = color(0x99ffffff);
            rim.a *= opacity;
            for (const auto& gap : valid_cutouts) {
                const float r = std::min({6.0f, gap.width() * 0.25f, gap.height() * 0.25f});
                pen.round_border(gap, r, rim, 1.5f);
            }
            return;
        }
    }
    const auto gap = valid_cutouts.empty() ? Rect{} : valid_cutouts.front();
    if (gap.empty()) pen.fill(selection, shade);
    else {
        pen.fill({selection.left, selection.top, selection.right, gap.top}, shade);
        pen.fill({selection.left, gap.bottom, selection.right, selection.bottom}, shade);
        pen.fill({selection.left, gap.top, gap.left, gap.bottom}, shade);
        pen.fill({gap.right, gap.top, selection.right, gap.bottom}, shade);
    }
}

void apply_rounding(Image& output, int radius) {
    radius = std::min({radius, output.width() / 2, output.height() / 2});
    if (radius < 1) return;
    for (int y = 0; y < radius; ++y) {
        for (int x = 0; x < radius; ++x) {
            const float dx = radius - x - 0.5f;
            const float dy = radius - y - 0.5f;
            const float edge = radius + 0.5f - std::sqrt(dx * dx + dy * dy);
            if (edge >= 1) break;
            const auto coverage = static_cast<uint32_t>(std::clamp(edge, 0.0f, 1.0f) * 255 + 0.5f);
            const auto apply = [&](int px, int py) {
                auto& pixel = output.row(py)[px];
                uint32_t result = 0;
                for (int shift = 0; shift < 32; shift += 8)
                    result |= ((((pixel >> shift) & 255u) * coverage + 127u) / 255u) << shift;
                pixel = result;
            };
            apply(x, y);
            apply(output.width() - 1 - x, y);
            apply(x, output.height() - 1 - y);
            apply(output.width() - 1 - x, output.height() - 1 - y);
        }
    }
}
} // namespace

ID2D1Bitmap* EffectBitmaps::get(Painter& pen, const std::shared_ptr<const Mark>& mark,
                                const Image& source, Rect placement, float image_scale) {
    if (placement.empty()) return nullptr;
    const auto found = cache_.find(mark.get());
    if (found != cache_.end()) {
        if (!found->second.key.expired()) return found->second.bitmap.Get();
        bytes_ -= found->second.bytes;
        cache_.erase(found);
    }
    const auto bytes = static_cast<size_t>(placement.width()) * placement.height() * sizeof(uint32_t);
    if (static_cast<UINT32>(std::max(placement.width(), placement.height())) > pen.target().GetMaximumBitmapSize()) return nullptr;
    if (bytes_ + bytes > 48ull * 1024 * 1024 || cache_.size() >= 64) clear();
    const auto patch = mark->tool == Tool::Mosaic
        ? mosaic(source, placement, std::max(2, static_cast<int>(std::round(mosaic_block(*mark) * image_scale))))
        : blur(source, placement, std::max(1, static_cast<int>(std::round(blur_radius(*mark) * image_scale))));
    auto bitmap = make_bitmap(pen.target(), patch);
    if (!bitmap) return nullptr;
    const auto result = bitmap.Get();
    cache_.emplace(mark.get(), Entry{mark, std::move(bitmap), bytes});
    bytes_ += bytes;
    return result;
}

void draw_mark(Painter& pen, const Mark& mark, Rect selection, float opacity, float ui_scale) {
    if (!mark.has_shape()) return;
    const auto b = mark.bounds();
    auto ink = color(mark.color);
    ink.a *= opacity;
    switch (mark.tool) {
    case Tool::Rectangle: {
        const float r = std::min({3.0f * ui_scale, b.width() * 0.25f, b.height() * 0.25f});
        pen.round_border(b, r, ink, mark.size);
        break;
    }
    case Tool::Ellipse: {
        const float rx = b.width() / 2.0f, ry = b.height() / 2.0f;
        pen.target().DrawEllipse(D2D1::Ellipse(D2D1::Point2F(b.left + rx, b.top + ry), rx, ry), pen.brush(ink), mark.size);
        break;
    }
    case Tool::Line:
        pen.line(mark.from, mark.to, ink, mark.size);
        break;
    case Tool::Arrow:
        draw_arrow(pen, mark.from, mark.to, ink, mark.size);
        break;
    case Tool::Pen:
    case Tool::Highlight:
        if (mark.tool == Tool::Highlight) ink.a *= 0.36f;
        draw_stroke(pen, mark, ink, mark.size);
        break;
    case Tool::Text: {
        Point origin = mark.from;
        if (mark.capsule) {
            const auto measured = pen.measure(mark.text, mark.size, true);
            const int px = std::max(1, static_cast<int>(8 * ui_scale + 0.5f));
            const int py = std::max(1, static_cast<int>(4 * ui_scale + 0.5f));
            pen.round({origin.x, origin.y, origin.x + measured.x + 2 * px, origin.y + measured.y + 2 * py}, 5 * ui_scale, ink);
            const auto brightness = 0.2126f * ink.r + 0.7152f * ink.g + 0.0722f * ink.b;
            ink = color(brightness > 0.68f ? 0xff111721 : 0xffffffff);
            ink.a *= opacity;
            origin = {origin.x + px, origin.y + py};
        }
        pen.text(origin, mark.text, mark.size, ink, true);
        break;
    }
    case Tool::Number: {
        const auto radius = std::max(10, static_cast<int>(mark.size));
        const float r = static_cast<float>(radius);
        const auto text = std::to_wstring(mark.number);
        const float dx = static_cast<float>(mark.to.x - mark.from.x);
        const float dy = static_cast<float>(mark.to.y - mark.from.y);
        const float dist = std::hypot(dx, dy);
        auto rim = color(0xd8ffffff);
        rim.a *= opacity;
        auto shadow = color(0x38000000);
        shadow.a *= opacity;
        if (dist > r * 1.15f) {
            const float ux = dx / dist, uy = dy / dist;
            const float px = -uy, py = ux;
            const float half_base = r * 0.50f;
            const float cx = static_cast<float>(mark.from.x);
            const float cy = static_cast<float>(mark.from.y);
            ComPtr<ID2D1PathGeometry> tail;
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(pen.graphics().d2d->CreatePathGeometry(&tail)) && SUCCEEDED(tail->Open(&sink))) {
                sink->BeginFigure(D2D1::Point2F(cx + px * half_base, cy + py * half_base), D2D1_FIGURE_BEGIN_FILLED);
                sink->AddLine(vector(mark.to));
                sink->AddLine(D2D1::Point2F(cx - px * half_base, cy - py * half_base));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                if (SUCCEEDED(sink->Close())) {
                    pen.target().FillGeometry(tail.Get(), pen.brush(ink));
                    pen.target().DrawGeometry(tail.Get(), pen.brush(rim), 1.2f * ui_scale);
                }
            }
        }
        pen.circle({mark.from.x, mark.from.y + std::max(1, static_cast<int>(1.5f * ui_scale))}, r, shadow);
        pen.circle(mark.from, r, ink);
        pen.ring(mark.from, r, rim, 1.5f * ui_scale);
        const auto brightness = 0.2126f * ink.r + 0.7152f * ink.g + 0.0722f * ink.b;
        auto text_ink = color(brightness > 0.68f ? 0xff111721 : 0xffffffff);
        text_ink.a *= opacity;
        const Rect badge_box{mark.from.x - radius, mark.from.y - radius, mark.from.x + radius + 1, mark.from.y + radius + 1};
        pen.centered(badge_box, text, radius * (text.size() > 2 ? 0.9f : 1.05f), text_ink, true);
        break;
    }
    case Tool::Spotlight: {
        const std::array<Rect, 1> single{b};
        draw_spotlights(pen, selection, single, opacity);
        break;
    }
    case Tool::Mosaic:
    case Tool::Blur:
        pen.fill(b, color(0x552765dd));
        pen.border(b, color(0xff66b0ff));
        break;
    default:
        break;
    }
}

void draw_marks(Painter& pen, const Document& document, const Image& source, Rect selection,
                EffectBitmaps& effects, const Mark* pending, std::optional<size_t> skip,
                const Image* source_preview, Rect visible_source) {
    const auto& raster = source_preview ? *source_preview : source;
    const float scale = static_cast<float>(std::max(raster.width(), raster.height())) / std::max(source.width(), source.height());
    pen.target().PushAxisAlignedClip(box(selection), D2D1_ANTIALIAS_MODE_ALIASED);
    // Combine all Spotlight annotations into a single even-odd union cutout so 2+ spotlights
    // illuminate together instead of darkening each other (matching MSnip).
    std::vector<Rect> spotlights;
    for (size_t i = 0; i < document.marks().size(); ++i) {
        if (skip == i) continue;
        const auto& item = document.marks()[i];
        if (item->tool == Tool::Spotlight) spotlights.push_back(item->bounds());
    }
    if (pending && pending->tool == Tool::Spotlight) spotlights.push_back(pending->bounds());
    if (!spotlights.empty()) draw_spotlights(pen, selection, spotlights);

    for (size_t i = 0; i < document.marks().size(); ++i) {
        if (skip == i) continue;
        const auto& item = document.marks()[i];
        if (item->tool == Tool::Spotlight) continue;
        if (!pixel_effect(item->tool)) draw_mark(pen, *item, selection);
        else {
            const auto patch = intersect(item->bounds(), source.bounds());
            const auto visible = visible_source.empty() ? patch : intersect(patch, visible_source);
            if (visible.empty()) continue;
            const auto pixels = source_preview ? preview_patch(patch, source, raster) : patch;
            if (auto bitmap = effects.get(pen, item, raster, pixels, scale)) {
                const auto dest = box(patch);
                pen.target().DrawBitmap(bitmap, &dest, 1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
            } else draw_mark(pen, *item, selection);
        }
    }
    if (pending && pending->tool != Tool::Spotlight) draw_mark(pen, *pending, selection);
    pen.target().PopAxisAlignedClip();
}

namespace {
bool render_tile(const Graphics& graphics, IWICImagingFactory& wic, const Image& source, Rect selection,
                 Rect tile, const Document& document, const WatermarkLayout& watermark, Image& output, std::stop_token stop) {
    ComPtr<IWICBitmap> canvas;
    ComPtr<ID2D1RenderTarget> target;
    if (FAILED(wic.CreateBitmap(static_cast<UINT>(tile.width()), static_cast<UINT>(tile.height()),
                                GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &canvas))) return false;
    const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    if (FAILED(graphics.d2d->CreateWicBitmapRenderTarget(canvas.Get(), properties, &target))) return false;
    ComPtr<ID2D1Bitmap> bitmap;
    if (FAILED(target->CreateBitmap(D2D1::SizeU(tile.width(), tile.height()), source.row(tile.top) + tile.left,
        static_cast<UINT>(source.width() * sizeof(uint32_t)), D2D1::BitmapProperties(properties.pixelFormat, 96, 96), &bitmap))) return false;
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    Painter pen(*target.Get(), graphics);
    target->BeginDraw();
    target->Clear(color(0x00000000));
    target->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(-tile.left), static_cast<float>(-tile.top)));
    const auto destination = box(tile);
    target->DrawBitmap(bitmap.Get(), &destination, 1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    bool rendered = true;
    std::vector<Rect> spotlights;
    for (const auto& mark : document.marks()) {
        if (mark->tool == Tool::Spotlight) spotlights.push_back(mark->bounds());
    }
    if (!spotlights.empty()) draw_spotlights(pen, selection, spotlights);
    for (const auto& mark : document.marks()) {
        if (stop.stop_requested()) { rendered = false; break; }
        if (mark->tool == Tool::Spotlight) continue;
        if (!pixel_effect(mark->tool)) {
            draw_mark(pen, *mark, selection);
            continue;
        }
        const auto bounds = intersect(mark->bounds(), source.bounds());
        const auto visible = intersect(bounds, tile);
        if (visible.empty()) continue;
        auto effect = make_bitmap(*target.Get(), effect_patch(source, *mark, bounds, visible));
        // A missing pixel effect must fail export, especially when the mark hides sensitive text.
        if (!effect) { rendered = false; break; }
        target->DrawBitmap(effect.Get(), box(visible), 1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    }
    if (rendered) draw_watermark(pen, watermark, tile);
    if (FAILED(target->EndDraw()) || !rendered) return false;
    ComPtr<IWICBitmapLock> lock;
    UINT bytes{}, stride{};
    BYTE* data{};
    const WICRect area{0, 0, tile.width(), tile.height()};
    if (FAILED(canvas->Lock(&area, WICBitmapLockRead, &lock)) || FAILED(lock->GetStride(&stride)) ||
        FAILED(lock->GetDataPointer(&bytes, &data))) return false;
    for (int y = 0; y < tile.height(); ++y)
        std::memcpy(output.row(tile.top - selection.top + y) + tile.left - selection.left,
                    data + static_cast<size_t>(y) * stride, static_cast<size_t>(tile.width()) * sizeof(uint32_t));
    return true;
}
} // namespace

Image render_export(const Graphics& graphics, const Image& frozen, Rect selection, const Document& document,
                    const FinishStyle& style, std::stop_token stop) {
    selection = intersect(frozen.bounds(), selection);
    if (selection.empty() || stop.stop_requested()) return {};
    if (document.marks().empty() && style.watermark.empty()) {
        auto output = frozen.crop(selection);
        apply_rounding(output, style.radius);
        return output;
    }
    const auto wic = imaging_factory();
    if (!wic) return {};
    const auto watermark = layout_watermark(graphics, frozen, selection, style.watermark, style.radius);
    if (!style.watermark.empty() && !watermark.text) return {};
    Image result(selection.width(), selection.height());
    // Keep each WIC target within the Direct2D bitmap limit, including extra-wide collages.
    constexpr int tile_edge = 4096;
    for (int y = selection.top; y < selection.bottom; y += tile_edge) {
        for (int x = selection.left; x < selection.right; x += tile_edge) {
            const auto tile = intersect(selection, {x, y, x + tile_edge, y + tile_edge});
            if (stop.stop_requested() || !render_tile(graphics, *wic.Get(), frozen, selection, tile, document, watermark, result, stop))
                return {};
        }
    }
    apply_rounding(result, style.radius);
    return result;
}

} // namespace wsnip::win
