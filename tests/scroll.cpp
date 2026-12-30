#include "core/scroll_stitcher.hpp"
#include "scroll_article_fixture.hpp"
#include "scroll_directory_fixture.hpp"
#include "scroll_edge_fixture.hpp"
#include "win/annotation_viewport.hpp"
#include "win/long_shot_layout.hpp"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

void verify_scroll_gutters();
void verify_patterned_window();
void verify_scroll_capture_activity();
void verify_scroll_readback();
void verify_centered_menus();
void verify_window_edge_coverage();
void verify_sticky_directory();
void verify_scroll_navigation();
void verify_foldback_directory();
void verify_bounded_directory();
void verify_expanding_directory();
void verify_scroll_corner();
void verify_scroll_banner();
void verify_scroll_auto_pilot();
void verify_scroll_guidance();
void verify_distant_revisit();
void verify_ambiguous_revisit();
void verify_sparse_fling();
void verify_scroll_motion();
void verify_article_edges();
void verify_header_shadow();
void verify_split_pages();
void verify_multiple_gaps();
void verify_split_boundaries();

namespace {
using namespace wsnip;
using scroll_fixture::article;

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

void embedded_animation() {
    constexpr int width = 320, height = 220;
    const auto page = article(width, 650, 1337), demo = article(width, 480, 7653);
    for (Rect area : {Rect{94, 72, 217, 164}, Rect{89, 48, 200, 180},
                      Rect{86, 8, 236, 211}, Rect{100, 0, 189, height}}) {
        const auto frame = [&](int offset, int phase) {
            auto image = page.crop({0, offset, width, offset + height});
            for (int y = area.top; y < area.bottom; ++y)
                std::copy_n(demo.row(y + phase) + 6, area.width(), image.row(y) + area.left);
            return image;
        };
        for (auto [origin, dy] : {std::pair{0, 65}, std::pair{180, -65}, std::pair{180, 65}}) {
            ScrollStitcher stitch;
            const auto initial = frame(origin, 0);
            stitch.ingest(initial);
            for (int phase : {5, 11, 18, 27, 35}) {
                require(stitch.ingest(frame(origin, phase)) == ScrollStep::Unchanged,
                        "stationary article, playback height " + std::to_string(area.height()) + " phase " + std::to_string(phase));
            }
            require(!stitch.can_undo() && stitch.position() == 0, "playback did not append any strips");
            check_image(stitch.finish(), initial, "a stationary article keeps its first frame");
            const auto incoming = frame(origin + dy, 41);
            require(stitch.ingest(incoming) == ScrollStep::Extended && stitch.position() == dy,
                    "follow the surrounding article when it scrolls during playback");
            Image expected(width, height + std::abs(dy));
            std::copy(incoming.pixels().begin(), incoming.pixels().end(), expected.row(std::max(0, dy)));
            std::copy(initial.pixels().begin(), initial.pixels().end(), expected.row(std::max(0, -dy)));
            check_image(stitch.finish(), expected, "export only the new strip beside a playing animation");
        }
    }
}

void short_selection_context() {
    const Rect client{-800, -200, -160, 400}, region{-700, 58, -380, 142};
    const auto capture = scroll_context_capture(region, client, 96);
    const auto selected = region.offset(-capture.left, -capture.top);
    require(capture == Rect{-700, -161, -380, 361} && selected.height() == 84,
            "a short strip expands within its client on a negative-coordinate monitor");
    require(scroll_context_capture({58, -700, 142, -380}, {-200, -800, 400, -160}, 96, ScrollAxis::Horizontal) ==
            Rect{-161, -700, 361, -380}, "horizontal context grows along X only, including on a monitor above the primary");
    const Rect tall{-700, -150, -380, 270};
    require(scroll_context_capture(tall, client, 96) == tall && scroll_context_capture(tall, client, 144) != tall,
            "context height threshold uses monitor DIP");
    require(scroll_context_capture(region, {-660, -200, -160, 400}, 96) == region &&
            scroll_context_capture(region, client, 0) == region, "mixed windows or unknown DPI use just the selection");
    const Rect browser{7, 0, 1913, 900};
    const Rect near_top{0, 18, 1913, 102}, near_bottom{0, 870, 1913, 954};
    require(scroll_context_capture(near_top, browser, 96) == Rect{0, 0, 1913, 900},
            "an almost aligned selection retains its columns and captures the opposite window edge");
    require(scroll_context_capture({0, 820, 1913, 904}, browser, 96) == Rect{0, 0, 1913, 904},
            "a slightly overflowing selection can still sample the top of the window");
    require(scroll_context_capture(near_bottom, browser, 96) == near_bottom &&
            scroll_context_capture({-18, 18, 1913, 102}, browser, 96) == Rect{-18, 18, 1913, 102},
            "the context band does not grow for a selection crossing more than the allowed margin");
    const Rect scaled_browser{-1176, -1200, 0, 0}, scaled_selection{-1200, -1188, 0, -1062};
    require(scroll_context_capture(scaled_selection, scaled_browser, 144) == Rect{-1200, -1200, 0, 0},
            "the tolerated overhang uses monitor DPI even on a negative-coordinate display");
    const auto page = article(selected.width(), 1950, 978);
    const auto frame = [&](int offset) { return page.crop({0, offset, selected.width(), offset + capture.height()}); };
    const auto expected = [&](int lo, int hi) { return page.crop({0, lo + selected.top, selected.width(), hi + selected.bottom}); };
    for (int sign : {1, -1}) {
        constexpr int origin = 700;
        ScrollStitcher stitch;
        int lo = origin, hi = origin;
        for (int distance : {0, 205, 278, 388, 278, 112, -52, -190}) {
            const int offset = origin + sign * distance;
            const auto step = stitch.ingest_capture(frame(offset), selected);
            require(step != ScrollStep::LostOverlap && step != ScrollStep::Limit && stitch.position() == offset - origin,
                    "short viewport finds verified scroll at " + std::to_string(sign * distance));
            lo = std::min(lo, offset); hi = std::max(hi, offset);
            check_image(stitch.finish(), expected(lo, hi), "export contains only selected rows and verified intervening pixels");
            const auto preview = stitch.preview(selected.width(), 1400);
            require(preview.viewport == Rect{0, offset - lo, selected.width(), offset - lo + 84},
                    "preview locates the selected 84 rows inside the export");
        }
        require(stitch.undo() && stitch.position() == -52 * sign, "one undo removes one fast movement");
        const int tip = origin - 52 * sign;
        check_image(stitch.finish(), expected(std::min(tip, origin + sign * 388), std::max(tip, origin + sign * 388)),
                    "undo restores the verified selection span");
        require(stitch.ingest_capture(frame(tip - 173 * sign), selected) == ScrollStep::Extended,
                "a fast movement after undo uses the restored reference");
        const int final = tip - 173 * sign;
        check_image(stitch.finish(), expected(std::min(final, origin + sign * 388), std::max(final, origin + sign * 388)),
                    "gap introduced after undo has exact pixels");
    }
    ScrollStitcher blocked;
    const auto original = frame(400);
    blocked.ingest_capture(original, selected);
    auto other = frame(605);
    for (int y = selected.top; y < selected.bottom; ++y) std::copy_n(original.row(y), selected.width(), other.row(y));
    require(blocked.ingest_capture(std::move(other), selected) == ScrollStep::Unchanged && !blocked.can_undo(),
            "motion confined to neighboring panes does not append");
    require(blocked.ingest_capture(frame(605), selected) == ScrollStep::Extended && blocked.position() == 205,
            "verify the first long move after the selected rows finish repainting");
    check_image(blocked.finish(), expected(400, 605), "bridge the first long move with the fully composed frames");
    ScrollStitcher altered;
    altered.ingest_capture(original, selected);
    other = frame(605);
    other.row(selected.bottom + 30 - 205)[111] ^= 0xff;
    require(altered.ingest_capture(std::move(other), selected) == ScrollStep::LostOverlap && !altered.can_undo(),
            "a changed pixel inside a gap cannot enter the export");
    check_image(altered.finish(), expected(400, 400), "a rejected gap preserves the selection");
    require(altered.ingest_capture(frame(605), selected) == ScrollStep::Extended, "recover from a rejected gap");
    auto periodic = frame(400);
    constexpr int period = 123;
    for (int y = period; y < periodic.height(); ++y)
        std::copy_n(periodic.row(y % period), selected.width(), periodic.row(y));
    auto repeated = periodic;
    for (int y = 0; y < repeated.height(); ++y)
        std::copy_n(periodic.row((y + 99) % period), selected.width(), repeated.row(y));
    require(!scroll_detail::context_travel({periodic, selected, 0}, repeated),
            "two matching occurrences of an entire list cannot supply a unique long displacement");
    auto ruled = page;
    for (int y = 0; y < ruled.height(); ++y) {
        if (y % 4 == 1) std::fill_n(ruled.row(y), ruled.width(), 0xfffaf9f7u);
        ruled.row(y)[0] = 0xff9295a0u;
    }
    ScrollStitcher table;
    for (int pos : {400, 605}) table.ingest_capture(ruled.crop({0, pos, ruled.width(), pos + capture.height()}), selected);
    check_image(table.finish(), ruled.crop({0, 400 + selected.top, ruled.width(), 605 + selected.bottom}),
                "repeating rules allow a fast move when the intervening printed rows match uniquely");
    ScrollStitcher limited(ScrollAxis::Vertical, 220);
    limited.ingest_capture(original, selected);
    require(limited.ingest_capture(frame(605), selected) == ScrollStep::Limit && !limited.can_undo(),
            "the output budget also applies to verified fast movements");
}

void edge_selection_first_fling() {
    using scroll_fixture::EdgeFlingPage;
    for (const bool near_bottom : {true, false}) {
        const EdgeFlingPage page(near_bottom);
        const Rect bounds{0, 0, page.width, page.height};
        require(scroll_context_capture(page.selection, bounds, 96) == bounds,
                "a selection against the window edge captures the opposite edge");
        for (const int direction : {1, -1}) {
            const int start = direction > 0 ? 0 : page.jump;
            ScrollStitcher stitch;
            require(stitch.ingest_capture(page.frame(start), page.selection) == ScrollStep::Started,
                    "start an edge selection");
            stitch.ingest_capture(page.frame(start + direction * page.jump), page.selection);
            const std::string path = std::string(near_bottom ? "lower" : "upper") +
                                     (direction > 0 ? " edge scrolling down" : " edge scrolling up");
            check_image(stitch.finish(), page.expected(), path);
            require(stitch.position() == direction * page.jump && stitch.undo(), "the first fling is one undoable move");
            check_image(stitch.finish(), page.frame(start).crop(page.selection), "undo an edge selection fling");
        }
        auto occluded = page.frame(page.jump);
        const int shared_gap_row = near_bottom ? page.selection.bottom - page.jump + 1 : 1;
        occluded.row(shared_gap_row)[111] ^= 0xff;
        require(!scroll_detail::context_travel({page.frame(0), page.selection, 0}, occluded, {}, true),
                "a changed pixel in the shared part of the gap invalidates the bridge");
    }
}

void edge_selection_later_fling() {
    constexpr int w = 220, h = 360, rows = 96, first = 28, jump = 116, repeated = 32;
    for (int top : {0, h - rows, (h - rows) / 2}) {
        Image page(w, 660);
        for (int y = 0; y < page.height(); ++y) for (int x = 0; x < w; ++x) {
            const uint32_t shade = ((x / 3 + y * 19) ^ (y * y >> 4)) & 255;
            page.row(y)[x] = 0xff000000u | shade * 0x010101u;
        }
        for (int y = 0; y < repeated; ++y)
            std::copy_n(page.row(first + top + rows - repeated + y), w, page.row(first + jump + top + y));
        const Rect selection{0, top, w, top + rows};
        const auto frame = [&](int offset) { return page.crop({0, offset, w, offset + h}); };
        // A fast first wheel can leave a repeated strip inside the selection
        // while the surrounding pixels cannot confirm its proposed short overlap.
        for (bool down : {false, true}) {
            const int start = down ? first : first + jump;
            const int end = down ? first + jump : first;
            ScrollStitcher stitch;
            const auto first_frame = frame(start);
            require(stitch.ingest_capture(first_frame, selection) == ScrollStep::Started,
                    "start an edge selection before the first wheel");
            auto obstructed = article(w, h, 72419);
            const auto moved = frame(end);
            for (int y = selection.top; y < selection.bottom; ++y)
                std::copy_n(moved.row(y), w, obstructed.row(y));
            require(stitch.ingest_capture(std::move(obstructed), selection) == ScrollStep::LostOverlap &&
                    stitch.position() == 0 && !stitch.can_undo(),
                    "an unverified first long step cannot append repeated rows");
            constexpr int repeated_step = 36;
            auto lookalike = article(w, h, 72420);
            for (int y = 0; y < rows - repeated_step; ++y) {
                const int old_row = top + y + (down ? repeated_step : 0);
                const int new_row = top + y + (down ? 0 : repeated_step);
                std::copy_n(first_frame.row(old_row), w, lookalike.row(new_row));
            }
            require(stitch.ingest_capture(std::move(lookalike), selection) == ScrollStep::LostOverlap &&
                    stitch.position() == 0 && !stitch.can_undo(),
                    "a repeated strip cannot recover lost overlap without matching context");
            check_image(stitch.finish(), first_frame.crop(selection), "keep the original pixels while overlap is unverified");
            require(stitch.ingest_capture(moved, selection) == ScrollStep::Extended && stitch.position() == end - start,
                    "correct context allows the first long step to recover");
            check_image(stitch.finish(), page.crop({0, top + std::min(start, end), w, top + rows + std::max(start, end)}),
                        "first edge fling recovers without the repeated strip");
        }
        for (bool down : {false, true}) for (bool undo_first : {false, true}) {
            const int start = down ? 0 : first * 2 + jump;
            const int aligned = down ? first : first + jump;
            const int end = down ? first + jump : first;
            ScrollStitcher stitch;
            require(stitch.ingest_capture(frame(start), selection) == ScrollStep::Started &&
                    stitch.ingest_capture(frame(aligned), selection) == ScrollStep::Extended,
                    "start with a verified short move at the window edge");
            if (undo_first) {
                require(stitch.undo() && stitch.ingest_capture(frame(aligned), selection) == ScrollStep::Extended,
                        "rebuild context from the actual frames after undo");
            }
            auto obstructed = frame(end);
            obstructed.row(down ? 118 : 234)[17] ^= 1;
            const auto before = page.crop({0, top + std::min(start, aligned), w, top + rows + std::max(start, aligned)});
            const auto obscured = stitch.ingest_capture(std::move(obstructed), selection);
            require(obscured == ScrollStep::LostOverlap && stitch.position() == aligned - start,
                    "reject the repeated in-selection rows when the surrounding body disagrees at " + std::to_string(top) +
                    (down ? " moving down" : " moving up") + (undo_first ? " after undo" : "") +
                    ", position " + std::to_string(stitch.position()));
            check_image(stitch.finish(), before, "an unverified edge fling preserves already captured pixels");
            require(stitch.ingest_capture(frame(end), selection) == ScrollStep::Extended && stitch.position() == end - start,
                    "use the verified motion and bridge the full gap when the context is visible");
            check_image(stitch.finish(), page.crop({0, top + std::min(start, end), w, top + rows + std::max(start, end)}),
                        "complete later edge fling");
            require(stitch.undo(), "the later edge fling is a single undo step");
            check_image(stitch.finish(), before, "undo the later edge fling");
        }
    }
}

void animation_during_page_end_probe() {
    constexpr int width = 320, height = 260, header = 30;
    const Rect selected{0, 30, width, 90};
    const Page page{article(width, 700, 5200), height, banner(width, header, 0xff999999, 0xff222222, 61), {}};
    ScrollStitcher stitch;
    for (int offset = 0; offset < page.end(); offset += 40) stitch.ingest_capture(page.frame(offset), selected);
    stitch.ingest_capture(page.frame(page.end()), selected);
    const auto expected = page.pixels.crop({0, 0, width, page.end() + selected.height()});
    for (int phase = 0; phase < 4; ++phase) {
        const auto mark = stitch.edge_mark(ScrollEdge::End);
        require(mark.has_value(), "the aligned viewport can begin a fresh page-end probe");
        auto animated = page.frame(page.end());
        for (int y = 100; y < 220; ++y)
            for (int x = 20; x < width - 20; ++x)
                animated.row(y)[x] = (x / 12 + y / 10 + phase) % 2 ? 0xff1e1e1e : 0xffdcdcdc;
        require(stitch.ingest_capture(std::move(animated), selected) == ScrollStep::Unchanged,
                "the fixed animation is not movement of the selected crop");
        require(!stitch.confirm_edge(*mark), "a large in-place animation invalidates the page-end probe");
        check_image(stitch.finish(), expected, "an animated stationary page keeps the selection crop");
    }
}

void touchpad_rebound_at_page_ends() {
    constexpr int width = 320, height = 260, top = 30, document = 700;
    const auto toolbar = banner(width, top, 0xff29292c, 0xffcccccc, 71);
    Image page(width, document);
    for (int y = 0; y < document; ++y)
        for (int x = 0; x < width; ++x)
            page.row(y)[x] = 0xff000000u | ((0xbb7c32u + y * 2677u + x * 5531u) & 0xffffffu);
    constexpr int end = document - (height - top);
    constexpr int detail_y = end + 26, detail_x = width - 16;
    constexpr uint32_t margin = 0xff202020;
    std::fill_n(page.row(detail_y) + detail_x - 2, width - detail_x + 2, margin);
    std::fill_n(page.row(detail_y) + detail_x, 3, 0xffe0e0e0);
    for (const auto edge : {ScrollEdge::End, ScrollEdge::Start}) for (const bool whole : {false, true}) {
        const bool reverse = edge == ScrollEdge::Start;
        const Rect selected = whole ? Rect{0, 0, width, height}
            : reverse ? Rect{0, height - 90, width, height - top} : Rect{0, top, width, 90};
        const auto reflect = [reverse](int y, int count) { return reverse ? count - 1 - y : y; };
        const auto frame = [&](int offset) {
            Image pixels(width, height, 0xffdce0e7);
            for (int y = 0; y < top; ++y) std::copy_n(toolbar.row(y), width, pixels.row(reflect(y, height)));
            for (int y = top; y < height && offset + y - top < document; ++y)
                std::copy_n(page.row(offset + y - top), width, pixels.row(reflect(y, height)));
            return pixels;
        };
        const auto warm = [&](ScrollStitcher& stitch, int offset) {
            for (int y = 0; y < offset; y += 40) stitch.ingest_capture(frame(y), selected);
            stitch.ingest_capture(frame(offset), selected);
        };
        const int padding = whole ? top : 0;
        Image expected(width, document + padding);
        for (int y = 0; y < padding; ++y)
            std::copy_n(toolbar.row(y), width, expected.row(reflect(y, expected.height())));
        for (int y = 0; y < document; ++y)
            std::copy_n(page.row(y), width, expected.row(reflect(y + padding, expected.height())));
        using Check = ScrollStitcher::EdgeCheck;
        for (const int initial_retreat : {0, 30}) {
            ScrollStitcher stitch;
            warm(stitch, end);
            if (initial_retreat) {
                stitch.ingest_capture(frame(end - initial_retreat), selected);
                require(!stitch.edge_mark(edge), "automatic confirmation still requires the exact edge");
            }
            require(stitch.begin_edge_push(edge), "begin an aligned outward push at or near the edge");
            if (initial_retreat) stitch.ingest_capture(frame(end), selected);
            for (const int stretch : {8, 20, 32}) {
                auto overshoot = frame(end + stretch);
                // A partly updated frame can briefly erase a real detail at the right edge.
                if (stretch == 8) std::fill_n(overshoot.row(reflect(top + detail_y - end - stretch, height)) + detail_x, 3, margin);
                stitch.ingest_capture(std::move(overshoot), selected);
            }
            require(stitch.check_edge_push() == Check::Waiting, "an extended viewport must return before confirming the edge");
            for (const int stretch : {26, 14, 4, 0}) stitch.ingest_capture(frame(end + stretch), selected);
            // One frame can contain a transient artifact immediately outside the selection.
            // Verify the clean return against the same viewport seen before the rebound.
            if (!whole) {
                auto transient = frame(end);
                const int obstructed_row = reverse ? selected.top - 1 : selected.bottom;
                std::fill_n(transient.row(obstructed_row), width, 0xff000000u);
                stitch.ingest_capture(std::move(transient), selected);
            }
            stitch.ingest_capture(frame(end), selected);
            require(stitch.check_edge_push() == Check::Waiting && stitch.check_edge_push() == Check::Reached,
                    "confirm the edge after two checks at the settled position");
            require(stitch.reached_edge() == edge, "the settled viewport is now the retained edge");
            check_image(stitch.finish(), expected, "touchpad rebound ends exactly at the page boundary");
            check_image(stitch.preview(width, expected.height()).image, expected, "rebound preview uses the trimmed page");
            require(!stitch.begin_edge_push(edge), "a confirmed edge is not reprobed");
            stitch.ingest_capture(frame(end - 40), selected);
            stitch.ingest_capture(frame(end), selected);
            check_image(stitch.finish(), expected, "revisiting the settled edge keeps each row once");
            require(stitch.undo() && stitch.content_length() < end + selected.height(),
                    "undo skips the discarded overshoot strips");
        }
        ScrollStitcher ordinary;
        warm(ordinary, end - 30);
        require(ordinary.begin_edge_push(edge), "begin short forward scroll");
        ordinary.ingest_capture(frame(end), selected);
        require(ordinary.check_edge_push() == Check::Waiting && ordinary.check_edge_push() == Check::Waiting &&
                ordinary.output_size().y == end + selected.height(), "a short forward scroll and pause keep the original crop");
        ScrollStitcher rereading;
        warm(rereading, end);
        const auto original = rereading.finish();
        rereading.ingest_capture(frame(end - 120), selected);
        require(!rereading.begin_edge_push(edge), "reject a push from far inside the capture");
        rereading.ingest_capture(frame(end - 45), selected);
        require(rereading.begin_edge_push(edge), "probe a nearby outward push");
        rereading.ingest_capture(frame(end - 15), selected);
        require(rereading.check_edge_push() == Check::Waiting && rereading.check_edge_push() == Check::Waiting,
                "scrolling within known content does not confirm a new edge");
        check_image(rereading.finish(), original, "a pause while rereading preserves the verified edge");
        ScrollStitcher reversed;
        warm(reversed, end);
        const auto length = reversed.content_length();
        require(reversed.begin_edge_push(edge), "begin an outward gesture from the exact edge");
        reversed.ingest_capture(frame(end + 12), selected);
        reversed.ingest_capture(frame(end - 24), selected);
        require(reversed.check_edge_push() == Check::Stale && !reversed.reached_edge() &&
                reversed.content_length() >= length, "a real reversal never trims pre-gesture content");
    }
}

void fast_scroll_with_fixed_bar_in_selection() {
    constexpr int width = 320, height = 480, bar = 50, step = 72;
    const auto header = article(width, bar, 671);
    const auto footer = article(width, bar, 749);
    for (const bool at_top : {true, false}) {
        const Page page{article(width, 1600, 61), height, at_top ? header : Image{}, at_top ? Image{} : footer};
        const Rect selection = at_top ? Rect{0, 10, width, 150} : Rect{0, height - 150, width, height - 10};
        const int first = at_top ? 0 : step * 6;
        const int last = at_top ? step * 6 : 0;
        const int direction = at_top ? 1 : -1;
        ScrollStitcher stitch;
        require(stitch.ingest_capture(page.frame(first), selection) == ScrollStep::Started,
                "start the selection with part of a fixed bar visible");
        for (int index = 1; index <= 6; ++index) {
            const int displacement = index * direction * step;
            const auto result = stitch.ingest_capture(page.frame(first + displacement), selection);
            require(result == ScrollStep::Extended && stitch.position() == displacement,
                    std::string(at_top ? "Fixed header" : "Fixed footer") + " position " + std::to_string(stitch.position()) +
                    ", expected " + std::to_string(displacement));
        }
        const auto full = page.expected(0, step * 6);
        const auto expected = full.crop({0, selection.top, width, selection.bottom + step * 6});
        check_image(stitch.finish(), expected, "export fixed bar once and retain all selected body rows");
        require(stitch.undo(), "allow undo after contextual scrolling past a fixed bar");
        const int undo_first = at_top ? 0 : step;
        const int undo_last = at_top ? last - step : first;
        const auto shorter = page.expected(undo_first, undo_last);
        check_image(stitch.finish(), shorter.crop({0, selection.top, width, selection.bottom + step * 5}),
                    "undo removes only the last added body rows");
        if (at_top) {
            // The conflicting pixel is invisible to the original selection.
            auto contradicted = page.frame(0);
            contradicted.row(selection.bottom + 12)[width / 2] ^= 0xff;
            ScrollStitcher uncertain;
            uncertain.ingest_capture(std::move(contradicted), selection);
            require(uncertain.ingest_capture(page.frame(step), selection) == ScrollStep::LostOverlap &&
                    !uncertain.can_undo() && uncertain.position() == 0, "conflicting contextual pixels prevent appending a false match");
            check_image(uncertain.finish(), page.frame(0).crop(selection), "declining inconsistent context preserves the original rows");
        }
    }
}

void repeated_rows_beside_fixed_bar() {
    using scroll_fixture::FixedBarRepeatPage;
    for (const int jump : {72, 100, 112}) {
        for (const bool down : {true, false}) {
            const FixedBarRepeatPage page(down, jump);
            const auto selected = page.selection;
            constexpr int first_step = FixedBarRepeatPage::first_step;
            const int direction = down ? 1 : -1;
            const auto detail = std::string(down ? "Header, down by " : "Footer, up by ") + std::to_string(jump);
            ScrollStitcher stitch;
            const auto grab = [&](int distance) { return stitch.ingest_capture(page.frame(page.offset(distance)), selected); };
            require(grab(0) == ScrollStep::Started && grab(first_step) == ScrollStep::Extended &&
                    stitch.position() == direction * first_step, detail + " locks the first placement");
            const auto destination = first_step + jump;
            if (jump == 112) {
                auto obstructed = page.frame(page.offset(destination));
                const int y = down ? selected.bottom + 12 : selected.top - 13;
                obstructed.row(y)[FixedBarRepeatPage::width / 2] ^= 0xff;
                require(stitch.ingest_capture(std::move(obstructed), selected) == ScrollStep::LostOverlap &&
                        stitch.position() == direction * first_step, detail + " waits when the wider image contradicts the match");
                check_image(stitch.finish(), page.expected(first_step), detail + " retains prior pixels while unaligned");
            }
            require(grab(destination) == ScrollStep::Extended && stitch.position() == direction * destination,
                    detail + " chooses the verified displacement, got " + std::to_string(stitch.position()));
            check_image(stitch.finish(), page.expected(destination), detail + " exports gap pixels and one copy of the fixed bar");
            require(stitch.undo() && stitch.position() == first_step * direction, detail + " restores the previous placement");
            check_image(stitch.finish(), page.expected(first_step), detail + " undo output");
            require(grab(destination) == ScrollStep::Extended && grab(first_step) == ScrollStep::Revisited &&
                    stitch.position() == first_step * direction, detail + " crosses the same rows in reverse");
            check_image(stitch.finish(), page.expected(destination), detail + " keeps all rows after reversing");
        }
    }
}

void short_selection_page_ends() {
    constexpr int width = 192, height = 300, top = 28, bottom = 36, document = 840;
    const Rect selected{0, 92, width, 176};
    Page page{Image(width, document), height, banner(width, top, 0xff29292c, 0xffcccccc, 71),
              banner(width, bottom, 0xff556677, 0xffeeeeee, 51)};
    for (int y = 0; y < document; ++y) {
        for (int x = 0; x < width; ++x)
            page.pixels.row(y)[x] = 0xff000000u | ((0xbb7c32u + y * 2677u + x * 5531u) & 0xffffffu);
    }
    const auto move = [&](ScrollStitcher& stitch, int from, int to) {
        const int sign = to < from ? -1 : 1;
        for (int y = from; y != to;) {
            y += sign * std::min(40, std::abs(to - y));
            const auto step = stitch.ingest_capture(page.frame(y), selected);
            require(step == ScrollStep::Extended || step == ScrollStep::Revisited, "page-end fixture remains aligned");
        }
    };
    const auto confirm = [](ScrollStitcher& stitch, ScrollEdge edge) {
        const auto mark = stitch.edge_mark(edge);
        return mark && stitch.confirm_edge(*mark);
    };
    ScrollStitcher stitch;
    stitch.ingest_capture(page.frame(160), selected);
    require(!stitch.edge_mark(ScrollEdge::Start), "an unscrolled selection has no verified context");
    move(stitch, 160, 0);
    check_image(stitch.finish(), page.pixels.crop({0, selected.top - top, width, 160 + selected.bottom - top}),
                "stopping at the top without a wheel confirmation keeps the crop");
    require(!stitch.edge_mark(ScrollEdge::End) && confirm(stitch, ScrollEdge::Start), "confirm only the aligned top");
    auto preview = stitch.preview(width, 1000);
    require(preview.viewport == Rect{0, selected.top - top, width, selected.bottom - top}, "extra rows shift the preview locator");
    check_image(preview.image, page.pixels.crop({0, 0, width, 160 + selected.bottom - top}), "top preview excludes toolbar");

    const int old_end = page.end() - 40;
    move(stitch, 0, old_end);
    const auto stale = stitch.edge_mark(ScrollEdge::End);
    require(stale.has_value(), "a loaded page end has a mark");
    move(stitch, old_end, old_end - 40);
    move(stitch, old_end - 40, old_end);
    require(!stitch.confirm_edge(*stale) && confirm(stitch, ScrollEdge::End), "leaving an edge invalidates the pending wheel");
    check_image(stitch.finish(), page.pixels.crop({0, 0, width, document - 40}), "the bottom fill excludes the chat composer");
    move(stitch, old_end, page.end());
    require(!stitch.reached_edge() && stitch.output_size().y == page.end() + selected.bottom - top,
            "new page content clears the bottom fill while keeping the top");
    require(confirm(stitch, ScrollEdge::End) && stitch.reached_edge() == ScrollEdge::End, "confirm the new end");
    preview = stitch.preview(width, 1000);
    require(preview.output_size == Point{width, document} && preview.viewport.top == page.end() + selected.top - top &&
            preview.viewport.height() == selected.height(), "preview uses the same end rows and original selection");
    check_image(preview.image, page.pixels, "full page preview");
    check_image(stitch.finish(), page.pixels, "full page export");
    require(stitch.undo() && !stitch.reached_edge(), "undo clears the confirmation for the removed bottom strip");
    check_image(stitch.finish(), page.pixels.crop({0, 0, width, old_end + selected.bottom - top}),
                "undoing a bottom strip preserves the confirmed top rows");

    ScrollStitcher reverse;
    reverse.ingest_capture(page.frame(160), selected);
    move(reverse, 160, page.end());
    require(confirm(reverse, ScrollEdge::End), "confirm the bottom before scrolling back to the top");
    move(reverse, page.end(), 40);
    move(reverse, 40, 0);
    require(confirm(reverse, ScrollEdge::Start) && reverse.undo() && !reverse.reached_edge(),
            "undo clears the confirmation for the removed top strip");
    check_image(reverse.finish(), page.pixels.crop({0, 40 + selected.top - top, width, document}),
                "undoing a top strip preserves the confirmed bottom rows");

    ScrollStitcher bounded(ScrollAxis::Vertical, 24000, static_cast<uint64_t>(width) * 180);
    bounded.ingest_capture(page.frame(0), selected);
    move(bounded, 0, 40);
    require(bounded.edge_mark(ScrollEdge::End) && !confirm(bounded, ScrollEdge::End) && bounded.output_size().y == 124,
            "edge rows stay within the pixel budget");
    ScrollStitcher resized;
    resized.ingest_capture(page.frame(0), selected);
    move(resized, 0, 40);
    const auto old_geometry = resized.edge_mark(ScrollEdge::End);
    require(old_geometry && resized.confirm_edge(*old_geometry), "confirm with an expanded capture");
    resized.ingest_capture(page.frame(40).crop({0, 12, width, height - 4}), selected.offset(0, -12));
    require(!resized.confirm_edge(*old_geometry) && resized.output_size().y == 124, "capture geometry resets the confirmed extension");

    ScrollStitcher changed;
    changed.ingest_capture(page.frame(0), selected);
    move(changed, 0, 40);
    auto with_popup = page.frame(40);
    fill(with_popup, {0, 200, width, 230}, 0xff222222);
    require(changed.ingest_capture(std::move(with_popup), selected) == ScrollStep::Unchanged && confirm(changed, ScrollEdge::End),
            "a change outside the crop does not reposition it");
    check_image(changed.finish(), page.pixels.crop({0, selected.top - top, width, 40 + 200 - top}),
                "stop the extension before new covering pixels outside the selection");

    ScrollStitcher horizontal(ScrollAxis::Horizontal);
    const auto columns = scroll_axes(selected, ScrollAxis::Horizontal);
    const auto slide = [&](int offset) { return horizontal.ingest_capture(transpose(page.frame(offset)), columns); };
    require(slide(140) == ScrollStep::Started, "open a horizontal narrow crop");
    auto obstructed = transpose(page.frame(0));
    obstructed.row(58)[selected.bottom + 12] ^= 0x33;
    require(horizontal.ingest_capture(std::move(obstructed), columns) == ScrollStep::LostOverlap &&
            !horizontal.can_undo(), "fixed rails never excuse a changed pixel in the gap");
    require(slide(0) == ScrollStep::Extended && horizontal.position() == -140,
            "a leftward jump longer than the selection uses the neighboring columns");
    check_image(horizontal.finish(), transpose(page.pixels.crop({0, selected.top - top, width, 140 + selected.bottom - top})),
                "unconfirmed left edge preserves the exact crop");
    require(confirm(horizontal, ScrollEdge::Start), "confirm the left edge");
    const auto left = horizontal.preview(width, document);
    require(left.viewport == Rect{selected.top - top, 0, selected.bottom - top, width}, "left padding offsets the preview locator");
    for (int x = 40; x < page.end(); x += 40) slide(x);
    require(slide(page.end()) == ScrollStep::Extended && confirm(horizontal, ScrollEdge::End),
            "cross the origin and confirm the right edge");
    check_image(horizontal.finish(), transpose(page.pixels), "exclude both fixed rails in horizontal export");
    check_image(horizontal.preview(width, document).image, transpose(page.pixels), "full horizontal preview matches export");
    require(horizontal.undo() && !horizontal.reached_edge(), "undo the final right extension");
    check_image(horizontal.finish(), transpose(page.pixels.crop({0, 0, width, (page.end() - 1) / 40 * 40 + selected.bottom - top})),
                "undo preserves the independent left edge");
}

void fast_scroll_beside_directories() {
    constexpr int width = 320, capture_height = 540, origin = 470;
    const Rect selected{0, 228, width, 312};
    const auto paper = article(width, 1700, 931);
    for (const auto& [left, right] : {std::pair{true, false}, {false, true}, {true, true}}) {
        const auto frame = [&](int travel) {
            auto view = paper.crop({0, origin + travel, width, origin + travel + capture_height});
            scroll_fixture::directories(view, left, right, 0, capture_height, 0);
            return view;
        };
        const auto expected = [&](int lo, int hi) {
            auto result = paper.crop({0, origin + lo + selected.top, width, origin + hi + selected.bottom});
            scroll_fixture::directories(result, left, right, 0, selected.height(), selected.top);
            return result;
        };
        for (int sign : {-1, 1}) {
            ScrollStitcher stitch;
            int lo = 0, hi = 0;
            for (int travel : {0, 205, 223, 242, 409, 225, 57, -115, -190}) {
                const int pos = travel * sign;
                const auto step = stitch.ingest_capture(frame(pos), selected);
                require(step != ScrollStep::LostOverlap && step != ScrollStep::Limit && stitch.position() == pos,
                        "fast scroll beside a fixed directory at " + std::to_string(pos));
                lo = std::min(lo, pos); hi = std::max(hi, pos);
                check_image(stitch.finish(), expected(lo, hi), "directory labels appear once, in the topmost selection");
            }
            check_image(stitch.preview(width, 1000).image, expected(lo, hi), "fixed directory in the live preview");
            require(stitch.undo() && stitch.position() == -115 * sign, "undo a fling beside a directory");
            require(stitch.ingest_capture(frame(-210 * sign), selected) == ScrollStep::Extended, "resume after undo");
            check_image(stitch.finish(), expected(std::min(-210 * sign, 409 * sign), std::max(-210 * sign, 409 * sign)),
                        "undo and recapture keep one directory at the top");
        }
        // These edge labels are printed on every article section. On a jump of one
        // exact period they look pinned, but the full-width overlap proves otherwise.
        constexpr int period = 203; // 7 label rows, with the same widths and strokes on every page.
        auto periodic = paper;
        const auto period_view = frame(0);
        for (int y = 0; y < periodic.height(); ++y) {
            const auto row = period_view.row(y % period);
            if (left) std::copy_n(row, 63, periodic.row(y));
            if (right) std::copy_n(row + width - 56, 56, periodic.row(y) + width - 56);
        }
        ScrollStitcher printed;
        for (int pos : {origin, origin + period})
            printed.ingest_capture(periodic.crop({0, pos, width, pos + capture_height}), selected);
        check_image(printed.finish(), periodic.crop({0, origin + selected.top, width, origin + period + selected.bottom}),
                    "repeated printed labels that align with the entire article are retained");
        ScrollStitcher warmed;
        for (int travel : {0, 15, 30, 235}) {
            warmed.ingest_capture(frame(travel), selected);
            require(warmed.position() == travel, "learn a directory (left " + std::to_string(left) + ", right " + std::to_string(right) +
                    ") at " + std::to_string(travel) + ", got " + std::to_string(warmed.position()));
        }
        check_image(warmed.finish(), expected(0, 235), "directory learned with short steps before a fling");
        if (left && right) {
            const auto animation = [&](int travel) {
                auto result = frame(travel);
                for (int y = 0; y < capture_height; ++y) {
                    std::fill(result.row(y) + 63, result.row(y) + 118, 0xfffafafau);
                    std::fill(result.row(y) + 202, result.row(y) + width - 56, 0xfffafafau);
                }
                return result;
            };
            ScrollStitcher playing;
            playing.ingest_capture(animation(0), selected);
            playing.ingest_capture(animation(205), selected);
            require(!playing.can_undo() && playing.position() == 0,
                    "an independently playing narrow strip between fixed directories cannot advance the article");
        }
        ScrollStitcher interrupted;
        interrupted.ingest_capture(frame(0), selected);
        auto changed = frame(205);
        changed.row(selected.bottom + 30 - 205)[width / 2] ^= 0xff;
        require(interrupted.ingest_capture(std::move(changed), selected) == ScrollStep::LostOverlap && !interrupted.can_undo(),
                "one changed body pixel prevents a directory-assisted bridge");
        require(interrupted.ingest_capture(frame(205), selected) == ScrollStep::Extended, "restore a verified fast move");
        auto divider = frame(390);
        std::fill_n(divider.row(selected.top - 40), width, 0xff252850u);
        require(interrupted.ingest_capture(std::move(divider), selected) == ScrollStep::LostOverlap && interrupted.position() == 205,
                "keep a new full-width rule that crosses a known directory out of an unverified gap");
        check_image(interrupted.finish(), expected(0, 205), "ambiguous movement preserves the accepted output");
    }
}

void cropped_directory_label() {
    constexpr int width = 320, capture_height = 540, origin = 470;
    constexpr int label_top = 290, label_bottom = 308;
    const auto paper = article(width, 1700, 931);
    const auto remove_scrollbar_area_text = [&](Image& image) {
        fill(image, {width - 18, 0, width, image.height()}, 0xffe5e9edu);
    };
    const auto frame = [&](int travel) {
        auto view = paper.crop({0, origin + travel, width, origin + travel + capture_height});
        scroll_fixture::directories(view, true, true, 0, capture_height, 0);
        remove_scrollbar_area_text(view);
        return view;
    };
    for (const int bottom : {label_bottom - 3, label_bottom}) for (const int direction : {-1, 1}) {
        for (const auto& steps : {std::vector{205}, std::vector{37, 74, 111}}) {
            const Rect selected{0, bottom - 84, width, bottom};
            ScrollStitcher stitch;
            require(stitch.ingest_capture(frame(0), selected) == ScrollStep::Started, "start a narrow directory selection");
            const auto original = frame(0).crop(selected);
            check_image(stitch.finish(), original, "preserve the exact selection before extending the long image");
            for (const int step : steps) {
                const int travel = step * direction;
                require(stitch.ingest_capture(frame(travel), selected) == ScrollStep::Extended && stitch.position() == travel,
                        "track both directories during a scroll");
            }
            const int travel = steps.back() * direction;
            auto expected = paper.crop({0, origin + std::min(0, travel) + selected.top, width,
                                         origin + std::max(0, travel) + selected.bottom});
            const int last_label_row = bottom < label_bottom ? label_top : bottom;
            scroll_fixture::directories(expected, true, true, 0, last_label_row - selected.top, selected.top);
            remove_scrollbar_area_text(expected);
            const auto scenario = std::to_string(bottom) + " at " + std::to_string(travel);
            check_image(stitch.finish(), expected, "omit only the directory label cut by the selection edge " + scenario);
            check_image(stitch.preview(width, 400).image, expected, "preview and export use the same complete directory labels");
            for (size_t step = 0; step < steps.size(); ++step)
                require(stitch.undo(), "undo the narrow directory capture");
            check_image(stitch.finish(), original, "undo restores the original selection including the partial label " + scenario);
        }
    }
}

void borderless_navigation() {
    constexpr int width = 320, height = 540, origin = 470, fling = 203;
    const Rect selected{0, 228, width, 312};
    const auto paper = article(width, 1700, 531);
    const auto view = [&](int pos) {
        auto result = paper.crop({0, origin + pos, width, origin + pos + height});
        scroll_fixture::directories(result, true, true, 0, height, 0, true);
        // The table of contents highlights a new section below both copies of
        // the bridge. Its highlight reaches the very outside of the capture.
        fill(result, {width - 46, 510, width, 520}, pos ? 0xff6688aau : 0xff99aa66u);
        return result;
    };
    const auto expected = [&](int first, int last) {
        auto result = paper.crop({0, origin + first + selected.top, width, origin + last + selected.bottom});
        scroll_fixture::directories(result, true, true, 0, selected.height(), selected.top, true);
        return result;
    };
    for (const int sign : {-1, 1}) {
        ScrollStitcher stitch;
        int first = 0, last = 0;
        for (const int delta : {0, 56, 240, 437, 240, 56, -131}) {
            const int pos = delta * sign;
            stitch.ingest_capture(view(pos), selected);
            require(stitch.position() == pos, "fast motion beside a borderless directory");
            first = std::min(first, pos); last = std::max(last, pos);
            check_image(stitch.finish(), expected(first, last), "borderless directory appears once across turns");
        }
        require(stitch.undo() && stitch.position() == 0, "undo returns to the nearest remaining edge");
        check_image(stitch.finish(), expected(std::min(0, 437 * sign), std::max(0, 437 * sign)), "undo restores directory pixels");
    }
    ScrollStitcher uncertain;
    uncertain.ingest_capture(view(0), selected);
    auto damaged = view(fling);
    damaged.row(selected.top + fling - 5)[width - 7] ^= 0xffu;
    require(uncertain.ingest_capture(std::move(damaged), selected) == ScrollStep::LostOverlap && !uncertain.can_undo(),
            "a mark inside the bridge cannot be erased as navigation");
    check_image(uncertain.finish(), expected(0, 0), "unverified bridge preserves the starting selection");
    require(uncertain.ingest_capture(view(fling), selected) == ScrollStep::Extended, "retry verified directory bridge");

    // Left labels stay on the screen. Right labels are printed on the article,
    // repeating exactly at this jump, even though both appear stationary.
    auto printed = paper;
    auto labels = view(0);
    for (int y = 0; y < printed.height(); ++y)
        std::copy_n(labels.row(y % fling) + width - 56, 56, printed.row(y) + width - 56);
    ScrollStitcher mixed;
    for (const int pos : {0, fling}) {
        auto frame = printed.crop({0, origin + pos, width, origin + pos + height});
        scroll_fixture::directories(frame, true, false, 0, height, 0, true);
        mixed.ingest_capture(std::move(frame), selected);
    }
    auto result = printed.crop({0, origin + selected.top, width, origin + selected.bottom + fling});
    scroll_fixture::directories(result, true, false, 0, selected.height(), selected.top, true);
    check_image(mixed.finish(), result, "keep periodic printed labels beside a fixed table of contents");
}

struct PanelPage {
    Page page;
    int left;
    int right;
    int panel_end;
    bool highlight;

