#include "win/text_note.hpp"

#include <cmath>
#include <string>

namespace wsnip::win {
namespace {
constexpr auto space = L" \t\r\n";
constexpr size_t max_characters = 2200;
constexpr size_t max_lines = 28;
constexpr int max_width = 520, max_body = 560;
constexpr int pad = 18, top = 16, footer = 26, bottom = 14;
constexpr uint64_t max_display_pixels = 8ull * 1024 * 1024;

bool looks_like_code(std::wstring_view text) {
    if (text.empty()) return false;
    if ((text.front() == L'{' && text.back() == L'}') || (text.front() == L'[' && text.back() == L']')) return true;
    constexpr std::array markers{L"func ", L"def ", L"const ", L"import ", L"class ", L"struct ", L"=>", L"->", L"Error:", L"Exception"};
    if (std::ranges::any_of(markers, [&](auto token) { return text.find(token) != text.npos; })) return true;
    const auto symbols = std::ranges::count_if(text, [](wchar_t ch) { return std::wstring_view(L"{}[]();=<>`").find(ch) != std::wstring_view::npos; });
    return symbols >= 6 && static_cast<size_t>(symbols) >= (text.size() * 45 + 999) / 1000;
}

std::wstring line_breaks(std::wstring_view text) {
    std::wstring result;
    result.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'\r') {
            result.push_back(L'\n');
            if (i + 1 < text.size() && text[i + 1] == L'\n') ++i;
        } else result.push_back(text[i]);
    }
    return result;
}

size_t visible_length(std::wstring_view text) {
    size_t lines = 1, count = 0;
    for (; count < text.size() && count < max_characters; ++count) {
        if (text[count] == L'\n' && ++lines > max_lines) break;
    }
    if (count && count < text.size() && text[count - 1] >= 0xd800 && text[count - 1] <= 0xdbff) --count;
    return count;
}
} // namespace

Image render_text_note(std::wstring_view text, bool chinese, int dpi) {
    if (dpi <= 0) return {};
    const auto start = text.find_first_not_of(space);
    if (start == text.npos) return {};
    const auto normalized = line_breaks(text.substr(start, text.find_last_not_of(space) - start + 1));
    const auto count = visible_length(normalized);
    auto shown = normalized.substr(0, count);
    if (count < normalized.size()) shown += L"…";
    const bool code = looks_like_code(shown);
    const auto lines = std::count(normalized.begin(), normalized.end(), L'\n') + 1;
    const auto wic = imaging_factory();
    Graphics graphics;
    if (!wic || !graphics.open()) return {};
    ComPtr<IDWriteTextFormat> style;
    const float size = code ? 13.0f : 14.0f;
    if (FAILED(graphics.type->CreateTextFormat(code ? L"Consolas" : L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", &style))) return {};
    style->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    style->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, size + (code ? 4 : 5), size);
    const auto make_layout = [&](float width) {
        ComPtr<IDWriteTextLayout> layout;
        graphics.type->CreateTextLayout(shown.c_str(), static_cast<UINT32>(shown.size()), style.Get(), width,
                                        static_cast<float>(max_body), &layout);
        return layout;
    };
    DWRITE_TEXT_METRICS metrics{};
    const auto natural = make_layout(static_cast<float>(max_width - 2 * pad));
    if (!natural || FAILED(natural->GetMetrics(&metrics))) return {};
    const auto width = std::clamp(static_cast<int>(std::ceil(metrics.widthIncludingTrailingWhitespace)) + 2 * pad + 8, 240, max_width);
    style->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    const auto body = make_layout(static_cast<float>(width - 2 * pad));
    if (!body || FAILED(body->GetMetrics(&metrics))) return {};
    const int body_height = std::clamp(static_cast<int>(std::ceil(metrics.height)), 26, max_body);
    const int height = top + body_height + bottom + footer;
    const int pixels_wide = MulDiv(width, dpi, 96);
    const int pixels_high = MulDiv(height, dpi, 96);
    if (pixels_wide < 1 || pixels_high < 1 || static_cast<uint64_t>(pixels_wide) * pixels_high > max_display_pixels) return {};
    ComPtr<IWICBitmap> surface;
    if (FAILED(wic->CreateBitmap(pixels_wide, pixels_high, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &surface))) return {};
    ComPtr<ID2D1RenderTarget> target;
    const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), static_cast<float>(dpi), static_cast<float>(dpi));
    if (FAILED(graphics.d2d->CreateWicBitmapRenderTarget(surface.Get(), properties, &target))) return {};
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    target->BeginDraw();
    target->Clear(color(0xff1c1f25u));
    Painter painter(*target.Get(), graphics);
    painter.round({pad, 6, width - pad, 9}, 1.5f, color(0xff4f90ffu));
    painter.border({0, 0, width, height}, color(0x28ffffffu), 1.0f);
    const Rect text_area{pad, top, width - pad, top + body_height};
    target->PushAxisAlignedClip(box(text_area), D2D1_ANTIALIAS_MODE_ALIASED);
    const auto ink = painter.brush(color(0xffeff2f7u));
    if (ink) target->DrawTextLayout(vector({pad, top}), body.Get(), ink, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    target->PopAxisAlignedClip();
    const int divider = height - footer;
    painter.fill({pad, divider, width - pad, divider + 1}, color(0x21ffffffu));
    std::wstring meta = chinese ? (code ? L"代码便签" : L"文本便签") : (code ? L"Code note" : L"Text note");
    if (count < normalized.size() || metrics.height > max_body) {
        meta += chinese ? L" · 共 " : L" · ";
        meta += std::to_wstring(lines);
        meta += chinese ? L" 行（预览）" : L" lines (excerpt)";
    }
    painter.text({pad, divider + 6}, meta, 10.5f, color(0xffaab3c1u));
    if (!ink || FAILED(target->EndDraw())) return {};
    Image card(pixels_wide, pixels_high);
    if (FAILED(surface->CopyPixels(nullptr, static_cast<UINT>(pixels_wide * 4), static_cast<UINT>(card.pixels().size_bytes()),
                                   reinterpret_cast<BYTE*>(card.pixels().data())))) return {};
    return card;
}

} // namespace wsnip::win
