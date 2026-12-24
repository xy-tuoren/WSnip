#include "win/formula_preview.hpp"

#include "core/formula.hpp"

#include <commctrl.h>
#include <cmath>
#include <utility>

namespace wsnip::win {
namespace {
using Kind = FormulaPart::Kind;
struct Stroke { D2D1_POINT_2F start, end; };
struct MathBox {
    float width{}, above{}, below{}, x{}, y{};
    float rule{};
    ComPtr<IDWriteTextLayout> text;
    std::vector<MathBox> children;
    std::vector<Stroke> strokes;

    void place(MathBox child, float dx, float dy) {
        above = std::max(above, child.above - dy);
        below = std::max(below, child.below + dy);
        width = std::max(width, child.width + dx);
        child.x = dx;
        child.y = dy;
        children.push_back(std::move(child));
    }

    void line(float x0, float y0, float x1, float y1) {
        strokes.push_back({D2D1::Point2F(x0, y0), D2D1::Point2F(x1, y1)});
    }

    void draw(ID2D1RenderTarget& target, ID2D1Brush& brush, float left, float baseline) const {
        left += x;
        baseline += y;
        if (text) target.DrawTextLayout(D2D1::Point2F(left, baseline - above), text.Get(), &brush);
        for (const auto& child : children) child.draw(target, brush, left, baseline);
        for (const auto& [start, end] : strokes)
            target.DrawLine(D2D1::Point2F(left + start.x, baseline + start.y),
                            D2D1::Point2F(left + end.x, baseline + end.y), &brush, rule);
    }
};

wchar_t grid_fence(std::wstring_view environment) {
    if (environment == L"pmatrix") return L'(';
    if (environment == L"bmatrix") return L'[';
    if (environment == L"Bmatrix" || environment == L"cases") return L'{';
    if (environment == L"vmatrix") return L'|';
    if (environment == L"Vmatrix") return L'‖';
    return 0;
}

void draw_grid_fence(MathBox& box, wchar_t fence, float outer, float inward, float top, float bottom, float size) {
    const auto point = [&](float x, float y) { return D2D1::Point2F(outer + inward * x, y); };
    const auto line = [&](float x0, float y0, float x1, float y1) {
        const auto a = point(x0, y0), b = point(x1, y1);
        box.line(a.x, a.y, b.x, b.y);
    };
    const auto curve = [&](D2D1_POINT_2F a, D2D1_POINT_2F b, D2D1_POINT_2F c, D2D1_POINT_2F d) {
        auto previous = a;
        for (int i = 1; i <= 8; ++i) {
            const auto t = i / 8.0f, u = 1 - t;
            const auto blend = [&](float v0, float v1, float v2, float v3) {
                return u * u * u * v0 + 3 * u * u * t * v1 + 3 * u * t * t * v2 + t * t * t * v3;
            };
            const auto next = D2D1::Point2F(blend(a.x, b.x, c.x, d.x), blend(a.y, b.y, c.y, d.y));
            line(previous.x, previous.y, next.x, next.y);
            previous = next;
        }
    };
    const float width = size * 0.29f;
    const float height = bottom - top;
    switch (fence) {
    case L'(':
        curve({width, top}, {0, top + height * 0.21f}, {0, bottom - height * 0.21f}, {width, bottom});
        break;
    case L'{': {
        const auto middle = (top + bottom) * 0.5f;
        const auto shoulder = std::min(height / 4, size * 0.42f);
        const auto x = width * 0.55f;
        curve({width, top}, {x, top}, {x, top + shoulder * 0.35f}, {x, top + shoulder});
        line(x, top + shoulder, x, middle - shoulder);
        curve({x, middle - shoulder}, {x, middle - shoulder * 0.36f}, {x * 0.48f, middle}, {0, middle});
        curve({0, middle}, {x * 0.48f, middle}, {x, middle + shoulder * 0.36f}, {x, middle + shoulder});
        line(x, middle + shoulder, x, bottom - shoulder);
        curve({x, bottom - shoulder}, {x, bottom - shoulder * 0.35f}, {x, bottom}, {width, bottom});
        break;
    }
    case L'[':
        line(width, top, 0, top);
        line(0, top, 0, bottom);
        line(0, bottom, width, bottom);
        break;
    case L'‖':
        line(width * 0.57f, top, width * 0.57f, bottom);
        [[fallthrough]];
    case L'|':
        line(0, top, 0, bottom);
        break;
    }
}

class MathLayout {
public:
    explicit MathLayout(IDWriteFactory& factory) : factory_(factory) {
        if (SUCCEEDED(factory_.CreateTextFormat(L"Cambria Math", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 24, L"", &format_)))
            format_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }

    MathBox measure(const FormulaPart& part, float size) {
        switch (part.kind) {
        case Kind::Text: return label(part.text, size);
        case Kind::Row: return row(part, size);
        case Kind::Fraction: return fraction(part, size);
        case Kind::Radical: return radical(part, size);
        case Kind::Scripts: return scripts(part, size);
        case Kind::Break: return {};
        case Kind::Grid: return grid(part, size);
        }
        return {};
    }

private:
    MathBox label(std::wstring_view text, float size) {
        MathBox box;
        if (text.empty() || !format_) return box;
        const auto length = static_cast<UINT32>(text.size());
        if (FAILED(factory_.CreateTextLayout(text.data(), length, format_.Get(), 16384, 2048, &box.text))) return {};
        if (size != 24) box.text->SetFontSize(size, {0, length});
        DWRITE_TEXT_METRICS metrics{};
        DWRITE_LINE_METRICS line{};
        UINT32 count{};
        if (FAILED(box.text->GetMetrics(&metrics)) || FAILED(box.text->GetLineMetrics(&line, 1, &count)) || count != 1) return {};
        box.width = metrics.widthIncludingTrailingWhitespace;
        box.above = line.baseline;
        box.below = line.height - line.baseline;
        return box;
    }

    MathBox row(const FormulaPart& part, float size) {
        MathBox lines, line;
        float baseline = 0;
        const auto finish = [&] {
            line.above = std::max(line.above, size * 0.77f);
            line.below = std::max(line.below, size * 0.21f);
            if (!lines.children.empty()) baseline = lines.below + size * 0.25f + line.above;
            lines.place(std::move(line), 0, baseline);
            line = {};
        };
        for (const auto& item : part.children) {
            if (item.kind == Kind::Break) finish();
            else line.place(measure(item, size), line.width, 0);
        }
        if (lines.children.empty()) return line;
        finish();
        return lines;
    }

