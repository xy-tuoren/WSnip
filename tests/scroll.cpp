#include "core/scroll_stitcher.hpp"
#include "win/annotation_viewport.hpp"
#include "win/long_shot_layout.hpp"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace wsnip;

void require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

void fill(Image& image, Rect area, uint32_t value) {
    area = intersect(area, image.bounds());
    for (int y = area.top; y < area.bottom; ++y)
        std::fill(image.row(y) + area.left, image.row(y) + area.right, value);
}

void line(Image& image, Point start, int count, unsigned seed, uint32_t ink) {
    uint32_t random = seed * 2654435761u + 12345u;
    for (int letter = 0; letter < count; ++letter) {
        random = random * 1103515245u + 12345u;
        const int x = start.x + letter * 9;
        const int stem = x + static_cast<int>((random >> 28) % 6);
        const int cross = start.y + static_cast<int>((random >> 20) & 7);
        fill(image, {stem, start.y, stem + 2, start.y + 10}, ink);
        fill(image, {x, cross, x + 7, cross + 2}, ink);
    }
}

Image banner(int width, int height, uint32_t background, uint32_t ink, unsigned seed) {
    Image image(width, height, background);
    line(image, {14, 8}, 14, seed, ink);
    return image;
}

struct Page {
    Image pixels;
    int height;
    Image header;
    Image footer;

    int content_height() const { return height - header.height() - footer.height(); }
    int end() const { return pixels.height() - content_height(); }

    Image expected(int first, int last) const {
        const int width = pixels.width();
        const int count = last - first + content_height();
        Image result(width, count + header.height() + footer.height());
        for (int y = 0; y < header.height(); ++y) std::copy_n(header.row(y), width, result.row(y));
        for (int y = 0; y < count; ++y) std::copy_n(pixels.row(first + y), width, result.row(y + header.height()));
        for (int y = 0; y < footer.height(); ++y) std::copy_n(footer.row(y), width, result.row(y + header.height() + count));
        return result;
    }

    Image frame(int offset, bool scroller = false) const {
        auto result = expected(offset, offset);
        if (!scroller) return result;
        const int width = pixels.width();
        const int thumb = std::max(24, content_height() * content_height() / pixels.height());
        const int start = header.height() + offset * (content_height() - thumb) / std::max(1, end());
        for (int y = start; y < start + thumb; ++y) {
            for (int x = width - 9; x < width - 3; ++x) {
                auto& pixel = result.row(y)[x];
                uint32_t mixed = 0xff000000;
                for (int shift = 0; shift < 24; shift += 8)
                    mixed |= ((((pixel >> shift) & 255u) * 45 + 110 * 55) / 100) << shift;
                pixel = mixed;
            }
        }
        return result;
    }
};

void glide(std::vector<int>& offsets, int to, std::initializer_list<double> first, double decay) {
    const std::vector<double> speeds(first);
    double position = offsets.back();
    const int sign = to >= position ? 1 : -1;
    size_t swipe = 0;
    while ((to - position) * sign > 0.5) {
        for (double v = speeds[swipe++ % speeds.size()]; v > 1.2 && (to - position) * sign > 0.5; v *= decay) {
            position = sign > 0 ? std::min<double>(to, position + v) : std::max<double>(to, position - v);
            offsets.push_back(static_cast<int>(std::lround(position)));
        }
        offsets.push_back(static_cast<int>(std::lround(position)));
    }
}

void check_image(const Image& actual, const Image& expected, std::string_view name, int allow_edge_rows = 0) {
    if (actual.bounds() != expected.bounds()) {
        throw std::runtime_error(std::string(name) + " size " + std::to_string(actual.width()) + "x" +
            std::to_string(actual.height()) + ", expected " + std::to_string(expected.width()) + "x" +
            std::to_string(expected.height()));
    }
    int edge_rows = 0;
    for (int y = 0; y < actual.height(); ++y) {
        const auto* expected_row = expected.row(y);
        const auto* actual_row = actual.row(y);
        if (const auto x = std::mismatch(actual_row, actual_row + actual.width(), expected_row).first - actual_row;
            x != actual.width()) {
            if (!allow_edge_rows || x < scroll_detail::scrollbar_start(actual.width()))
                throw std::runtime_error(std::string(name) + " mismatch at " + std::to_string(x) + "," + std::to_string(y));
            ++edge_rows;
        }
    }
    require(edge_rows <= allow_edge_rows, std::string(name) + " left " + std::to_string(edge_rows) + " scrollbar rows");
}

