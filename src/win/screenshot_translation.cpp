#include "win/screenshot_translation.hpp"
#include "win/translation_direction.hpp"

#include <cmath>

namespace wsnip::win {
namespace {
int channel(uint32_t pixel, int shift) { return static_cast<int>((pixel >> shift) & 0xff); }

bool same_color(uint32_t left, uint32_t right, int tolerance) {
    return std::abs(channel(left, 0) - channel(right, 0)) <= tolerance &&
           std::abs(channel(left, 8) - channel(right, 8)) <= tolerance &&
           std::abs(channel(left, 16) - channel(right, 16)) <= tolerance;
}

uint32_t sample_background(const Image& image, Rect outer) {
    std::array<uint32_t, 48> samples{};
    for (int i = 0; i < 12; ++i) {
        const int x = outer.left + i * (outer.width() - 1) / 11;
        const int y = outer.top + i * (outer.height() - 1) / 11;
        samples[i] = image.row(outer.top)[x];
        samples[12 + i] = image.row(outer.bottom - 1)[x];
        samples[24 + i] = image.row(y)[outer.left];
        samples[36 + i] = image.row(y)[outer.right - 1];
    }
    // Choose the prevailing perimeter color. Glyphs may touch one of the edges.
    uint32_t sampled = samples.front();
    int best = 0;
    for (const auto pixel : samples) {
        const auto votes = static_cast<int>(std::ranges::count_if(samples, [&](auto other) { return same_color(pixel, other, 12); }));
        if (votes > best) { sampled = pixel; best = votes; }
    }
    return sampled | 0xff000000u;
}

bool flat_background(const Image& image, Rect strip, uint32_t background) {
    for (int y = strip.top; y < strip.bottom; ++y) {
        for (int x = strip.left; x < strip.right; ++x) {
            if (!same_color(image.row(y)[x], background, 15)) return false;
        }
    }
    return true;
}

bool occupied(Rect area, size_t index, std::span<const ScreenshotTextBlock> blocks, std::span<const Rect> drawn) {
    for (size_t i = 0; i < blocks.size(); ++i) if (i != index && !intersect(area, blocks[i].bounds).empty()) return true;
    return std::ranges::any_of(drawn, [&](Rect patch) { return !intersect(area, patch).empty(); });
}

ComPtr<IDWriteTextLayout> fit_text(const Graphics& graphics, std::wstring_view text, Rect box, int padding, float font, bool allow_clip = false) {
    const int width = box.width() - 2 * padding;
    const int height = box.height() - 2 * padding;
    if (width <= 0 || height <= 0) return {};
    auto layout = graphics.layout(text, font, false, static_cast<float>(width), static_cast<float>(height));
    if (!layout || FAILED(layout->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP))) return {};
    if (allow_clip) {
        DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        ComPtr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(graphics.dwrite->CreateEllipsisTrimmingSign(layout.Get(), &ellipsis)))
            layout->SetTrimming(&trimming, ellipsis.Get());
        return layout;
    }
    DWRITE_TEXT_METRICS metrics{};
    if (FAILED(layout->GetMetrics(&metrics)) || metrics.height > height + 0.1f || metrics.width > width + 0.1f) return {};
    return layout;
}

