#include "win/selection_view.hpp"
#include "win/save_folders.hpp"

namespace wsnip::win {
namespace {

// The 16-DIP design grid is independent of the target and monitor. Cache paths, never DPI or theme colors.
struct Glyph {
    ComPtr<ID2D1PathGeometry> path;
    float width{1.45f};
    bool filled{};
};

struct GlyphPath {
    ID2D1GeometrySink& sink;
    bool started{};

    void end(D2D1_FIGURE_END mode = D2D1_FIGURE_END_OPEN) {
        if (started) sink.EndFigure(mode);
        started = false;
    }
    void move(float x, float y) {
        end();
        sink.BeginFigure({x, y}, D2D1_FIGURE_BEGIN_FILLED);
        started = true;
    }
    void line(float x, float y) { sink.AddLine({x, y}); }
    void bend(float x, float y, float end_x, float end_y) {
        sink.AddQuadraticBezier(D2D1::QuadraticBezierSegment({x, y}, {end_x, end_y}));
    }
    void close() { end(D2D1_FIGURE_END_CLOSED); }
    void box(float x, float y, float w, float h, float radius) {
        move(x + radius, y);
        line(x + w - radius, y); bend(x + w, y, x + w, y + radius);
        line(x + w, y + h - radius); bend(x + w, y + h, x + w - radius, y + h);
        line(x + radius, y + h); bend(x, y + h, x, y + h - radius);
        line(x, y + radius); bend(x, y, x + radius, y);
        close();
    }
    void ring(float x, float y, float r) {
        move(x - r, y);
        sink.AddArc(D2D1::ArcSegment({x + r, y}, {r, r}, 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        sink.AddArc(D2D1::ArcSegment({x - r, y}, {r, r}, 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        close();
    }
};

void trace_save_symbol(GlyphPath& p, Glyph& glyph, SaveSymbol symbol) {
    glyph.width = 1.3f;
    switch (symbol) {
    case SaveSymbol::Preferred:
        glyph.filled = true;
        p.move(8, 0.8f); p.line(10.2f, 5.3f); p.line(15.4f, 6); p.line(11.6f, 9.6f);
        p.line(12.5f, 14.8f); p.line(8, 12.35f); p.line(3.5f, 14.8f); p.line(4.4f, 9.6f);
        p.line(0.6f, 6); p.line(5.8f, 5.3f); p.close();
        break;
    case SaveSymbol::Desktop:
        p.box(1, 2.3f, 14, 11.4f, 1.9f);
        p.move(1, 5.2f); p.line(15, 5.2f);
        p.move(5.4f, 11.3f); p.line(10.6f, 11.3f);
        break;
    case SaveSymbol::Downloads:
        p.ring(8, 8, 6.5f);
        p.move(8, 4.5f); p.line(8, 11.1f);
        p.move(5.2f, 8.45f); p.line(8, 11.3f); p.line(10.8f, 8.45f);
        break;
    case SaveSymbol::Pictures:
        p.box(1, 2.25f, 14, 11.5f, 1.7f);
        p.ring(5, 6.1f, 1.05f);
        p.move(1.4f, 12.4f); p.line(5.1f, 9.3f); p.line(7.2f, 11);
        p.line(10.8f, 7.25f); p.line(14.7f, 11.4f);
        break;
    case SaveSymbol::Documents:
        p.move(9.3f, 1.5f); p.line(13, 5.2f); p.line(13, 13);
        p.bend(13, 14.5f, 11.5f, 14.5f); p.line(4.5f, 14.5f); p.bend(3, 14.5f, 3, 13);
        p.line(3, 3); p.bend(3, 1.5f, 4.5f, 1.5f); p.close();
        p.move(9, 1.75f); p.line(9, 5.5f); p.line(12.8f, 5.5f);
        break;
    case SaveSymbol::Folder:
    case SaveSymbol::SaveAs:
        p.move(1, 4); p.bend(1, 2.5f, 2.5f, 2.5f); p.line(6, 2.5f);
        p.line(7.8f, 4.3f); p.line(13.5f, 4.3f); p.bend(15, 4.3f, 15, 5.8f);
        p.line(15, 12); p.bend(15, 13.5f, 13.5f, 13.5f); p.line(2.5f, 13.5f);
        p.bend(1, 13.5f, 1, 12); p.close();
        if (symbol == SaveSymbol::SaveAs) {
            p.move(8, 6.3f); p.line(8, 11.5f); p.move(5.4f, 8.9f); p.line(10.6f, 8.9f);
        } else {
            p.move(1, 6.25f); p.line(15, 6.25f);
        }
        break;
    }
}

void trace_capture_symbol(GlyphPath& p, Glyph& glyph, Item item) {
    switch (item) {
    case Item::Rectangle: p.box(1.25f, 2, 13.5f, 12, 2); break;
    case Item::Ellipse: p.ring(8, 8, 6.8f); break;
    case Item::Spotlight:
        p.move(1, 13.5f); p.line(15, 13.5f);
        p.move(4, 10.5f); p.bend(4, 6.7f, 8, 6.7f); p.bend(12, 6.7f, 12, 10.5f);
        p.move(8, 1.5f); p.line(8, 3.6f);
        p.move(1.75f, 4.2f); p.line(3.4f, 5.7f); p.move(14.25f, 4.2f); p.line(12.6f, 5.7f);
        break;
    case Item::Pen:
        p.move(1.3f, 14.7f); p.line(2.2f, 10.8f); p.line(11.2f, 1.8f);
        p.bend(12.3f, 0.7f, 13.3f, 1.7f); p.line(14.3f, 2.7f); p.bend(15.3f, 3.7f, 14.2f, 4.8f);
        p.line(5.2f, 13.8f); p.close(); p.move(9.9f, 3.1f); p.line(12.9f, 6.1f);
        break;
    case Item::Highlight:
        p.move(6.1f, 8); p.line(12.4f, 1.6f); p.line(14.7f, 3.9f); p.line(8.5f, 10.4f);
        p.line(7.4f, 10.6f); p.line(5.3f, 12.6f); p.line(3.9f, 11.2f); p.line(5.8f, 9.1f); p.close();
        p.move(6.1f, 8); p.line(8.5f, 10.4f); p.move(1.4f, 14.5f); p.line(14.6f, 14.5f);
        break;
    case Item::Line: p.move(1.9f, 14.1f); p.line(14.1f, 1.9f); break;
    case Item::Arrow:
        glyph.width = 1.65f;
        p.move(2, 14); p.line(14, 2); p.move(5.35f, 2); p.line(14, 2); p.line(14, 10.65f);
        break;
    case Item::Text:
        glyph.width = 1.55f;
        p.move(1.85f, 4.2f); p.line(1.85f, 1.65f); p.line(14.15f, 1.65f); p.line(14.15f, 4.2f);
        p.move(8, 1.65f); p.line(8, 14.35f); p.move(5.5f, 14.35f); p.line(10.5f, 14.35f);
        break;
    case Item::Blur:
        glyph.width = 1.3f;
        p.ring(8, 8, 6.8f); p.move(8, 4); p.bend(13.6f, 11.2f, 8, 11.6f); p.bend(2.4f, 11.2f, 8, 4);
        break;
    case Item::Eraser:
        p.move(5, 14.2f); p.line(1.75f, 11); p.bend(0.7f, 10, 1.75f, 8.95f);
        p.line(9, 1.7f); p.bend(10, 0.7f, 11, 1.7f); p.line(14.3f, 5); p.bend(15.35f, 6, 14.3f, 7.05f);
        p.line(7.15f, 14.2f); p.move(5, 14.2f); p.line(14.5f, 14.2f); p.move(5.5f, 5.4f); p.line(10.6f, 10.5f);
        break;
    case Item::LongShot:
        glyph.width = 1.3f;
        p.move(1.65f, 7.8f); p.line(1.65f, 3.3f); p.bend(1.65f, 1.5f, 3.45f, 1.5f);
        p.line(12.55f, 1.5f); p.bend(14.35f, 1.5f, 14.35f, 3.3f); p.line(14.35f, 7.8f);
        p.ring(4.55f, 12.6f, 1.85f); p.ring(11.45f, 12.6f, 1.85f);
        p.move(5.85f, 11.15f); p.line(11.1f, 5.25f); p.move(10.15f, 11.15f); p.line(4.9f, 5.25f);
        break;
    case Item::Record:
        p.box(1, 2.3f, 9.25f, 11.4f, 1.9f);
        p.move(10.25f, 6.1f); p.line(14.9f, 3.6f); p.line(14.9f, 12.4f); p.line(10.25f, 9.9f);
        break;
    case Item::Ocr:
        p.move(1.5f, 5); p.line(1.5f, 3.2f); p.bend(1.5f, 1.5f, 3.2f, 1.5f); p.line(5, 1.5f);
        p.move(11, 1.5f); p.line(12.8f, 1.5f); p.bend(14.5f, 1.5f, 14.5f, 3.2f); p.line(14.5f, 5);
        p.move(14.5f, 11); p.line(14.5f, 12.8f); p.bend(14.5f, 14.5f, 12.8f, 14.5f); p.line(11, 14.5f);
        p.move(5, 14.5f); p.line(3.2f, 14.5f); p.bend(1.5f, 14.5f, 1.5f, 12.8f); p.line(1.5f, 11);
        p.move(5, 11.4f); p.line(8, 4.6f); p.line(11, 11.4f); p.move(6.1f, 9.15f); p.line(9.9f, 9.15f);
        break;
    case Item::Formula:
        glyph.width = 1.55f;
        p.move(9.5f, 1.8f); p.bend(6.95f, 0.8f, 6.25f, 4.15f); p.line(4.4f, 11.9f); p.bend(3.6f, 15.1f, 1, 14.2f);
        p.move(2.65f, 6.15f); p.line(8.1f, 6.15f);
        p.move(9.9f, 7.3f); p.line(14.65f, 13.6f); p.move(15.1f, 7.3f); p.line(9.45f, 13.6f);
        break;
    case Item::Translate:
        p.move(1, 3.35f); p.line(9.55f, 3.35f); p.move(5.2f, 1.3f); p.line(5.2f, 3.35f);
        p.move(8.05f, 3.6f); p.bend(6.85f, 9.35f, 1.6f, 11); p.move(3.1f, 5.9f); p.bend(4.1f, 8.3f, 6.75f, 9.5f);
        p.move(7.5f, 14.5f); p.line(11.2f, 5.9f); p.line(14.9f, 14.5f); p.move(8.9f, 11.75f); p.line(13.5f, 11.75f);
        break;
    case Item::Pin:
        p.move(3.6f, 1.5f); p.line(12.4f, 1.5f); p.move(5, 1.5f); p.line(5, 6);
        p.bend(2.6f, 7.2f, 2.4f, 10.2f); p.line(13.6f, 10.2f); p.bend(13.4f, 7.2f, 11, 6); p.line(11, 1.5f);
        p.move(8, 10.2f); p.line(8, 14.75f);
        break;
    case Item::Shelve:
        p.move(2.65f, 14.8f); p.line(2.65f, 3); p.bend(2.65f, 1.5f, 4.15f, 1.5f);
        p.line(11.85f, 1.5f); p.bend(13.35f, 1.5f, 13.35f, 3); p.line(13.35f, 14.8f); p.line(8, 11.2f); p.close();
        break;
    case Item::Save:
        p.move(1.35f, 9.8f); p.line(1.35f, 12.6f); p.bend(1.35f, 14.4f, 3.15f, 14.4f);
        p.line(12.85f, 14.4f); p.bend(14.65f, 14.4f, 14.65f, 12.6f); p.line(14.65f, 9.8f);
        p.move(8, 1.3f); p.line(8, 10); p.move(4.5f, 6.55f); p.line(8, 10); p.line(11.5f, 6.55f);
        break;
    case Item::SaveMenu:
        glyph.width = 1.4f;
        p.move(5.5f, 6.8f); p.line(8, 9.3f); p.line(10.5f, 6.8f);
        break;
    case Item::Cancel:
        p.move(2.4f, 2.4f); p.line(13.6f, 13.6f); p.move(2.4f, 13.6f); p.line(13.6f, 2.4f);
        break;
    case Item::Undo: case Item::Redo:
        p.move(5.35f, 1.6f); p.line(1.6f, 5.35f); p.line(5.35f, 9.1f);
        p.move(1.6f, 5.35f); p.line(10, 5.35f); p.bend(14.5f, 5.35f, 14.5f, 9.8f);
        p.bend(14.5f, 14.2f, 10, 14.2f); p.line(6.5f, 14.2f);
        break;
    case Item::PolylineMode:
        glyph.width = 1.7f;
        p.move(1, 13); p.line(5, 4); p.line(11, 11); p.line(15, 2);
        break;
    case Item::DashedLine:
        p.move(1.5f, 8); p.line(4.5f, 8); p.move(7, 8); p.line(9, 8); p.move(11.5f, 8); p.line(14.5f, 8);
        break;
    case Item::ArrowOpenV:
        p.move(2.3f, 13.7f); p.line(13.7f, 2.3f);
        p.move(6.9f, 2.3f); p.line(13.7f, 2.3f); p.line(13.7f, 9.1f);
        break;
    case Item::ArrowClassic: case Item::ArrowDouble:
        glyph.filled = true;
        p.move(14.4f, 1.6f); p.line(12, 8); p.line(10.8f, 6.4f);
        if (item == Item::ArrowDouble) {
            p.line(6.4f, 10.8f); p.line(8, 12); p.line(1.6f, 14.4f); p.line(4, 8); p.line(5.2f, 9.6f);
        } else {
            p.line(2.6f, 14.6f); p.line(1.4f, 13.4f);
        }
        p.line(9.6f, 5.2f); p.line(8, 4); p.close();
        break;
    case Item::ArrowTapered:
        glyph.filled = true;
        p.move(1.85f, 14.65f); p.line(12.3f, 5.6f); p.line(12.35f, 8.05f); p.line(14.4f, 1.6f);
        p.line(7.95f, 3.65f); p.line(10.4f, 3.7f); p.line(1.35f, 14.15f); p.close();
        break;
    default: break;
    }
}

template<class Symbol>
Glyph build_glyph(ID2D1Factory& factory, Symbol item, void (*trace)(GlyphPath&, Glyph&, Symbol)) {
    Glyph glyph;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(factory.CreatePathGeometry(&glyph.path)) || FAILED(glyph.path->Open(&sink))) return {};
    GlyphPath p{*sink.Get()};
    trace(p, glyph, item);
    p.end();
    if (FAILED(sink->Close())) return {};
    return glyph;
}

} // namespace

struct ToolbarGlyphCache {
    std::array<Glyph, static_cast<size_t>(Item::BarcodeFirst)> glyphs;
    std::array<Glyph, static_cast<size_t>(SaveSymbol::SaveAs) + 1> save;
    ComPtr<ID2D1StrokeStyle> round;
    ComPtr<ID2D1PathGeometry> corner;
};

namespace {
ToolbarGlyphCache& paths(const Graphics& graphics) {
    if (!graphics.toolbar_glyphs) {
        auto cache = std::make_shared<ToolbarGlyphCache>();
        const auto style = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                       D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
        graphics.d2d->CreateStrokeStyle(&style, nullptr, 0, &cache->round);
        graphics.toolbar_glyphs = std::move(cache);
    }
    return *graphics.toolbar_glyphs;
}
} // namespace

void draw_tool_corner(Painter& pen, Point corner, float scale, D2D1_COLOR_F ink) {
    auto& path = paths(pen.graphics()).corner;
    if (!path) {
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(pen.graphics().d2d->CreatePathGeometry(&path)) || FAILED(path->Open(&sink))) return;
        GlyphPath p{*sink.Get()};
        p.move(-3.8f, 0); p.line(0, -3.8f); p.line(0, 0); p.close();
        if (FAILED(sink->Close())) { path.Reset(); return; }
    }
    D2D1_MATRIX_3X2_F saved{};
    auto& target = pen.target();
    target.GetTransform(&saved);
    target.SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) * D2D1::Matrix3x2F::Translation(vector(corner).x, vector(corner).y) * saved);
    target.FillGeometry(path.Get(), pen.brush(ink));
    target.SetTransform(saved);
}

void draw_save_glyph(Painter& pen, SaveSymbol symbol, Point center, float scale, D2D1_COLOR_F ink) {
    auto& cache = paths(pen.graphics());
    auto& glyph = cache.save.at(static_cast<size_t>(symbol));
    if (!glyph.path) glyph = build_glyph(*pen.graphics().d2d.Get(), symbol, trace_save_symbol);
    if (!glyph.path) return;
    auto& target = pen.target();
    auto* brush = pen.brush(ink);
    D2D1_MATRIX_3X2_F saved{};
    target.GetTransform(&saved);
    target.SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) *
        D2D1::Matrix3x2F::Translation(center.x - 8 * scale, center.y - 8 * scale) * saved);
    if (glyph.filled) target.FillGeometry(glyph.path.Get(), brush);
    else target.DrawGeometry(glyph.path.Get(), brush, glyph.width, cache.round.Get());
    target.SetTransform(saved);
}