void run_track(const Page& page, const std::vector<int>& offsets, std::string_view name, bool scrollbar = false,
               ScrollAxis axis = ScrollAxis::Vertical) {
    ScrollStitcher stitch(axis);
    for (size_t i = 0; i < offsets.size(); ++i) {
        const bool visible = scrollbar && i > 1 && i + 3 < offsets.size();
        auto frame = page.frame(offsets[i], visible);
        if (axis == ScrollAxis::Horizontal) frame = transpose(frame);
        stitch.ingest(std::move(frame));
    }
    const auto [first, last] = std::minmax_element(offsets.begin(), offsets.end());
    auto result = stitch.finish();
    if (axis == ScrollAxis::Horizontal) result = transpose(result);
    check_image(result, page.expected(*first, *last), name, scrollbar ? 4 : 0);
    require(stitch.position() == offsets.back() - offsets.front(), std::string(name) + " final viewport position");
}

void settings_and_reversal() {
    constexpr uint32_t ink = 0xff333333;
    Page page{Image(320, 1460, 0xffededed), 240, banner(320, 30, 0xfff2f2f2, ink, 901),
              banner(320, 24, 0xff29292c, 0xffcccccc, 902)};
    fill(page.header, {0, 28, 320, 30}, 0xffaaaab7);
    for (int group = 0; group < 10; ++group) {
        const int top = group * 144;
        line(page.pixels, {14, top + 8}, 4, 7, 0xff777777);
        fill(page.pixels, {7, top + 8 + group % 5 * 2, 10, top + 10 + group % 5 * 2}, 0xff444444);
        for (int row = 0; row < 4; ++row) {
            const int y = top + 24 + row * 30;
            fill(page.pixels, {4, y, 304, y + 28}, 0xfffcfcfc);
            line(page.pixels, {16, y + 9}, 8, (group + row) % 8, ink);
            fill(page.pixels, {262, y + 8, 288, y + 20}, (group * 3 + row) % 4 ? 0xff33c65a : 0xffcccccc);
        }
    }
    std::vector<int> offsets{507, 507};
    glide(offsets, 0, {63, 81, 57, 71}, 0.78);
    glide(offsets, page.end(), {57, 71, 63, 81}, 0.78);
    glide(offsets, 439, {93, 71}, 0.8);
    run_track(page, offsets, "bidirectional settings with two fixed bars");
    run_track(page, offsets, "horizontal transpose with two fixed edges", false, ScrollAxis::Horizontal);
}

void sparse_and_scrollbar() {
    for (int test = 0; test < 2; ++test) {
        const bool sparse = test == 0;
        Page page{Image(320, 1500, 0xfffafafa), 240, banner(320, 30, 0xffeaeaea, 0xff222222, 901), {}};
        fill(page.header, {0, 28, 320, 30}, 0xffc1c1c1);
        for (int i = 0, y = 14; y < 1450; ++i, y += sparse ? 60 + i * 67 % 90 : 22) {
            const int count = sparse ? 14 + i * 5 % 12 : (i % 4 ? 10 + i * 7 % 22 : 36);
            line(page.pixels, {sparse ? 20 + i * 13 % 50 : 12, y}, count, 700 + i, 0xff191919);
        }
        std::vector<int> offsets{0, 0};
        glide(offsets, page.end(), {51, 64, 58}, 0.8);
        offsets.insert(offsets.end(), 3, offsets.back());
        run_track(page, offsets, sparse ? "sparse page" : "fading scrollbar over text", !sparse);
    }
}