Image rasterize_patch(const Graphics& graphics, IWICImagingFactory& wic, Rect box, int padding, uint32_t background,
                      IDWriteTextLayout& text) {
    if (box.width() > 4096 || box.height() > 4096) return {};
    ComPtr<IWICBitmap> canvas;
    if (FAILED(wic.CreateBitmap(box.width(), box.height(), GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &canvas))) return {};
    ComPtr<ID2D1RenderTarget> target;
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    if (FAILED(graphics.d2d->CreateWicBitmapRenderTarget(canvas.Get(), props, &target))) return {};
    const auto linear = [&](int shift) {
        const auto value = channel(background, shift) / 255.0;
        return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
    };
    const auto luminance = 0.2126 * linear(16) + 0.7152 * linear(8) + 0.0722 * linear(0);
    const auto ink = luminance < 0.179 ? 0xffffffffu : 0xff000000u;
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    Painter pen(*target.Get(), graphics);
    target->BeginDraw();
    target->Clear(color(background));
    const auto offset = D2D1::Point2F(static_cast<float>(padding), static_cast<float>(padding));
    target->DrawTextLayout(offset, &text, pen.brush(color(ink)), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    if (FAILED(target->EndDraw())) return {};
    Image patch(box.width(), box.height());
    const auto stride = static_cast<UINT>(box.width() * sizeof(uint32_t));
    const auto bytes = stride * static_cast<UINT>(box.height());
    if (FAILED(canvas->CopyPixels(nullptr, stride, bytes, reinterpret_cast<BYTE*>(patch.pixels().data())))) return {};
    return patch;
}

// Preview and final output use the same placement rules and reserve the source
// rectangles of every block, including the ones that have not arrived yet.
struct PatchRenderer {
    bool open() {
        wic = imaging_factory();
        if (wic && graphics.open()) return true;
        wic.Reset();
        return false;
    }

    TranslationPatch render(const Image& image, std::span<const ScreenshotTextBlock> blocks, size_t i,
                            std::wstring_view text, std::stop_token stop) {
        if (stop.stop_requested()) return {};
        const auto& block = blocks[i];
        const int pad = std::clamp(block.line_height / 8, 2, 6);
        auto area = intersect(block.bounds.inflated(pad + 1), image.bounds());
        if (occupied(area, i, blocks, drawn)) area = intersect(block.bounds, image.bounds());
        if (area.empty() || occupied(area, i, blocks, drawn)) return {};
        const auto background = sample_background(image, area);
        const float preferred = std::clamp(block.line_height * 0.91f, 8.0f, 64.0f);
        auto layout = fit_text(graphics, text, area, pad, preferred);
        if (!layout) {
            // Grow in all 4 directions (Right -> Down -> Left -> Up) into matching background pixels.
            const int max_right = std::min(image.width(), area.right + std::max(24, 8 * block.line_height));
            const int max_bottom = std::min(image.height(), area.bottom + std::max(16, 4 * block.line_height));
            const int min_left = std::max(0, area.left - std::max(24, 4 * block.line_height));
            const int min_top = std::max(0, area.top - std::max(16, 3 * block.line_height));
            while (area.right < max_right) {
                const int next = std::min(max_right, area.right + 4);
                const Rect strip{area.right, area.top, next, area.bottom};
                if (occupied(strip, i, blocks, drawn) || !flat_background(image, strip, background)) break;
                area.right = next;
            }
            layout = fit_text(graphics, text, area, pad, preferred);
            while (!layout && area.bottom < max_bottom) {
                if (stop.stop_requested()) return {};
                const int next = std::min(max_bottom, area.bottom + 4);
                const Rect strip{area.left, area.bottom, area.right, next};
                if (occupied(strip, i, blocks, drawn) || !flat_background(image, strip, background)) break;
                area.bottom = next;
                layout = fit_text(graphics, text, area, pad, preferred);
            }
            while (!layout && area.left > min_left) {
                if (stop.stop_requested()) return {};
                const int next = std::max(min_left, area.left - 4);
                const Rect strip{next, area.top, area.left, area.bottom};
                if (occupied(strip, i, blocks, drawn) || !flat_background(image, strip, background)) break;
                area.left = next;
                layout = fit_text(graphics, text, area, pad, preferred);
            }
            while (!layout && area.top > min_top) {
                if (stop.stop_requested()) return {};
                const int next = std::max(min_top, area.top - 4);
                const Rect strip{area.left, next, area.right, area.top};
                if (occupied(strip, i, blocks, drawn) || !flat_background(image, strip, background)) break;
                area.top = next;
                layout = fit_text(graphics, text, area, pad, preferred);
            }
        }
        for (float font = preferred - 1.f; !layout && font >= 5.5f; font -= (font > 8.f ? 1.f : 0.5f)) {
            layout = fit_text(graphics, text, area, pad, font);
        }
        // Never silently drop a translated block: clip gracefully with ellipsis at minimum font size.
        if (!layout) layout = fit_text(graphics, text, area, std::min(pad, 2), 5.5f, true);
        if (!layout) return {};
        auto pixels = rasterize_patch(graphics, *wic.Get(), area, pad, background, *layout.Get());
        if (pixels.empty()) return {};
        drawn.push_back(area);
        return {area, std::move(pixels)};
    }

    Graphics graphics;
    ComPtr<IWICImagingFactory> wic;
    std::vector<Rect> drawn;
};
} // namespace

std::vector<ScreenshotTextBlock> screenshot_text_blocks(std::span<const OcrLine> lines, Rect image_bounds) {
    std::vector<ScreenshotTextBlock> blocks;
    Rect previous;
    for (const auto& line : lines) {
        const auto bounds = intersect(line.bounds, image_bounds);
        if (bounds.empty() || line.text.find_first_not_of(L" \t\r\n") == line.text.npos) continue;
        if (!blocks.empty()) {
            auto& last = blocks.back();
            if (ocr_paragraph_continues(previous, bounds)) {
                last.bounds = unite(last.bounds, bounds);
                last.line_height = std::min(last.line_height, bounds.height());
                last.text += ocr_soft_line_separator(last.text.back(), line.text.front());
                last.text += line.text;
                previous = bounds;
                continue;
            }
        }
        previous = bounds;
        blocks.push_back({bounds, bounds.height(), line.text});
    }
    return blocks;
}