void draw_capture_glyph(Painter& pen, Item item, Point center, float scale, D2D1_COLOR_F ink) {
    if (is_barcode_item(item)) return;
    auto& target = pen.target();
    D2D1_MATRIX_3X2_F saved{};
    target.GetTransform(&saved);
    const float sx = item == Item::Redo ? -scale : scale;
    target.SetTransform(D2D1::Matrix3x2F::Scale(sx, scale) *
        D2D1::Matrix3x2F::Translation(center.x - 8 * sx, center.y - 8 * scale) * saved);
    if (item == Item::SolidRedaction) {
        target.FillRoundedRectangle(D2D1::RoundedRect({0.9f, 4.3f, 15.1f, 11.7f}, 1.7f, 1.7f), pen.brush(ink));
    } else if (item == Item::Mosaic) {
        for (int row = 0; row < 3; ++row) {
            for (int col = 0; col < 3; ++col) {
                const float x = 1.25f + col * 5, y = 1.25f + row * 5;
                auto tint = ink;
                if ((row + col) % 2) tint.a *= 0.35f;
                target.FillRoundedRectangle(D2D1::RoundedRect({x, y, x + 3.5f, y + 3.5f}, 0.72f, 0.72f), pen.brush(tint));
            }
        }
    } else {
        auto& cache = paths(pen.graphics());
        auto& glyph = cache.glyphs[static_cast<size_t>(item)];
        if (!glyph.path) glyph = build_glyph(*pen.graphics().d2d.Get(), item, trace_capture_symbol);
        if (glyph.path) {
            if (glyph.filled) target.FillGeometry(glyph.path.Get(), pen.brush(ink));
            else target.DrawGeometry(glyph.path.Get(), pen.brush(ink), glyph.width, cache.round.Get());
        }
    }
    target.SetTransform(saved);
}

} // namespace wsnip::win
