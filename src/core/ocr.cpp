#include "core/ocr.hpp"

#include <cmath>

namespace wsnip {

std::vector<OcrTile> plan_ocr_tiles(Point image, int engine_limit) {
    constexpr int border = 12;
    if (image.x <= 0 || image.y <= 0 || engine_limit < 256 + 2 * border) return {};
    const int limit = std::min(engine_limit, 4096) - 2 * border;
    // Keep entire rows together. Only the long axis needs overlapping tiles.
    const bool vertical = image.x <= limit || image.x <= 3LL * image.y;
    const int across = vertical ? image.x : image.y;
    const int along = vertical ? image.y : image.x;
    const double enlarged = std::max(image.x, image.y) <= 1100 && std::min(image.x, image.y) < 320 ? 2.0 : 1.0;
    const double scale = std::min(enlarged, static_cast<double>(limit) / across);
    const int overlap = std::max(16, static_cast<int>(std::ceil(64 / scale)));
    const int tile_span = static_cast<int>(std::min(static_cast<double>(along), std::floor(limit / scale)));
    const int owned_span = std::max(1, tile_span - 2 * overlap);
    const auto make_rect = [&](int from, int to) {
        return vertical ? Rect{0, from, image.x, to} : Rect{from, 0, to, image.y};
    };
    const auto raster = [&](Rect sample) {
        return Point{std::clamp(static_cast<int>(std::lround(sample.width() * scale)), 1, limit),
                     std::clamp(static_cast<int>(std::lround(sample.height() * scale)), 1, limit)};
    };
    if (along <= std::floor(limit / scale)) {
        const auto full = make_rect(0, along);
        return {{full, full, raster(full), border}};
    }
    if ((static_cast<int64_t>(along) + owned_span - 1) / owned_span > 96) return {};
    std::vector<OcrTile> tiles;
    for (int offset = 0; offset < along;) {
        const auto end = offset + std::min(owned_span, along - offset);
        const auto sample = make_rect(std::max(0, offset - overlap), end + std::min(overlap, along - end));
        tiles.push_back({sample, make_rect(offset, end), raster(sample), border});
        offset = end;
    }
    return tiles;
}

Rect ocr_ink_bounds(OcrPixels image, Rect box) {
    box = intersect(box, image.bounds());
    if (!image.data || box.empty()) return {};
    const auto luma = [&](int x, int y) {
        const auto pixel = image.row(y)[x];
        return static_cast<int>((77 * ((pixel >> 16) & 255u) + 150 * ((pixel >> 8) & 255u) + 29 * (pixel & 255u)) >> 8);
    };
    const auto center = handle_point(box, Handle::None);
    const int right = box.right - 1, bottom = box.bottom - 1;
    std::array background{luma(box.left, box.top), luma(right, box.top), luma(box.left, bottom), luma(right, bottom),
        luma(center.x, box.top), luma(center.x, bottom), luma(box.left, center.y), luma(right, center.y)};
    std::ranges::sort(background);
    const int base = background[background.size() / 2];
    const int y_step = std::max(1, box.height() / 64), x_step = std::max(1, box.width() / 128);
    int hits = 0;
    Rect ink;
    for (int y = box.top + 1; y < bottom; y += y_step) {
        for (int x = box.left + 1; x < right; x += x_step) {
            if (std::abs(luma(x, y) - base) <= 48) continue;
            ink = unite(ink, {x, y, x + x_step, y + y_step});
            ++hits;
        }
    }
    if (hits < 5 || ink.height() <= y_step) return {};
    return intersect(ink.inflated(std::max(4, ink.height() / 3)), box);
}

Rect ocr_preview_region(Point image, Point viewport, Point center) {
    if (image.x <= 0 || image.y <= 0 || viewport.x <= 0 || viewport.y <= 0) return {};
    const auto visible = [](int length, int cross, int view_length, int view_cross) {
        const auto fitted_cross = std::min<int64_t>(view_cross, 2LL * cross);
        return static_cast<int>(std::clamp(view_length * static_cast<int64_t>(cross) / fitted_cross, int64_t{1}, int64_t{length}));
    };
    if (image.y >= 3LL * image.x) {
        const int height = visible(image.y, image.x, viewport.y, viewport.x);
        const int top = std::clamp(center.y - height / 2, 0, image.y - height);
        return {0, top, image.x, top + height};
    }
    if (image.x >= 3LL * image.y) {
        const int width = visible(image.x, image.y, viewport.x, viewport.y);
        const int left = std::clamp(center.x - width / 2, 0, image.x - width);
        return {left, 0, left + width, image.y};
    }
    return {0, 0, image.x, image.y};
}

Rect ocr_word_bounds(const OcrTile& tile, float x, float y, float width, float height) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(width) || !std::isfinite(height) || width <= 0 || height <= 0)
        return {};
    const auto at = [&](double value, int span, int raster) {
        return std::clamp(value - tile.border, 0.0, static_cast<double>(raster)) * span / raster;
    };
    const auto fx = [&](double v) { return at(v, tile.sample.width(), tile.raster.x); };
    const auto fy = [&](double v) { return at(v, tile.sample.height(), tile.raster.y); };
    return {tile.sample.left + static_cast<int>(std::floor(fx(x))), tile.sample.top + static_cast<int>(std::floor(fy(y))),
            tile.sample.left + static_cast<int>(std::ceil(fx(static_cast<double>(x) + width))),
            tile.sample.top + static_cast<int>(std::ceil(fy(static_cast<double>(y) + height)))};
}