std::vector<TranslationPatch> render_translation_patches(const Image& image, std::span<const ScreenshotTextBlock> blocks,
    std::span<const std::wstring> translations, std::stop_token stop) {
    if (image.empty() || blocks.size() != translations.size() || stop.stop_requested()) return {};
    PatchRenderer renderer;
    if (!renderer.open()) return {};
    std::vector<TranslationPatch> patches;
    for (size_t i = 0; i < blocks.size(); ++i) {
        if (stop.stop_requested()) return {};
        auto patch = renderer.render(image, blocks, i, translations[i], stop);
        if (!patch.pixels.empty()) patches.push_back(std::move(patch));
    }
    if (stop.stop_requested()) return {};
    return patches;
}

void apply_translation_patches(Image& image, std::span<const TranslationPatch> patches) {
    for (const auto& patch : patches) {
        const auto bounds = intersect(image.bounds(), patch.bounds);
        if (bounds.empty() || patch.pixels.width() != patch.bounds.width() || patch.pixels.height() != patch.bounds.height()) continue;
        for (int y = bounds.top; y < bounds.bottom; ++y)
            std::copy_n(patch.pixels.row(y - patch.bounds.top) + bounds.left - patch.bounds.left,
                        bounds.width(), image.row(y) + bounds.left);
    }
}

ScreenshotTranslation translate_screenshot(const Image& image, const NamedTranslationProfile& service,
    const NamedTranslationProfile* backup, std::wstring_view ocr_language, int target_choice, std::stop_token stop,
    const ScreenshotTranslationUpdate& update, std::wstring_view style) {
    ScreenshotTranslation output;
    if (target_choice < 0 || target_choice > automatic_translation_target) return output;
    auto recognition = recognize_text(image, stop, ocr_language);
    output.ocr = recognition.status;
    if (recognition.status != OcrStatus::Complete) return output;
    const auto blocks = screenshot_text_blocks(recognition.lines, image.bounds());
    output.block_count = blocks.size();
    if (blocks.empty()) return output;
    std::vector<std::wstring> sources;
    sources.reserve(blocks.size());
    for (const auto& block : blocks) sources.push_back(block.text);
    const auto language = target_choice == automatic_translation_target ? automatic_block_translation_target(sources) : target_choice;
    const auto target = translation_languages[language].en;
    const auto initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    struct Apartment {
        HRESULT result;
        ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
    } apartment{initialized};
    BlockTranslation translations;
    const auto routed = translate_with_backup(service, backup, stop, [&](const auto& profile) {
        std::optional<PatchRenderer> renderer;
        std::vector<std::wstring> pending;
        size_t next{};
        BlockTranslationUpdate on_block;
        if (update && SUCCEEDED(initialized) && translation_uses_model(profile.protocol)) {
            pending.resize(blocks.size());
            on_block = [&](size_t index, std::wstring_view text) {
                pending[index] = text;
                if (next == pending.size() || pending[next].empty() || stop.stop_requested()) return;
                if (!renderer) {
                    renderer.emplace();
                    renderer->open();
                }
                if (!renderer->wic) return;
                ScreenshotTranslationProgress progress{0, blocks.size(), {}};
                while (next < blocks.size() && !pending[next].empty() && !stop.stop_requested()) {
                    auto patch = renderer->render(image, blocks, next, pending[next], stop);
                    if (!patch.pixels.empty()) progress.patches.push_back(std::move(patch));
                    ++next;
                }
                progress.completed = next;
                if (!stop.stop_requested()) update(std::move(progress));
            };
        }
        translations = translate_blocks(profile, sources, translation_request_target(profile.protocol, target, style), stop, on_block);
        return translations.result;
    }, [&] { if (update) update({0, blocks.size(), {}, true}); });
    output.service = routed.result;
    if (routed.result.status != TranslateStatus::Complete || stop.stop_requested()) return output;
    output.used_backup = routed.used_backup;
    // Review reuses the original line geometry even when several lines share one translation patch.
    for (auto& line : recognition.lines) line.words = std::vector<OcrWord>{};
    output.source = std::move(recognition);
    for (const auto& text : translations.blocks) {
        if (!output.text.empty()) output.text += L"\r\n\r\n";
        output.text += text;
    }
    if (SUCCEEDED(initialized)) output.patches = render_translation_patches(image, blocks, translations.blocks, stop);
    return output;
}

} // namespace wsnip::win
