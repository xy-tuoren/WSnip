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
        target.DrawRectangle(D2D1::RectF(1, 1, width - 1, height - 1), brush.Get(), 1.5f);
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