bool ocr_paragraph_continues(Rect previous, Rect next) {
    if (previous.empty() || next.empty()) return false;
    const int height = std::max(previous.height(), next.height());
    const int gap = next.top - previous.bottom;
    const int overlap = std::min(previous.right, next.right) - std::max(previous.left, next.left);
    return gap >= -1 && gap <= height * 3 / 4 && std::abs(previous.left - next.left) <= std::max(5, height / 2) &&
        std::min(previous.height(), next.height()) * 3 >= height * 2 &&
        overlap >= std::min(previous.width(), next.width()) * 3 / 4;
}

namespace {
bool is_cjk_glyph(wchar_t ch) {
    return (ch >= 0x2e80 && ch <= 0x30ff) || // CJK radicals, symbols, punctuation, Hiragana, Katakana
           (ch >= 0x3100 && ch <= 0x312f) || // Bopomofo
           (ch >= 0x3400 && ch <= 0x9fff) || // CJK Unified Ideographs & Extension A
           (ch >= 0xf900 && ch <= 0xfaff) || // CJK Compatibility Ideographs
           (ch >= 0xff01 && ch <= 0xff60) || // Fullwidth ASCII/punctuation
           ch == 0x00b7 || ch == 0x2014 || ch == 0x2018 || ch == 0x2019 ||
           ch == 0x201c || ch == 0x201d || ch == 0x2026;
}
} // namespace

std::wstring normalize_ocr_line_text(std::wstring_view text) {
    std::wstring result;
    result.reserve(text.size());
    size_t i = 0;
    while (i < text.size()) {
        const wchar_t ch = text[i];
        if (ch == L' ' || ch == 0x00a0) {
            size_t next = i + 1;
            while (next < text.size() && (text[next] == L' ' || text[next] == 0x00a0)) ++next;
            if (!result.empty() && next < text.size() && is_cjk_glyph(result.back()) && is_cjk_glyph(text[next])) {
                i = next;
                continue;
            }
        }
        result.push_back(ch);
        ++i;
    }
    return result;
}

std::wstring_view ocr_soft_line_separator(wchar_t previous, wchar_t next) {
    return is_cjk_glyph(previous) && is_cjk_glyph(next) ? L"" : L" ";
}