    Image frame(int offset) const {
        auto image = page.frame(offset);
        const int push = std::max(0, offset + page.content_height() - panel_end);
        if (push >= page.content_height()) return image;
        // The directory has unique labels and the selected section changes with scrolling.
        const auto panel = [&](int x, int width) {
            if (!width) return;
            Image directory(width, page.content_height(), 0xffe8ebee);
            const int line_x = x ? 0 : width - 1;
            fill(directory, {line_x, 0, line_x + 1, directory.height()}, 0xffa1a5ab);
            if (highlight) {
                const int top = 13 + (offset / 37 % 7) * 23;
                fill(directory, {6, top, width - 6, top + 28}, 0xffb0ceef);
            }
            for (int i = 0; i < 8; ++i) line(directory, {12, 17 + i * 23}, 3 + i % 5, 333 + i * 11, 0xff3b444d);
            for (int y = 0; y + push < directory.height(); ++y)
                std::copy_n(directory.row(y + push), width, image.row(y + page.header.height()) + x);
        };
        panel(0, left);
        panel(right, page.pixels.width() - right);
        return image;
    }

    Image expected(int first, int last, int anchor) const {
        auto result = page.expected(first, last);
        auto initial = frame(anchor);
        const int y = page.header.height() + anchor - first;
        const int width = result.width();
        for (int r = 0; r < page.content_height(); ++r) {
            const auto pixels = initial.row(r + page.header.height());
            std::copy_n(pixels, left, result.row(y + r));
            std::copy(pixels + right, pixels + width, result.row(y + r) + right);
        }
        return result;
    }
};

PanelPage panel_page(bool left, bool right, bool highlight, bool header_footer, bool pushed = false) {
    constexpr int width = 480, height = 1380;
    const int panel_end = pushed ? 980 : height;
    Page page{Image(width, height, 0xfffafafa), 272,
              header_footer ? banner(width, 30, 0xffe0ccd0, 0xff222222, 341) : Image{},
              header_footer ? banner(width, 32, 0xff303235, 0xffdddddd, 457) : Image{}};
    const int middle_left = left ? 103 : 0, middle_right = right ? 374 : width;
    fill(page.pixels, {0, 0, middle_left, panel_end}, 0xffe8ebee);
    fill(page.pixels, {middle_right, 0, width, panel_end}, 0xffe8ebee);
    if (left) fill(page.pixels, {middle_left - 1, 0, middle_left, panel_end}, 0xffa1a5ab);
    if (right) fill(page.pixels, {middle_right, 0, middle_right + 1, panel_end}, 0xffa1a5ab);
    for (int i = 0, y = 13; y + 10 < panel_end; ++i, y += 18 + (i * 7 % 12))
        line(page.pixels, {middle_left + 20 + (i % 4) * 9, y}, 10 + i * 11 % 11, 840 + i * 97, 0xff38393c);
    if (pushed) {
        fill(page.pixels, {0, panel_end, width, panel_end + 4}, 0xff849ab7);
        for (int i = 0, y = panel_end + 10; y + 10 < height; ++i, y += 19 + (i * 7 % 12))
            line(page.pixels, {8 + i % 6, y}, 40 + i % 8, 1771 + i * 11, 0xff32383a);
    }
    return {std::move(page), middle_left, middle_right, panel_end, highlight};
}

void small_scroll_between_fixed_panels() {
    const auto viewport = panel_page(true, true, false, true);
    for (int direction : {-1, 1}) {
        const int origin = direction > 0 ? 0 : 15;
        ScrollStitcher stitch;
        stitch.ingest(viewport.frame(origin));
        for (int travel : {5, 10, 15}) {
            const int dy = direction * travel;
            require(stitch.ingest(viewport.frame(origin + dy)) == ScrollStep::Extended && stitch.position() == dy,
                    "a small movement of the document between fixed directories must be captured at " + std::to_string(dy));
        }
        check_image(stitch.finish(), viewport.expected(0, 15, 0), "small scroll with fixed directories and toolbars");
    }
}

void isolated_directory_fill() {
    using namespace scroll_detail;
    const auto viewport = panel_page(true, true, false, true);
    const Margins bars{viewport.page.header.height(), viewport.page.footer.height()};
    const int width = viewport.page.pixels.width(), height = viewport.page.height;
    const int bottom = height - bars.bottom;
    const auto frame = [&](int offset) {
        auto image = viewport.frame(offset);
        fill(image, {0, bottom - 3, viewport.left, bottom}, 0xffdee3e8);
        fill(image, {viewport.right, bottom - 3, width, bottom}, 0xffdee3e8);
        return Frame(std::move(image));
    };
    const PanelGaps gaps{PanelGap{viewport.left, viewport.left}, PanelGap{viewport.right, viewport.right}};
    for (int tail : {2, 3}) {
        ScrollPanels panels;
        const auto first = frame(0), next = frame(1), last = frame(tail);
        const auto body = [&](int offset) { return Rect{0, bars.top, width, bottom + offset}; };
        panels.observe(first, next, bars, gaps, 0, 1, body(0), body(1), {}, {});
        panels.observe(next, last, bars, gaps, 1, tail, body(1), body(tail), {}, {});
        const auto retained = panels.rows(bottom - 1, bars.top);
        require(retained[0].pixels.size() == static_cast<size_t>(viewport.left) &&
                retained[1].pixels.size() == static_cast<size_t>(width - viewport.right), "paint both confirmed directories");
        require(retained[0].pixels.front() == 0xffdee3e8 && retained[1].pixels.front() == 0xffdee3e8,
                "keep the original final rows of both directories");
        for (int y = bottom; y < bottom + tail; ++y) {
            const auto rows = panels.rows(y, bars.top);
            require(rows[0].pixels.empty() && rows[1].pixels.empty(),
                    "skip the isolated synthesized fill that would leave a short band");
        }
        const auto extended = frame(4);
        panels.observe(last, extended, bars, gaps, tail, 4, body(tail), body(4), {}, {});
        for (int y = bottom; y < bottom + 4; ++y) {
            const auto rows = panels.rows(y, bars.top);
            require(!rows[0].pixels.empty() && !rows[1].pixels.empty(),
                    "paint connected fill across an older strip boundary");
        }
    }
}

// The directories use the same paper and line spacing, but the right one has
// a label on only every other line. Occasional shared baselines are ambiguous.
void independent_side_labels() {
    constexpr int width = 320, height = 220, left = 86, right = 236;
    const auto text = article(width, 600, 511), labels = article(width, height, 121);
    const auto frame = [&](int offset) {
        auto image = text.crop({0, offset, width, offset + height});
        for (int y = 0; y < height; ++y) {
            std::copy_n(labels.row(y), left, image.row(y));
            if (y / 17 % 2) std::fill(image.row(y) + right, image.row(y) + width, 0xfff7f4e8);
            else std::copy_n(labels.row(y) + right, width - right, image.row(y) + right);
        }
        return image;
    };
    ScrollStitcher stitch;
    stitch.ingest(frame(0));
    require(stitch.ingest(frame(5)) == ScrollStep::Extended && stitch.position() == 5,
            "a few coincident directory labels do not hide a central scroll");
}

void side_panels() {
    for (const auto& example : {std::array{1, 0, 0, 0, 0}, std::array{0, 1, 1, 0, 0},
                                std::array{1, 1, 1, 1, 0}, std::array{1, 0, 1, 1, 1}}) {
        const auto [left, right, highlight, chrome, sideways] = example;
        const auto viewport = panel_page(left, right, highlight, chrome);
        const bool two_directions = left && (right || sideways);
        const int anchor = two_directions ? 508 : 0;
        std::vector<int> offsets{anchor, anchor};
        if (two_directions) glide(offsets, 0, {46, 57, 33}, 0.82);
        glide(offsets, viewport.page.end(), {42, 57, 36}, 0.84);
        const auto axis = sideways ? ScrollAxis::Horizontal : ScrollAxis::Vertical;
        ScrollStitcher stitch(axis);
        for (const auto offset : offsets) {
            auto frame = viewport.frame(offset);
            stitch.ingest(sideways ? transpose(frame) : std::move(frame));
            require(stitch.position() == offset - anchor,
                    std::string("track document with sticky panels at ") + std::to_string(offset));
        }
        const auto expected = viewport.expected(0, viewport.page.end(), 0);
        const auto image = stitch.finish();
        check_image(sideways ? transpose(image) : image, expected, "keep each sticky directory once");
        const auto preview = stitch.preview(expected.width(), expected.height());
        check_image(sideways ? transpose(preview.image) : preview.image, expected, "preview matches the cleaned export");
        require(stitch.undo(), "undo the last addition to a document with a sticky directory");
        const int previous_end = stitch.output_size().x == expected.width() && !sideways
            ? stitch.output_size().y - viewport.page.height : stitch.output_size().x - viewport.page.height;
        const auto after = stitch.finish();
        check_image(sideways ? transpose(after) : after, viewport.expected(0, previous_end, 0), "undo keeps the topmost directory");
    }
}

void panels_at_document_end() {
    const auto viewport = panel_page(true, false, false, false, true);
    std::vector<int> offsets{0};
    glide(offsets, viewport.page.end(), {43, 57, 39}, 0.82);
    ScrollStitcher stitch;
    for (const auto offset : offsets) {
        stitch.ingest(viewport.frame(offset));
        require(stitch.position() == offset, "follow the directory being pushed out by the document footer");
    }
    check_image(stitch.finish(), viewport.expected(0, viewport.page.end(), 0),
                "preserve the first full-width footer row after the fixed directory");
}

void revisit_with_side_panels() {
    const auto viewport = panel_page(true, true, true, true);
    std::vector<int> offsets{0};
    const auto end = viewport.page.end();
    glide(offsets, end, {42, 57, 36}, 0.84);
    ScrollStitcher stitch;
    for (const auto offset : offsets) {
        stitch.ingest(viewport.frame(offset));
        require(stitch.position() == offset, "reach the end of a document with two side panels");
    }
    const int target = end - viewport.page.height - 75;
    require(stitch.ingest(viewport.frame(target)) == ScrollStep::Revisited && stitch.position() == target,
            "recover a non-overlapping revisit despite both directory highlights changing");
    require(stitch.ingest(viewport.frame(target + 34)) == ScrollStep::Revisited && stitch.position() == target + 34,
            "continue following the document after the revisit");
    check_image(stitch.finish(), viewport.expected(0, end, 0), "a revisit leaves the assembled page intact");
}

void long_shot_layout() {
    for (int dpi : {96, 120, 144, 168, 192, 216, 240}) {
        const auto u = [dpi](int n) { return (n * dpi + 48) / 96; };
        const Rect desktop{-u(1000), -u(520), u(400), u(480)};
        const Rect page{-u(700), -u(280), -u(100), u(260)};
        const auto regular = win::layout_long_shot(page, desktop, dpi, false);
        require(regular.controls.width() == u(447) && regular.controls.height() - regular.status.bottom == u(45),
                "Fit the 447 by 40 DIP long capture bar below its own status pill");
        for (int i = 0; i < win::scroll_button_count; ++i) {
            const auto item = regular.buttons[i];
            const int x = i == 0 ? 7 : i == 9 ? 361 : 111 + (i - 1) * 31;
            const int width = i == 0 ? 96 : i == 9 ? 76 : 28;
            require(item.left == u(x) && item.right == u(x + width) &&
                    item.top == regular.status.bottom + u(10) && item.bottom == regular.status.bottom + u(40),
                    "Keep the automatic action, eight glyphs and Done at the reference positions");
        }
        for (int room : {170, 198, 260, 400, 500}) {
            const Rect selected{desktop.left, desktop.top, desktop.right - u(room), desktop.bottom};
            const auto compact = win::layout_long_shot(selected, desktop, dpi, true);
            require(!compact.controls.empty() && intersect(compact.controls, selected).empty() &&
                    intersect(compact.controls, desktop) == compact.controls,
                    "Wrap all long capture actions in the free strip beside the selection");
            const Rect dock{0, 0, compact.controls.width(), compact.controls.height()};
            for (int i = 0; i < win::scroll_button_count; ++i) {
                const auto item = compact.buttons[i];
                require(intersect(item, dock) == item && item.width() >= u(28) - 1 && item.height() >= u(30) - 1 &&
                        intersect(item, compact.status).empty(), "Keep wrapped buttons visible below the status");
                for (int j = 0; j < i; ++j)
                    require(intersect(item, compact.buttons[j]).empty(), "Avoid overlapping actions on a narrow display");
            }
        }
    }
    for (int dpi : {96, 144, 192}) {
        const Rect monitor{-1920, -130, 0, 930};
        const Rect article{-1120, 120, -800, 680};
        const Rect near_title{article.left, article.top + 72, article.right, article.top + 156};
        const auto panels = win::layout_long_shot(near_title, monitor, dpi, false);
        const auto cursor = handle_point(near_title, Handle::None);
        require(article.contains(cursor) && !panels.controls.contains(cursor) && !panels.preview.contains(cursor),
                "keep the manual wheel target inside a shallow near-title selection at every DPI");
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

void frosted_header_scroll() {
    constexpr int width = 480, height = 300, header_height = 60;
    Page page{Image(width, 1260, 0xfff7f6f3), height, {}, {}};
    for (int row = 0; row < 80; ++row) {
        const int x = 16 + (row * 13) % 54;
        const int y = row * 15;
        line(page.pixels, {x, y + 3}, 22 + row % 13, 77 + row * 41, 0xff283950);
        fill(page.pixels, {width - 95, y + 4, width - 22 - row % 33, y + 11},
             0xff738b00u + (row * 13) % 196);
    }
    const auto frame = [&](int offset) {
        auto image = page.frame(offset);
        for (int y = 0; y < header_height; ++y) {
            for (auto* pixel = image.row(y); pixel != image.row(y) + width; ++pixel) {
                uint32_t mixed = 0xff000000;
                for (int shift = 0; shift < 24; shift += 8)
                    mixed |= ((((*pixel >> shift) & 255u) * 30 + 224 * 70) / 100) << shift;
                *pixel = mixed;
            }
        }
        line(image, {117, 20}, 21, 2026, 0xff213051);
        fill(image, {0, header_height - 2, width, header_height}, 0xffa6acba);
        return image;
    };
    for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        ScrollStitcher stitch(axis);
        const auto add = [&](int offset) {
            auto image = frame(offset);
            return stitch.ingest(axis == ScrollAxis::Vertical ? std::move(image) : transpose(image));
        };
        const std::vector offsets{250, 257, 440, 615, 803, 625, 452, 250, 64, 0, 186, 374};
        require(add(offsets.front()) == ScrollStep::Started, "open a page with a frosted header");
        const auto initial = frame(offsets.front());
        for (size_t i = 1; i < offsets.size(); ++i) {
            const auto outcome = add(offsets[i]);
            require(outcome == ScrollStep::Extended || outcome == ScrollStep::Revisited,
                    "align beneath a translucent header at " + std::to_string(offsets[i]));
            require(stitch.position() == offsets[i] - offsets.front(), "track the exact offset through a direction reversal");
        }
        auto expected = page.expected(0, 803);
        for (int y = 0; y < header_height; ++y) std::copy_n(initial.row(y), width, expected.row(y));
        auto result = stitch.finish();
        if (axis == ScrollAxis::Horizontal) result = transpose(result);
        check_image(result, expected, "frosted header appears once above the original body pixels");
        const auto preview = stitch.preview(120, 140);
        require(preview.output_size == stitch.output_size() && !preview.viewport.empty(),
                "preview locates the viewport in the stitched image");
        auto unrelated = frame(offsets.back());
        fill(unrelated, {0, header_height, width, height}, 0xff686f78);
        if (axis == ScrollAxis::Horizontal) unrelated = transpose(unrelated);
        require(stitch.ingest(std::move(unrelated)) == ScrollStep::LostOverlap,
                "the same header alone cannot align an unrelated frame");
    }

    ScrollStitcher late;
    require(late.ingest(page.frame(250)) == ScrollStep::Started, "start with no chrome");
    require(late.ingest(page.frame(292)) == ScrollStep::Extended, "extend before chrome appears");
    require(late.ingest(frame(329)) == ScrollStep::Extended && late.position() == 79,
            "a newly visible divider and exact body overlap permit appending");
    require(late.ingest(frame(501)) == ScrollStep::Extended && late.position() == 251,
            "continue through a large step with late chrome");
    require(late.ingest(page.frame(513)) == ScrollStep::Extended && late.position() == 263,
            "keep the same alignment after chrome disappears");
    check_image(late.finish(), page.expected(250, 513), "late chrome never enters the stitched image");

    ScrollStitcher reverse;
    require(reverse.ingest(page.frame(250)) == ScrollStep::Started, "start with a clean viewport");
    require(reverse.ingest(page.frame(292)) == ScrollStep::Extended, "extend the clean viewport");
    require(reverse.ingest(frame(239)) == ScrollStep::LostOverlap && reverse.position() == 42,
            "reject a prepend with newly obscured leading rows");
    check_image(reverse.finish(), page.expected(250, 292), "a blocked prepend preserves the previous image");
    require(reverse.ingest(page.frame(239)) == ScrollStep::Extended && reverse.position() == -11,
            "resume prepending when the new rows become visible");
    check_image(reverse.finish(), page.expected(239, 292), "only unobscured pixels enter the prepended rows");
}


void stationary_fixed_bars() {
    constexpr int width = 480, height = 280;
    Page page{Image(width, 880, 0xfff7f6f3), height,
              banner(width, 34, 0xffd7e6f1, 0xff253245, 347),
              banner(width, 32, 0xff223342, 0xffabbacc, 253)};
    for (int row = 0; row < 52; ++row)
        line(page.pixels, {16 + row % 5, 8 + row * 16}, 18 + row % 3, 719 + 23 * row, 0xff284653);
    for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        const auto orient = [axis](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
        ScrollStitcher stitch(axis);
        require(stitch.ingest(orient(page.frame(0))) == ScrollStep::Started, "begin a capture with fixed bars");
        require(stitch.ingest(orient(page.frame(47))) == ScrollStep::Extended && stitch.position() == 47,
                "align under fixed bars");
        for (int blink = 0; blink < 4; ++blink) {
            auto frame = page.frame(47);
            if (!(blink % 2)) {
                fill(frame, {366, 8, 368, 24}, 0xff151515);
                fill(frame, {352, height - 24, 354, height - 8}, 0xfffcfcfd);
            }
            require(stitch.ingest(orient(std::move(frame))) == ScrollStep::Unchanged && stitch.position() == 47,
                    "a caret blinking in the fixed bars leaves the viewport aligned");
        }
        check_image(orient(stitch.finish()), page.expected(0, 47), "keep the original bars after their caret blinks");
        require(stitch.ingest(orient(page.frame(114))) == ScrollStep::Extended && stitch.position() == 114,
                "resume from the same page position after chrome changes");
        check_image(orient(stitch.finish()), page.expected(0, 114), "capture every row after the stationary update");
    }
}

void floating_overlay_scroll() {
    constexpr int width = 480, height = 300;
    Page page{Image(width, 1350, 0xfff5f3ee), height, {}, {}};
    for (int row = 0; row < 89; ++row) {
        const auto y = row * 15 + 2;
        line(page.pixels, {16 + (row * 13) % 40, y}, 37 + row % 7, 819 + row * 73, 0xff38465b);
        fill(page.pixels, {392 + row % 9, y + 2, 459 - (row * 17) % 28, y + 10}, 0xff5d6e84);
    }
    const auto add_button = [](Image& image, int center) {
        constexpr int radius = 25;
        constexpr int middle = 182;
        for (int dy = -radius; dy <= radius; ++dy) {
            for (int dx = -radius; dx <= radius; ++dx) {
                if (dx * dx + dy * dy <= radius * radius) image.row(middle + dy)[center + dx] = 0xff236ae3;
            }
        }
        fill(image, {center - 3, 174, center + 4, 192}, 0xfffbfbff);
        fill(image, {center - 9, 174, center + 10, 178}, 0xfffbfbff);
    };
    struct Visit { int offset; bool covered; };
    constexpr Visit visits[]{
        {240, false}, {287, false}, {335, true}, {340, true}, {394, true}, {573, true},
        {629, true}, {666, true}, {792, true}, {902, true}, {902, false}, {745, false},
        {620, true}, {514, true}, {435, true}, {255, true}, {146, true}, {37, true}, {0, false},
    };
    for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        const auto orient = [axis](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
        for (const int center : {390, width - 34}) {
            const bool scrollbar = center == width - 34;
            ScrollStitcher stitch(axis);
            for (const auto [offset, covered] : visits) {
                auto image = page.frame(offset, scrollbar && offset >= 335 && offset <= 792);
                if (covered) add_button(image, center);
                const auto step = stitch.ingest(orient(std::move(image)));
                require(step != ScrollStep::LostOverlap && step != ScrollStep::Limit && stitch.position() == offset - 240,
                        "scroll displacements remain exact under a floating button at " + std::to_string(offset));
                if (offset == 902 && !covered) {
                    const auto expected = page.expected(240, 902);
                    const auto preview = orient(stitch.preview(expected.width(), expected.height()).image);
                    check_image(orient(stitch.finish()), expected, "restore the page, including older strips, when the button fades");
                    check_image(preview, expected, "refresh the entire preview when the button fades");
                }
                if (offset != 573) continue;
                auto unrelated = Image(width, height, 0xffeeeaf7);
                for (int row = 0; row < 19; ++row) line(unrelated, {7 + row, 15 * row}, 38, row * 29, 0xff3a183d);
                add_button(unrelated, center);
                const auto before = stitch.output_size();
                require(stitch.ingest(orient(std::move(unrelated))) == ScrollStep::LostOverlap &&
                        stitch.position() == offset - 240 && stitch.output_size() == before,
                        "the same floating button does not align unrelated content");
            }
            const auto expected = page.expected(0, 902);
            check_image(orient(stitch.finish()), expected, scrollbar ? "edge button and scrollbar" : "floating button");
            require(stitch.undo(), "undo the last prepend after overlay repair");
            check_image(orient(stitch.finish()), page.expected(37, 902), "undo preserves existing repairs");
            require(stitch.ingest(orient(page.frame(0))) == ScrollStep::Extended && stitch.position() == -240,
                    "scrolling after undo can recapture the removed strip");
            check_image(orient(stitch.finish()), expected, "recaptured output after undo");
        }
    }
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
    for (const auto test : {settings_and_reversal, sparse_and_scrollbar, terminal_repeats, embedded_animation,
                            short_selection_context, edge_selection_first_fling, edge_selection_later_fling, fast_scroll_with_fixed_bar_in_selection,
                            repeated_rows_beside_fixed_bar, short_selection_page_ends,
                            animation_during_page_end_probe, touchpad_rebound_at_page_ends, verify_scroll_capture_activity,
                            verify_scroll_readback, verify_centered_menus, verify_window_edge_coverage,
                            verify_sticky_directory, verify_scroll_navigation, verify_foldback_directory, verify_bounded_directory,
                            fast_scroll_beside_directories, cropped_directory_label, borderless_navigation, verify_scroll_gutters,
                            verify_patterned_window, verify_expanding_directory, verify_scroll_corner, verify_scroll_banner,
                            small_scroll_between_fixed_panels, isolated_directory_fill, independent_side_labels,
                            side_panels, panels_at_document_end, revisit_with_side_panels, verify_distant_revisit, verify_ambiguous_revisit,
                            verify_sparse_fling, verify_scroll_motion, verify_article_edges, verify_header_shadow,
                            verify_split_pages, verify_multiple_gaps,
                            verify_split_boundaries, verify_scroll_auto_pilot, verify_scroll_guidance, long_shot_layout,
                            annotation_viewport, session_state, frosted_header_scroll, stationary_fixed_bars, floating_overlay_scroll}) {
        try { test(); }
        catch (const std::exception& error) { ++failures; std::cerr << error.what() << '\n'; }
    }
    if (!failures) std::cout << "WSnip scroll tests passed\n";
    return failures != 0;
}