Page terminal() {
    struct Section { int kind, lines, seed; };
    std::vector<Section> sections;
    for (int i = 0; i < 10; ++i) {
        sections.push_back({1, 1 + i % 3, i});
        sections.push_back({0, 2 + i * 7 % 5, 0});
        if (i % 3 == 0) sections.insert(sections.end(), {{2, 1, i}, {0, 3 + i % 4, 0}});
        if (i % 2 == 1) sections.insert(sections.end(), {{3, 1 + i % 3, i}, {4, 2 + i % 4, i}, {0, 2, 0}});
    }
    const std::vector<Section> repeated(sections.begin() + 4, sections.begin() + 18);
    sections.insert(sections.end(), repeated.begin(), repeated.end());
    int height = 40;
    for (const auto& section : sections) height += section.lines * 18;
    Page page{Image(480, height, 0xff282c33), 274, {}, {}};
    int y = 20;
    for (const auto& [kind, count, seed] : sections) {
        for (int row = 0; row < count; ++row, y += 18) {
            if (kind == 1) line(page.pixels, {4, y + 4}, 18 + (seed * 7 + row * 11) % 30, seed * 10 + row, 0xffd9d9d9);
            else if (kind == 2) line(page.pixels, {4, y + 4}, 2, seed, 0xffd9d9d9);
            else if (kind) {
                fill(page.pixels, {0, y, 480, y + 18}, kind == 3 ? 0xffffdadd : 0xffdaedff);
                line(page.pixels, {30, y + 4}, 10 + (seed * 5 + row * 3) % 35, seed * 10 + row + kind, 0xff202020);
            }
        }
    }
    return page;
}

void terminal_repeats() {
    const auto page = terminal();
    std::vector<int> down{0, 0};
    glide(down, page.end(), {103, 133, 82, 118}, 0.9);
    run_track(page, down, "terminal repeat blocks");
    std::vector<int> both{1000, 1000};
    glide(both, 1300, {61, 83}, 0.9);
    glide(both, 200, {97, 131, 88}, 0.86);
    glide(both, page.end(), {115, 71, 91}, 0.88);
    run_track(page, both, "terminal fast reversal across initial frame");
}

void long_shot_layout() {
    for (int dpi : {96, 144, 192}) {
        const Rect monitor{-1920, -130, 0, 930};
        for (auto area : {Rect{-1630, 60, -580, 620}, Rect{-1920, 5, -980, 930}, Rect{-850, -130, 0, 830}}) {
            for (bool sideways : {false, true}) {
                const auto ui = win::layout_long_shot(area, monitor, dpi, sideways);
                require(!ui.controls.empty(), "controls fit a region at each DPI");
                for (auto panel : {ui.controls, ui.preview}) {
                    if (panel.empty()) continue;
                    require(intersect(panel, monitor) == panel && intersect(panel, area).empty(),
                            "panels stay on the active display and never overlap sampled pixels");
                }
                require(intersect(ui.controls, ui.preview).empty(), "controls don't overlap live preview");
                if (!ui.preview.empty()) {
                    require(intersect(ui.thumb, {0, 0, ui.preview.width(), ui.preview.height()}) == ui.thumb,
                            "thumbnail stays inside the preview panel");
                    if (dpi == 96 && area.left == -1630)
                        require(sideways ? ui.preview.top >= area.bottom || ui.preview.bottom <= area.top
                                         : ui.preview.left >= area.right || ui.preview.right <= area.left,
                                "vertical preview is beside the region and horizontal preview is above or below it");
                }
                for (auto button : ui.buttons) {
                    require(!button.empty() && intersect(button, {0, 0, ui.controls.width(), ui.controls.height()}) == button,
                            "every control fits the dock");
                }
            }
        }
        require(win::layout_long_shot(monitor, monitor, dpi, false).controls.empty(), "all-screen selection leaves no room for controls");
    }
}