std::wstring join_ocr_lines(std::span<const OcrLine> lines, OcrTextFlow flow, std::vector<size_t>* line_offsets) {
    std::wstring text;
    Rect previous;
    if (line_offsets) {
        line_offsets->clear();
        line_offsets->reserve(lines.size());
    }
    for (const auto& line : lines) {
        if (!line.text.empty() && !text.empty()) {
            if (flow == OcrTextFlow::Lines) text += L"\r\n";
            else if (ocr_paragraph_continues(previous, line.bounds)) text += ocr_soft_line_separator(text.back(), line.text.front());
            else text += L"\r\n\r\n";
        }
        if (line_offsets) line_offsets->push_back(text.size());
        if (line.text.empty()) continue;
        text += line.text;
        previous = line.bounds;
    }
    return text;
}

std::wstring merge_ocr_transcript(std::wstring_view transcript) {
    const auto trim = [](std::wstring_view line) {
        const auto start = line.find_first_not_of(L" \t");
        return start == line.npos ? std::wstring_view{} : line.substr(start, line.find_last_not_of(L" \t") - start + 1);
    };
    const auto starts_section = [](std::wstring_view line) {
        const auto digits = line.find_first_not_of(L"0123456789");
        const bool numbered = digits != line.npos && digits > 0 && digits + 1 < line.size() &&
            (line[digits] == L'.' || line[digits] == L')') && line[digits + 1] == L' ';
        return numbered || line.starts_with(L"- ") || line.starts_with(L"* ") || line.starts_with(L"+ ") ||
            line.starts_with(L"• ") || line.starts_with(L"· ") || line.starts_with(L"#");
    };
    std::wstring merged;
    std::vector<std::wstring_view> lines;
    size_t widest = 12;
    while (!transcript.empty()) {
        const auto end = transcript.find_first_of(L"\r\n");
        const auto line = transcript.substr(0, end);
        lines.push_back(line);
        widest = std::max(widest, trim(line).size());
        if (end == transcript.npos) break;
        transcript.remove_prefix(end + (transcript.substr(end).starts_with(L"\r\n") ? 2 : 1));
    }
    std::wstring_view fence;
    size_t previous_width = 0;
    bool blank = false, previous_verbatim = false;
    for (const auto raw : lines) {
        const auto line = trim(raw);
        const bool fence_marker = line.starts_with(L"```") || line.starts_with(L"~~~");
        const bool verbatim = !fence.empty() || fence_marker || raw.starts_with(L"    ") ||
            raw.find(L'\t') != raw.npos || line.starts_with(L"|");
        if (fence_marker) {
            const auto marker = line.substr(0, 3);
            if (fence.empty()) fence = marker;
            else if (fence == marker) fence = {};
        }
        if (line.empty() && fence.empty()) { blank = true; continue; }
        if (!merged.empty()) {
            const bool short_sentence = previous_width * 5 < widest * 4 &&
                std::wstring_view(L"。！？；：.!?;:").find(merged.back()) != std::wstring_view::npos;
            if (blank) merged += L"\r\n\r\n";
            else if (verbatim || previous_verbatim) merged += L"\r\n";
            else if (starts_section(line) || short_sentence) merged += L"\r\n\r\n";
            else if (merged.ends_with(L"-") && !merged.ends_with(L"--") && line.front() >= L'a' && line.front() <= L'z')
                merged.pop_back();
            else merged += ocr_soft_line_separator(merged.back(), line.front());
        }
        merged += verbatim ? raw : line;
        previous_width = line.size();
        blank = false;
        previous_verbatim = verbatim;
    }
    return merged;
}

