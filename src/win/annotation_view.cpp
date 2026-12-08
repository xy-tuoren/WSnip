#include "win/annotation_view.hpp"

#include <cmath>
#include <cstring>

namespace wsnip::win {
namespace {
bool pixel_effect(Tool tool) { return tool == Tool::Mosaic || tool == Tool::Blur; }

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

void draw_stroke(Painter& pen, const Mark& mark, D2D1_COLOR_F ink, float width) {
    if (mark.path.empty()) return;
    if (mark.path.size() == 1) {
        pen.circle(mark.path.front(), width / 2, ink);
        return;
    }
    ComPtr<ID2D1PathGeometry> geometry;
    ComPtr<ID2D1GeometrySink> sink;
    ComPtr<ID2D1StrokeStyle> style;
    const auto cap = mark.tool == Tool::Highlight ? D2D1_CAP_STYLE_FLAT : D2D1_CAP_STYLE_ROUND;
    const auto props = D2D1::StrokeStyleProperties(cap, cap, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
    if (FAILED(pen.graphics().d2d->CreatePathGeometry(&geometry)) || FAILED(geometry->Open(&sink))) return;
    sink->BeginFigure(vector(mark.path.front()), D2D1_FIGURE_BEGIN_HOLLOW);
    for (size_t i = 1; i < mark.path.size(); ++i) sink->AddLine(vector(mark.path[i]));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    if (FAILED(sink->Close())) return;
    pen.graphics().d2d->CreateStrokeStyle(props, nullptr, 0, &style);
    pen.target().DrawGeometry(geometry.Get(), pen.brush(ink), width, style.Get());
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
                                const Image& source, Rect placement) {
    if (placement.empty()) return nullptr;
    const auto found = cache_.find(mark.get());
    if (found != cache_.end()) {
        if (!found->second.key.expired()) return found->second.bitmap.Get();
        bytes_ -= found->second.bytes;
        cache_.erase(found);
    }
    const auto bytes = static_cast<size_t>(placement.width()) * placement.height() * sizeof(uint32_t);
    if (bytes_ + bytes > 48ull * 1024 * 1024 || cache_.size() >= 64) clear();
    const auto patch = mark->tool == Tool::Mosaic ? mosaic(source, placement, std::max(5, static_cast<int>(mark->size * 3)))
                                                  : blur(source, placement, std::max(3, static_cast<int>(mark->size * 1.5f)));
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
    case Tool::Rectangle:
        pen.border(b, ink, mark.size);
        break;
    case Tool::Ellipse: {
        const float rx = b.width() / 2.0f, ry = b.height() / 2.0f;
        pen.target().DrawEllipse(D2D1::Ellipse(D2D1::Point2F(b.left + rx, b.top + ry), rx, ry), pen.brush(ink), mark.size);
        break;
    }
    case Tool::Line:
        pen.line(mark.from, mark.to, ink, mark.size);
        break;
    case Tool::Arrow:
        pen.line(mark.from, mark.to, ink, mark.size);
        filled_arrow_head(pen, mark.from, mark.to, ink, mark.size);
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
        const auto text = std::to_wstring(mark.number);
        pen.circle(mark.from, static_cast<float>(radius), ink);
        const auto brightness = 0.2126f * ink.r + 0.7152f * ink.g + 0.0722f * ink.b;
        auto text_ink = color(brightness > 0.68f ? 0xff111721 : 0xffffffff);
        text_ink.a *= opacity;
        pen.centered(b, text, radius * (text.size() > 2 ? 0.9f : 1.05f), text_ink, true);
        break;
    }
    case Tool::Spotlight: {
        const auto gap = intersect(selection, b);
        auto shade = color(0x99000000);
        shade.a *= opacity;
        if (gap.empty()) pen.fill(selection, shade);
        else {
            pen.fill({selection.left, selection.top, selection.right, gap.top}, shade);
            pen.fill({selection.left, gap.bottom, selection.right, selection.bottom}, shade);
            pen.fill({selection.left, gap.top, gap.left, gap.bottom}, shade);
            pen.fill({gap.right, gap.top, selection.right, gap.bottom}, shade);
        }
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
                EffectBitmaps& effects, const Mark* pending, std::optional<size_t> skip) {
    pen.target().PushAxisAlignedClip(box(selection), D2D1_ANTIALIAS_MODE_ALIASED);
    for (size_t i = 0; i < document.marks().size(); ++i) {
        if (skip == i) continue;
        const auto& item = document.marks()[i];
        if (!pixel_effect(item->tool)) draw_mark(pen, *item, selection);
        else {
            const auto patch = intersect(item->bounds(), source.bounds());
            if (auto bitmap = effects.get(pen, item, source, patch)) {
                const auto dest = box(patch);
                pen.target().DrawBitmap(bitmap, &dest, 1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
            }
        }
    }
    if (pending) draw_mark(pen, *pending, selection);
    pen.target().PopAxisAlignedClip();
}

void draw_finish_style(Painter& pen, Rect selection, FinishStyle style, bool preview) {
    if (!style.watermark.empty()) {
        pen.target().PushAxisAlignedClip(box(selection), D2D1_ANTIALIAS_MODE_ALIASED);
        const auto measured = pen.measure(style.watermark, 16, true);
        const auto x = std::max(selection.left, selection.right - measured.x - 24);
        const auto y = std::max(selection.top, selection.bottom - measured.y - 20);
        pen.round({x - 5, y - 4, x + measured.x + 7, y + measured.y + 4}, 5, color(0x66060b15));
        pen.text({x, y}, style.watermark, 16, color(0xccffffff), true);
        pen.target().PopAxisAlignedClip();
    }
    const auto radius = static_cast<float>(std::min({style.radius, selection.width() / 2, selection.height() / 2}));
    if (preview && radius > 0)
        pen.round_border(selection, radius, color(0x99ffffff), 1.0f);
}

Image render_export(const Graphics& graphics, const Image& frozen, Rect selection, const Document& document,
                    FinishStyle style) {
    selection = intersect(frozen.bounds(), selection);
    if (selection.empty()) return {};
    if (document.marks().empty() && style.watermark.empty()) {
        auto output = frozen.crop(selection);
        apply_rounding(output, style.radius);
        return output;
    }
    const auto wic = imaging_factory();
    if (!wic) return {};
    ComPtr<IWICBitmap> canvas;
    ComPtr<ID2D1RenderTarget> target;
    if (FAILED(wic->CreateBitmap(static_cast<UINT>(selection.width()), static_cast<UINT>(selection.height()),
                                 GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &canvas))) return {};
    const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    if (FAILED(graphics.d2d->CreateWicBitmapRenderTarget(canvas.Get(), properties, &target))) return {};
    const auto bitmap = make_bitmap(*target.Get(), frozen.crop(selection));
    if (!bitmap) return {};
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    Painter pen(*target.Get(), graphics);
    target->BeginDraw();
    target->Clear(color(0x00000000));
    target->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(-selection.left), static_cast<float>(-selection.top)));
    const auto destination = box(selection);
    target->DrawBitmap(bitmap.Get(), &destination, 1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    EffectBitmaps effects;
    draw_marks(pen, document, frozen, selection, effects);
    draw_finish_style(pen, selection, style, false);
    if (FAILED(target->EndDraw())) return {};
    Image result(selection.width(), selection.height());
    if (FAILED(canvas->CopyPixels(nullptr, static_cast<UINT>(result.width() * 4),
                                  static_cast<UINT>(result.pixels().size_bytes()),
                                  reinterpret_cast<BYTE*>(result.pixels().data())))) return {};
    apply_rounding(result, style.radius);
    return result;
}

} // namespace wsnip::win