void annotation_viewport() {
    const Rect stage{20, 30, 420, 330};
    const auto first = win::layout_annotation_viewport(stage, {800, 16000}, true, -40);
    require(first.position == 0 && first.length == 8000 && first.page == 300 && first.visible == stage,
            "vertical annotation fits the width and clips the height");
    require(first.source == Rect{0, 0, 800, 601}, "only the first visible strip and its interpolation margin are uploaded");
    const auto last = win::layout_annotation_viewport(stage, {800, 16000}, true, 9000);
    require(last.position == 7700 && last.source == Rect{0, 15399, 800, 16000},
            "the bottom scroll position includes the last source pixel");
    const auto far = win::layout_annotation_viewport(stage, {100000, 150}, false, 80000);
    require(far.position == 80000 && far.visible == Rect{20, 105, 420, 255} && far.source == Rect{79999, 0, 80401, 150},
            "horizontal scrolling preserves positions beyond 16 bits and keeps small tiles at native size");
    const auto fit = win::layout_annotation_viewport(stage, {120, 150}, true, 500);
    require(fit.position == 0 && fit.visible == Rect{160, 105, 280, 255} && fit.source == Rect{0, 0, 120, 150},
            "images that fit are centered without upscaling");
}

void session_state() {
    Page page{Image(160, 600, 0xfffafafa), 180, {}, {}};
    for (int i = 0; i < 600 / 15; ++i) line(page.pixels, {12 + (i * 7) % 20, 15 * i}, 12, i, 0xff222222);
    ScrollStitcher stitch;
    require(stitch.ingest(page.frame(130)) == ScrollStep::Started, "first frame");
    require(stitch.ingest(page.frame(130)) == ScrollStep::Unchanged, "stationary frame");
    require(stitch.ingest(page.frame(72)) == ScrollStep::Extended, "prepend");
    require(stitch.ingest(page.frame(130)) == ScrollStep::Revisited, "revisit does not append");
    require(stitch.ingest(page.frame(187)) == ScrollStep::Extended, "append");
    const auto preview = stitch.preview(80, 200);
    require(preview.output_size == Point{160, 295} && preview.image.bounds() == Rect{0, 0, 80, 148} &&
            preview.viewport == Rect{0, 58, 80, 148}, "preview viewport reflects position and both extensions");
    const auto bounded = stitch.preview(80, 50);
    require(bounded.image.height() <= 50 && !bounded.viewport.empty(), "preview stays within its display budget");
    require(stitch.undo() && stitch.position() == 0, "undo clamps viewport to the retained region");
    check_image(stitch.finish(), page.expected(72, 130), "undo append");
    require(stitch.undo() && !stitch.can_undo(), "undo prepend");
    check_image(stitch.finish(), page.frame(130), "undo leaves initial frame");
    ScrollStitcher bounded_stitch(ScrollAxis::Vertical, 220, 160 * 205ull);
    require(bounded_stitch.ingest(page.frame(130)) == ScrollStep::Started, "initial view fits the image budget");
    require(bounded_stitch.ingest(page.frame(168)) == ScrollStep::Limit, "output area budget stops append");
    require(!bounded_stitch.can_undo() && bounded_stitch.position() == 0, "limit preserves state");
    check_image(bounded_stitch.finish(), page.frame(130), "limit preserves output");
    require(bounded_stitch.ingest(Image(160, 180, 0xff888888)) == ScrollStep::LostOverlap, "unrelated frame is rejected");
    require(bounded_stitch.ingest(page.frame(130)) == ScrollStep::Revisited, "known frame restores the viewport");
}
} // namespace

int main() {
    int failures = 0;
    for (const auto test : {settings_and_reversal, sparse_and_scrollbar, terminal_repeats, long_shot_layout, annotation_viewport, session_state}) {
        try { test(); }
        catch (const std::exception& error) { ++failures; std::cerr << error.what() << '\n'; }
    }
    if (!failures) std::cout << "WSnip scroll tests passed\n";
    return failures != 0;
}