OcrSourceCounts ocr_source_counts(std::wstring_view draft) {
    // The editor counts the text as entered, including spaces. Automatic
    // review thresholds below intentionally ignore whitespace.
    OcrSourceCounts counts;
    bool in_line = false;
    for (size_t i = 0; i < draft.size(); ++i) {
        const auto c = draft[i];
        const bool newline = (c >= L'\n' && c <= L'\r') || c == 0x85 || c == 0x2028 || c == 0x2029;
        if (!newline && !in_line) ++counts.lines;
        in_line = !newline;
        ++counts.characters;
        if (i + 1 == draft.size()) continue;
        const auto next = draft[i + 1];
        if ((c == L'\r' && next == L'\n') ||
            (c >= 0xd800 && c <= 0xdbff && next >= 0xdc00 && next <= 0xdfff)) ++i;
    }
    return counts;
}

OcrReviewDecision review_ocr(OcrPresentation presentation, Point image, int image_dpi, Point monitor, int monitor_dpi,
                             bool scrolling_capture, bool alternate, const OcrAutoReview& policy) {
    const bool automatic = presentation == OcrPresentation::Automatic;
    bool review = presentation == OcrPresentation::Review;
    if (automatic && policy.open_on_large_region) {
        const auto source_dpi = std::max(1, image_dpi);
        const auto target_dpi = std::max(1, monitor_dpi);
        const auto area = static_cast<double>(image.x) * image.y;
        const auto monitor_area = static_cast<double>(monitor.x) * monitor.y;
        const bool tall = static_cast<int64_t>(image.y) * 96 > 400LL * source_dpi;
        // Compare DIP areas. The image can come from a differently scaled display.
        const bool large_area = monitor_area > 0 && 3 * area * target_dpi * target_dpi > monitor_area * source_dpi * source_dpi;
        review = scrolling_capture || tall || large_area;
    }
    review = review != alternate;
    const bool result_checks = policy.max_silent_lines > 0 || policy.max_silent_characters > 0 || policy.open_on_table;
    return {review, automatic && !alternate && !review && result_checks};
}

namespace {
bool ocr_whitespace(wchar_t ch) {
    return (ch >= L'\t' && ch <= L'\r') || ch == L' ' || ch == 0x85 || ch == 0xa0 || ch == 0x1680 ||
        (ch >= 0x2000 && ch <= 0x200a) || ch == 0x2028 || ch == 0x2029 || ch == 0x202f || ch == 0x205f || ch == 0x3000;
}

struct OcrReviewCount {
    const OcrAutoReview& policy;
    int lines{};
    int characters{};

    bool exceeds_limit(std::wstring_view text) {
        bool nonempty = false;
        for (size_t i = 0; i < text.size(); ++i) {
            const auto ch = text[i];
            if (ocr_whitespace(ch)) continue;
            if (!nonempty) {
                nonempty = true;
                if (policy.max_silent_lines > 0 && ++lines > policy.max_silent_lines) return true;
                if (policy.max_silent_characters <= 0) break;
            }
            if (ch >= 0xd800 && ch <= 0xdbff && i + 1 < text.size() && text[i + 1] >= 0xdc00 && text[i + 1] <= 0xdfff) ++i;
            if (++characters > policy.max_silent_characters) return true;
        }
        return false;
    }
};
} // namespace

bool ocr_result_needs_review(std::span<const OcrLine> lines, bool has_table, const OcrAutoReview& policy) {
    if (has_table && policy.open_on_table) return true;
    if (policy.max_silent_lines <= 0 && policy.max_silent_characters <= 0) return false;
    OcrReviewCount count{policy};
    for (const auto& line : lines) if (count.exceeds_limit(line.text)) return true;
    return false;
}

bool ocr_transcript_needs_review(std::wstring_view text, const OcrAutoReview& policy) {
    if (policy.max_silent_lines <= 0 && policy.max_silent_characters <= 0) return false;
    OcrReviewCount count{policy};
    while (!text.empty()) {
        const auto end = text.find_first_of(L"\r\n\v\f\u0085\u2028\u2029");
        if (count.exceeds_limit(text.substr(0, end))) return true;
        if (end == text.npos) break;
        text.remove_prefix(end + 1);
    }
    return false;
}

} // namespace wsnip