    MathBox grid(const FormulaPart& part, float size) {
        if (part.children.empty()) return {};
        const bool cases = part.text == L"cases";
        const bool aligned = part.text == L"aligned";
        const bool equations = aligned || part.text == L"gathered";
        const bool compact = part.text == L"smallmatrix";
        const float inner = std::max(8.0f, size * (equations ? 1.0f : compact ? 0.66f : 0.88f));
        const float row_gap = inner * 0.13f;
        const auto col_gap = [&](size_t column) {
            if (aligned) return inner * (column % 2 == 0 ? 0.12f : 1.0f);
            return inner * (cases ? 0.82f : 0.57f);
        };
        struct GridRow { float above, below; std::vector<MathBox> cells; };
        std::vector<GridRow> rows;
        std::vector<float> widths;
        float height = 0;
        for (const auto& row : part.children) {
            GridRow measured{inner * 0.72f, inner * 0.21f, {}};
            if (widths.size() < row.children.size()) widths.resize(row.children.size());
            for (size_t column = 0; column < row.children.size(); ++column) {
                auto cell = measure(row.children[column], inner);
                widths[column] = std::max(widths[column], cell.width);
                measured.above = std::max(measured.above, cell.above);
                measured.below = std::max(measured.below, cell.below);
                measured.cells.push_back(std::move(cell));
            }
            if (!rows.empty()) height += row_gap;
            height += measured.above + measured.below;
            rows.push_back(std::move(measured));
        }
        float content_width = 0;
        for (size_t column = 0; column < widths.size(); ++column) {
            if (column > 0) content_width += col_gap(column - 1);
            content_width += widths[column];
        }
        const auto fence = grid_fence(part.text);
        const auto left = fence ? size * 0.53f : 0.0f;
        const auto right = fence && !cases ? size * 0.53f : 0.0f;
        const auto top = -height * 0.5f - size * 0.22f;
        const auto fence_pad = fence ? size * 0.12f : 0.0f;
        MathBox box;
        box.width = left + content_width + right;
        box.above = -top + fence_pad;
        box.below = std::max(0.0f, top + height + fence_pad);
        float y = top;
        for (auto& row : rows) {
            y += row.above;
            float x = left;
            for (size_t column = 0; column < row.cells.size(); ++column) {
                auto& cell = row.cells[column];
                const auto spare = widths[column] - cell.width;
                auto offset = spare * 0.5f;
                if (cases || (aligned && column % 2 == 1)) offset = 0;
                else if (aligned) offset = spare;
                box.place(std::move(cell), x + offset, y);
                x += widths[column] + col_gap(column);
            }
            y += row.below + row_gap;
        }
        if (fence) {
            box.rule = std::max(0.95f, size * 0.048f);
            const auto inset = size * 0.085f;
            const auto bottom = top + height + fence_pad;
            draw_grid_fence(box, fence, inset, 1, top - fence_pad, bottom, size);
            if (!cases) draw_grid_fence(box, fence, box.width - inset, -1, top - fence_pad, bottom, size);
        }
        return box;
    }

    MathBox fraction(const FormulaPart& part, float size) {
        const auto inner_size = std::max(8.0f, size * 0.82f);
        auto top = measure(part.children[0], inner_size);
        auto bottom = measure(part.children[1], inner_size);
        MathBox box;
        box.width = std::max(top.width, bottom.width) + size * 0.30f;
        const auto axis = -size * 0.22f;
        const auto top_x = (box.width - top.width) * 0.5f;
        const auto top_y = axis - size * 0.10f - top.below;
        const auto bottom_x = (box.width - bottom.width) * 0.5f;
        const auto bottom_y = axis + size * 0.10f + bottom.above;
        box.place(std::move(top), top_x, top_y);
        box.place(std::move(bottom), bottom_x, bottom_y);
        box.rule = std::max(0.85f, size * 0.045f);
        box.line(0, axis, box.width, axis);
        return box;
    }

    MathBox radical(const FormulaPart& part, float size) {
        auto inside = measure(part.children[0], size);
        auto index = measure(part.children[1], std::max(8.0f, size * 0.48f));
        const auto left = std::max(0.0f, index.width - size * 0.22f);
        const auto bar = -std::max(inside.above, size * 0.7f) - size * 0.12f;
        const auto bottom = std::max(inside.below * 0.55f, size * 0.09f);
        const auto shoulder = left + size * 0.58f;
        MathBox box;
        box.width = shoulder + inside.width + size * 0.25f;
        box.above = -bar + size * 0.04f;
        box.below = bottom;
        box.rule = std::max(0.85f, size * 0.050f);
        box.line(left, -size * 0.19f, left + size * 0.13f, -size * 0.25f);
        box.line(left + size * 0.13f, -size * 0.25f, left + size * 0.30f, bottom);
        box.line(left + size * 0.30f, bottom, shoulder, bar);
        box.line(shoulder, bar, box.width, bar);
        box.place(std::move(index), 0, bar + (bottom - bar) * 0.35f);
        box.place(std::move(inside), shoulder + size * 0.11f, 0);
        return box;
    }

    MathBox scripts(const FormulaPart& part, float size) {
        auto base = measure(part.children[0], size);
        const auto inner_size = std::max(8.0f, size * 0.68f);
        auto upper = measure(part.children[1], inner_size);
        auto lower = measure(part.children[2], inner_size);
        const auto x = base.width + size * 0.035f;
        const auto up = -std::max(base.above * 0.61f, upper.below + size * 0.24f);
        const auto down = std::max(size * 0.27f, lower.above + base.below * 0.45f - size * 0.20f);
        MathBox box;
        box.place(std::move(base), 0, 0);
        if (upper.width > 0) box.place(std::move(upper), x, up);
        if (lower.width > 0) box.place(std::move(lower), x, down);
        return box;
    }

    IDWriteFactory& factory_;
    ComPtr<IDWriteTextFormat> format_;
};

constexpr float padding = 12.0f;
int pixels(float dips, int dpi) { return static_cast<int>(std::ceil(dips * dpi / 96.0f)); }
} // namespace

struct FormulaPreview::Layout { MathBox box; };
FormulaPreview::FormulaPreview() = default;
FormulaPreview::~FormulaPreview() = default;

bool FormulaPreview::attach(HWND window, const Graphics& graphics) {
    if (!window || !SetWindowSubclass(window, dispatch, 1, reinterpret_cast<DWORD_PTR>(this))) return false;
    window_ = window;
    graphics_ = &graphics;
    return true;
}

void FormulaPreview::set_source(std::wstring_view source) {
    auto layout = std::make_unique<Layout>();
    if (!source.empty()) layout->box = MathLayout(*graphics_->type.Get()).measure(parse_formula(source), 24);
    layout_ = std::move(layout);
    update_scrollbars();
    InvalidateRect(window_, nullptr, FALSE);
}

void FormulaPreview::appearance(Palette palette, D2D1_COLOR_F background, int dpi) {
    palette_ = palette;
    background_ = background;
    dpi_ = dpi;
    update_scrollbars();
    InvalidateRect(window_, nullptr, FALSE);
}

void FormulaPreview::paint() {
    if (!surface_.open(*graphics_, window_, {}, false)) return;
    auto& target = *surface_.target.Get();
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(target.CreateSolidColorBrush(palette_.ink, &brush))) return;
    const auto scale = dpi_ / 96.0f;
    const auto view = target.GetSize();
    const auto width = view.width / scale, height = view.height / scale;
    target.BeginDraw();
    target.SetTransform(D2D1::Matrix3x2F::Scale(scale, scale));
    target.Clear(background_);
    if (layout_) {
        const auto& box = layout_->box;
        const auto extent = box.above + box.below;
        const auto x = std::max(padding, (width - box.width) * 0.5f) - GetScrollPos(window_, SB_HORZ) / scale;
        const auto y = std::max(padding, (height - extent) * 0.5f) - GetScrollPos(window_, SB_VERT) / scale;
        box.draw(target, *brush.Get(), x, y + box.above);
    }
    if (GetFocus() == window_ && width > 2 && height > 2) {
        brush->SetColor(palette_.blue);
        target.DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(1, 1, width - 1, height - 1), 5.0f, 5.0f), brush.Get(), 1.5f);
    }
    if (FAILED(target.EndDraw())) surface_.reset();
}

void FormulaPreview::update_scrollbars() {
    if (!window_ || sizing_) return;
    sizing_ = true;
    const auto width = layout_ ? pixels(layout_->box.width + 2 * padding, dpi_) : 0;
    const auto height = layout_ ? pixels(layout_->box.above + layout_->box.below + 2 * padding, dpi_) : 0;
    // Hiding one bar makes room for the other axis. Re-evaluate both after the client area changes.
    for (int pass = 0; pass < 3; ++pass) {
        RECT area{};
        GetClientRect(window_, &area);
        const auto update = [&](int axis, int extent, LONG visible) {
            SCROLLINFO info{};
            info.cbSize = sizeof(info);
            info.fMask = SIF_RANGE | SIF_PAGE;
            info.nMax = std::max(0, extent - 1);
            info.nPage = static_cast<UINT>(std::max<LONG>(1, visible));
            SetScrollInfo(window_, axis, &info, TRUE);
        };
        update(SB_HORZ, width, area.right);
        update(SB_VERT, height, area.bottom);
        RECT resized{};
        GetClientRect(window_, &resized);
        if (area.right == resized.right && area.bottom == resized.bottom) break;
    }
    sizing_ = false;
}

void FormulaPreview::scroll(int axis, int action) {
    SCROLLINFO info{};
    info.cbSize = sizeof(info);
    info.fMask = SIF_ALL;
    if (!GetScrollInfo(window_, axis, &info)) return;
    const auto before = info.nPos;
    const auto step = pixels(26, dpi_);
    switch (action) {
    case SB_LINEUP: info.nPos -= step; break;
    case SB_LINEDOWN: info.nPos += step; break;
    case SB_PAGEUP: info.nPos -= static_cast<int>(info.nPage); break;
    case SB_PAGEDOWN: info.nPos += static_cast<int>(info.nPage); break;
    case SB_THUMBTRACK: case SB_THUMBPOSITION: info.nPos = info.nTrackPos; break;
    case SB_TOP: info.nPos = info.nMin; break;
    case SB_BOTTOM: info.nPos = info.nMax; break;
    default: return;
    }
    info.fMask = SIF_POS;
    if (SetScrollInfo(window_, axis, &info, TRUE) != before) InvalidateRect(window_, nullptr, FALSE);
}

LRESULT CALLBACK FormulaPreview::dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR custom) {
    auto& self = *reinterpret_cast<FormulaPreview*>(custom);
    switch (message) {
    case WM_PAINT: {
        PAINTSTRUCT update{};
        if (BeginPaint(window, &update)) {
            self.paint();
            EndPaint(window, &update);
        }
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: self.update_scrollbars(); break;
    case WM_LBUTTONDOWN: SetFocus(window); return 0;
    case WM_SETFOCUS: case WM_KILLFOCUS: InvalidateRect(window, nullptr, FALSE); break;
    case WM_GETDLGCODE: return DLGC_WANTARROWS;
    case WM_HSCROLL: case WM_VSCROLL:
        self.scroll(message == WM_HSCROLL ? SB_HORZ : SB_VERT, LOWORD(wp));
        return 0;
    case WM_MOUSEWHEEL: {
        self.wheel_remainder_ += GET_WHEEL_DELTA_WPARAM(wp);
        while (std::abs(self.wheel_remainder_) >= WHEEL_DELTA) {
            const bool back = self.wheel_remainder_ > 0;
            self.scroll(SB_VERT, back ? SB_LINEUP : SB_LINEDOWN);
            self.wheel_remainder_ += back ? -WHEEL_DELTA : WHEEL_DELTA;
        }
        return 0;
    }
    case WM_KEYDOWN:
        switch (wp) {
        case VK_UP: self.scroll(SB_VERT, SB_LINEUP); return 0;
        case VK_DOWN: self.scroll(SB_VERT, SB_LINEDOWN); return 0;
        case VK_LEFT: self.scroll(SB_HORZ, SB_LINEUP); return 0;
        case VK_RIGHT: self.scroll(SB_HORZ, SB_LINEDOWN); return 0;
        case VK_PRIOR: self.scroll(SB_VERT, SB_PAGEUP); return 0;
        case VK_NEXT: self.scroll(SB_VERT, SB_PAGEDOWN); return 0;
        default: break;
        }
        break;
    case WM_NCDESTROY:
        self.surface_.reset();
        self.window_ = nullptr;
        RemoveWindowSubclass(window, dispatch, id);
        break;
    default: break;
    }
    return DefSubclassProc(window, message, wp, lp);
}

} // namespace wsnip::win
