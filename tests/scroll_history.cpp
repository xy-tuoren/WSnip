#include "core/scroll_stitcher.hpp"
#include "scroll_article_fixture.hpp"
#include "scroll_edge_fixture.hpp"

#include <cstdlib>
#include <stdexcept>

namespace {
using namespace wsnip;
constexpr int width = 256, height = 144, origin = 400, end = 21 * 52;
constexpr uint32_t paper = 0xfff7f4e8;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

// Deliberately stop between transpose tiles and between captured strips.
// A batch must not touch the next row or column before it is requested.
struct CheckedOutput final : ScrollOutputBuffer {
    Image image;
    ScrollAxis axis{};
    int written{};
    static constexpr uint32_t unwritten = 0x01ab2345u;

    int begin(Point size, ScrollAxis direction) override {
        axis = direction;
        image = Image(size.x, size.y, unwritten);
        return 37;
    }
    uint32_t* prepare(int first, int last) override {
        require(first == written && first < last && last - first <= 37, "prepare each batch once and in order");
        const int cross = axis == ScrollAxis::Vertical ? image.width() : image.height();
        for (int y = first; y < last; ++y)
            for (int x = 0; x < cross; ++x)
                require((axis == ScrollAxis::Vertical ? image.row(y)[x] : image.row(x)[y]) == unwritten,
                        "future batch has not been written");
        written = last;
        return image.row(0);
    }
    Image finish() override {
        require(written == (axis == ScrollAxis::Vertical ? image.height() : image.width()), "complete the final batch");
        return std::move(image);
    }
};

bool equal(const Image& a, const Image& b) {
    return a.bounds() == b.bounds() && std::equal(a.pixels().begin(), a.pixels().end(), b.pixels().begin());
}

ScrollStep view(ScrollStitcher& stitch, const Image& page, int offset, ScrollAxis axis = ScrollAxis::Vertical) {
    auto frame = page.crop({0, offset, width, offset + height});
    if (axis == ScrollAxis::Horizontal) frame = transpose(frame);
    return stitch.ingest(std::move(frame));
}

void capture_history(ScrollStitcher& stitch, const Image& page, ScrollAxis axis = ScrollAxis::Vertical) {
    require(view(stitch, page, origin, axis) == ScrollStep::Started, "start the article midway down");
    for (int offset = 52; offset <= end; offset += 52)
        require(view(stitch, page, origin + offset, axis) == ScrollStep::Extended && stitch.position() == offset,
                "each forward step adds exactly the newly exposed rows");
}

// An identical crop can occur one period farther down the page. This
// matters after losing alignment, when a false revisit would replace the
// reference used to measure every subsequent step.
void repeated_crop(bool popup) {
    constexpr int h = 440, step = 98, drift = 32, last = 206;
    constexpr Rect crop{0, 160, width, 280};
    for (int sign : {-1, 1}) for (int period : {0, drift}) {
        auto page = popup ? scroll_fixture::article(width, h + 2 * origin, 903)
                          : scroll_fixture::test_texture(width, h + 2 * origin);
        if (!popup) {
            // Only four consecutive lines in each paragraph carry ink.
            for (int y = 0; y < page.height(); ++y)
                if (y % 53 >= 4) std::fill_n(page.row(y), width, paper);
        }
        const int first = origin + crop.top + sign * step + std::min(0, sign * drift);
        for (int i = period; i < crop.height() + drift; ++i) {
            auto row = page.row(first + i);
            if (period) std::copy_n(page.row(first + i - period), width, row);
            else std::fill_n(row, width, paper);
        }
        for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
            ScrollStitcher stitch(axis);
            const auto selection = scroll_axes(crop, axis);
            const auto orient = [axis](Image frame) { return axis == ScrollAxis::Vertical ? std::move(frame) : transpose(frame); };
            const auto feed = [&](int offset) {
                const int y = origin + sign * offset;
                return stitch.ingest_capture(orient(page.crop({0, y, width, y + h})), selection);
            };
            require(feed(0) == ScrollStep::Started && feed(step) == ScrollStep::Extended,
                    "start next to a repeated or blank band");
            const auto before = stitch.finish();
            if (popup)
                require(stitch.ingest_capture(orient(scroll_fixture::article(width, h, 293)), selection) == ScrollStep::LostOverlap,
                        "a popup hides the article");
            const auto held = popup ? ScrollStep::LostOverlap : ScrollStep::Unchanged;
            require(feed(step + drift) == held && stitch.position() == sign * step && equal(before, stitch.finish()),
                    "a repeated crop cannot realign while the surrounding labels disagree");
            const int top = origin + crop.top + std::min(0, sign * last);
            const auto expected = orient(page.crop({0, top, width, top + crop.height() + last}));
            require(feed(last) == ScrollStep::Extended && stitch.position() == sign * last && equal(stitch.finish(), expected),
                    "the next distinct paragraph includes movement across the repeated crop");
            require(stitch.undo() && equal(stitch.finish(), before), "the disputed crop adds no undo step");
        }
    }
}
} // namespace

void verify_distant_revisit() {
    const auto page = scroll_fixture::article(width, 1800, 795);
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        ScrollStitcher stitch(axis);
        capture_history(stitch, page, axis);
        const auto size = stitch.output_size();
        require(view(stitch, page, origin + 19, axis) == ScrollStep::Revisited && stitch.position() == 19,
                "a jump back over seven viewports locates an unsampled offset in the retained article");
        require(stitch.output_size() == size, "revisiting leaves the assembled dimensions intact");
        for (int offset : {-37, -91})
            require(view(stitch, page, origin + offset, axis) == ScrollStep::Extended && stitch.position() == offset,
                    "a reversal past the initial selection prepends the new rows");
        auto result = stitch.finish();
        if (axis == ScrollAxis::Horizontal) result = transpose(result);
        require(equal(result, page.crop({0, origin - 91, width, origin + end + height})),
                "the export after a distant revisit and reversal matches every article pixel");
        require(view(stitch, page, origin + end - 7, axis) == ScrollStep::Revisited && stitch.position() == end - 7,
                "a jump forward from a negative viewport recovers the far end of the article");
    }
}

void verify_ambiguous_revisit() {
    repeated_crop(true);
    repeated_crop(false);
    auto page = scroll_fixture::article(width, 1800, 795);
    constexpr int copy = 850, first = 65;
    for (int y = 0; y < height; ++y) std::copy_n(page.row(origin + first + y), width, page.row(origin + copy + y));
    for (bool transient_row : {false, true}) {
        if (transient_row) {
            auto row = page.row(origin + copy + 63);
            for (int x = 0; x < width; ++x) row[x] = x % 2 ? 0xff000000 : 0xffffffff;
        }
        ScrollStitcher stitch;
        capture_history(stitch, page);
        const auto known = stitch.finish();
        for (int i = 0; i < 2; ++i)
            require(view(stitch, page, origin + copy) == ScrollStep::LostOverlap && stitch.position() == end,
                    "identical viewports at two historical offsets leave the last known viewport in place");
        require(equal(stitch.finish(), known), "an ambiguous revisit cannot modify the export");
        require(view(stitch, page, origin + first + 33) == ScrollStep::Revisited && stitch.position() == first + 33,
                "showing the following unique paragraph resolves the ambiguous revisit");
        require(stitch.undo() && equal(stitch.finish(), page.crop({0, origin, width, origin + end - 52 + height})),
                "the next undo still removes the last extension, not the revisit");
    }
}

namespace {
Image orient_margin(Image frame, bool backwards, bool across) {
    if (backwards) for (int i = 0; i < frame.height() / 2; ++i)
        std::swap_ranges(frame.row(i), frame.row(i) + width, frame.row(frame.height() - 1 - i));
    if (across) return transpose(frame);
    return frame;
}

void cross_blank_margin() {
    constexpr int h = 720, first = 300, step = 112;
    constexpr Rect band{0, 592, width, 712};
    auto page = scroll_fixture::article(width, first + h + step, 9267);
    std::fill(page.row(first + 340), page.row(first + h + 16), paper);
    for (bool backwards : {false, true}) for (bool across : {false, true}) {
        const auto axis = across ? ScrollAxis::Horizontal : ScrollAxis::Vertical;
        const auto selection = scroll_axes(backwards ? Rect{0, h - band.bottom, width, h - band.top} : band, axis);
        const auto orient = [&](Image image) { return orient_margin(std::move(image), backwards, across); };
        for (int fault : {0, 1, 2}) {
            ScrollStitcher stitch(axis);
            const auto feed = [&](int position) {
                auto seen = page.crop({0, position, width, h + position});
                if (position > first && fault == 1) seen.row(270)[width - 1] ^= 1;
                if (position > first && fault == 2) seen.row(602)[width / 2] ^= 1;
                return stitch.ingest_capture(orient(std::move(seen)), selection);
            };
            require(feed(0) == ScrollStep::Started && feed(first) == ScrollStep::Extended,
                    "reach a completely blank crop after the last printed lines");
            const auto before = stitch.finish();
            const auto result = feed(first + step);
            if (fault) {
                require(equal(before, stitch.finish()), "reject a nonmatching row in either the shared article or the blank seam");
            } else {
                require(result == ScrollStep::Extended && equal(stitch.finish(), orient(page.crop({0, band.top, width, band.bottom + first + step}))),
                        "ink in a shorter shared body can confirm the next paragraph beyond a wide blank margin");
            }
        }
    }
}

void cross_blank_run() {
    constexpr int h = 720, step = 64;
    constexpr Rect band{0, 592, width, 712};
    auto page = scroll_fixture::article(width, h + step * 5, 2201);
    std::fill(page.row(band.top + step), page.row(band.top + 4 * step + 60), paper);
    for (bool backwards : {false, true}) for (bool across : {false, true}) {
        const auto axis = across ? ScrollAxis::Horizontal : ScrollAxis::Vertical;
        const auto selection = scroll_axes(backwards ? Rect{0, h - band.bottom, width, h - band.top} : band, axis);
        const auto orient = [&](Image image) { return orient_margin(std::move(image), backwards, across); };
        const auto frame = [&](int n, bool conflict = false) {
            auto pixels = page.crop({0, n * step, width, h + n * step});
            if (n == 4) {
                // A previous illustration repainted just behind the blank strip.
                for (int y : {365, 388}) std::fill_n(pixels.row(y), width, 0xff121316);
                if (conflict) pixels.row(535)[width - 1] ^= 1; // Inside the otherwise blank join.
            }
            return orient(std::move(pixels));
        };
        for (int variant : {0, 1, 2, 3}) {
            ScrollStitcher stitch(axis);
            const auto sign = backwards ? -1 : 1;
            require(stitch.ingest_capture(frame(0), selection) == ScrollStep::Started &&
                    stitch.ingest_capture(frame(1), selection) == ScrollStep::Extended && stitch.position() == sign * step,
                    "lock the edge before the blank section");
            const auto locked = stitch.finish();
            for (int n : {2, 3}) {
                const auto sampled = stitch.observe_capture(frame(variant == 2 ? 2 : n), selection, variant != 3);
                require((!sampled || *sampled == ScrollStep::Unchanged) && equal(stitch.finish(), locked),
                        "movement outside a blank selection cannot extend the canvas");
            }
            const auto result = stitch.ingest_capture(frame(4, variant == 1), selection);
            if (variant) {
                require(stitch.position() == sign * step && equal(stitch.finish(), locked),
                        "ignore one stale witness, idle movement and a single conflicting seam pixel");
                continue;
            }
            const auto expected = orient(page.crop({0, band.top, width, band.bottom + 4 * step}));
            require(result == ScrollStep::Extended && stitch.position() == sign * 4 * step && equal(stitch.finish(), expected),
                    "continue after verified blank scrolling without losing or duplicating rows");
            require(stitch.undo() && equal(stitch.finish(), locked), "undo the whole verified blank crossing at once");
        }
    }
}
} // namespace

void verify_sparse_fling() {
    cross_blank_margin();
    cross_blank_run();
    constexpr int rows = 510;
    auto page = scroll_fixture::article(width, rows, 937);
    for (int y = 0; y < rows; ++y)
        if ((y / 17) % 3) std::fill_n(page.row(y), width, paper);
    for (bool reverse : {false, true}) {
        ScrollStitcher stitch;
        for (int y : {0, 81, 167, 249, 334}) view(stitch, page, reverse ? 334 - y : y);
        require(equal(stitch.finish(), page.crop({0, 0, width, 334 + height})),
                "a shared line of print fixes the exact whitespace above and below it in either direction");
    }
    page = scroll_fixture::article(width, rows, 937);
    constexpr int blank_start = 169, blank_end = 215, last = 280;
    std::fill(page.row(blank_start), page.row(blank_end), paper);
    for (bool reverse : {false, true}) {
        const Image original = page.crop({0, 0, width, last + height});
        Image source = original;
        if (reverse) for (int y = 0; y < source.height(); ++y)
            std::copy_n(original.row(y), width, source.row(source.height() - 1 - y));
        ScrollStitcher stitch;
        for (int offset : {0, 60, 182, 242, last}) view(stitch, source, reverse ? last - offset : offset);
        auto result = stitch.finish();
        const int delta = result.height() - original.height();
        require(result.width() == width && std::abs(delta) <= 24, "a blank-only overlap estimates just the length of the gap");
        for (int y = 0; y < result.height(); ++y) {
            const int row = reverse ? result.height() - 1 - y : y;
            const auto expected = original.row(y < blank_start ? y : y >= blank_end + delta ? y - delta : blank_start);
            require(std::equal(expected, expected + width, result.row(row)),
                    "every original row either side of the single blank seam appears exactly once");
        }
    }
    // The pending frame would fit, but adding the following frame would exceed the cap.
    ScrollStitcher bounded(ScrollAxis::Vertical, 340);
    for (int offset : {0, 60, 182}) view(bounded, page, offset);
    require(view(bounded, page, 242) == ScrollStep::Limit && bounded.position() == 60 &&
            equal(bounded.finish(), page.crop({0, 0, width, 60 + height})),
            "reject both halves of a blank bridge when the second extension exceeds the limit");
    require(bounded.undo() && !bounded.can_undo(), "a rejected bridge adds no undo steps");

    // A blank intersection in the narrow crop is not evidence of the
    // distance travelled. An unrelated pane below it cannot supply that proof.
    for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        ScrollStitcher narrow(axis);
        const Rect selection{0, 0, width, height};
        const auto feed = [&](int offset) {
            auto frame = scroll_fixture::article(width, height * 2, 923 + offset);
            std::copy_n(page.row(offset), width * height, frame.row(0));
            if (axis == ScrollAxis::Horizontal) frame = transpose(frame);
            return narrow.ingest_capture(std::move(frame), scroll_axes(selection, axis));
        };
        require(feed(0) == ScrollStep::Started && feed(60) == ScrollStep::Extended &&
                feed(182) == ScrollStep::LostOverlap, "lose the narrow selection across a blank seam");
        require(feed(242) == ScrollStep::LostOverlap && narrow.position() == 60 &&
                narrow.content_length() == 60 + height, "never infer a blank seam against conflicting context");
        require(feed(60) == ScrollStep::Revisited && narrow.position() == 60,
                "the original viewport remains available after a rejected blank seam");
    }

    // A fine mark at the right edge of the selection is still document content.
    page.row(200)[width - 1] = 0xff111111;
    ScrollStitcher marked;
    for (int offset : {0, 60, 182}) view(marked, page, offset);
    require(view(marked, page, 242) == ScrollStep::LostOverlap && marked.position() == 60,
            "the rightmost pixel breaks a purported solid overlap");

}

void verify_split_pages() {
    using namespace wsnip;
    constexpr int h = 260;
    Image source(width, 1600);
    for (int y = 0; y < source.height(); ++y)
        for (int x = 0; x < width; ++x)
            source.row(y)[x] = 0xff000000u | ((y * 15331u + x * 811u + x * y * 73u) & 0xffffffu);
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool above : {false, true}) {
        const auto turn = [axis](Image image) { return axis == ScrollAxis::Horizontal ? transpose(image) : std::move(image); };
        const auto frame = [&](int base, int offset) {
            const int first = above ? base - offset : offset;
            return turn(source.crop({0, first, width, first + h}));
        };
        ScrollStitcher st(axis);
        for (int x : {0, 80, 160}) st.ingest(frame(900, x));
        const auto before = st.finish();
        for (int x : {620, 690, 690}) st.ingest(frame(900, x));
        require(equal(st.finish(), before), "one unplaced step and duplicate frames are not a new segment");
        for (int x : {790, 900, 900}) st.ingest(frame(900, x));
        const auto split = turn(st.finish());
        const int line = above ? 540 : 420;
        require(split.height() == 962 && split.width() == width, "preserve both verified sections around the missing rows");
        for (int y = 0; y < split.height(); ++y) {
            const auto row = split.row(y);
            if (y == line || y == line + 1)
                require(std::all_of(row, row + width, [](auto p) { return p == 0xff808080u; }), "two grey rows mark the gap");
            else require(std::equal(row, row + width, source.row(y < line ? y : y + 198)), "preserve each disconnected pixel");
        }
        const auto preview = st.preview(width, 1500);
        require(preview.gap_count && equal(turn(preview.image), split) && scroll_axes(preview.viewport, axis).top == (above ? 0 : 702),
                "preview follows the detached tip and shows the exact output");
        auto separate = st;
        CheckedOutput batches;
        require(equal(turn(separate.take_output(&batches)), split) && separate.finish().empty() && !separate.can_undo(),
                "release disconnected strips only after copying their last row");
        require(st.undo() && equal(st.finish(), before), "undo the entire disconnected section in one step");
        require(equal(st.take_output(), before), "consume the restored page after undo");

        ScrollStitcher bridge(axis);
        for (int x : {0, 80, 160, 500, 570, 670, 780, 160}) bridge.ingest(frame(780, x));
        const auto saved = bridge.finish();
        require(turn(saved).height() == 962, "revisiting main rows preserves the detached section");
        auto damaged = turn(frame(780, 330));
        damaged.row(above ? 32 : 220)[104] ^= 0x00808080;
        bridge.ingest(turn(std::move(damaged)));
        require(equal(bridge.finish(), saved), "a bridge touching a changed row must not merge either side");
        require(bridge.ingest(frame(780, 330)) == ScrollStep::Extended && !bridge.preview(0, 0).gap_count,
                "bridge both sides without scrolling all the way to the far tip");
        require(equal(turn(bridge.finish()), source.crop({0, 0, width, 1040})), "bridge removes divider and all duplicate rows");
        require(bridge.ingest(frame(780, 780)) == ScrollStep::Revisited &&
                bridge.ingest(frame(780, 740)) == ScrollStep::Revisited,
                "history also tracks the reconnected strips");
        require(bridge.undo() && equal(turn(bridge.finish()), source.crop({0, above ? 620 : 0, width, above ? 1040 : 420})),
                "undoing the connection restores the original continuous part");

        ScrollStitcher limited(axis, 24000, 970ull * width);
        for (int x : {0, 80, 160, 620, 690, 790, 900, 0}) limited.ingest(frame(900, x + (above ? 0 : 200)));
        const auto bounded = limited.finish();
        require(turn(bounded).height() == 962 && limited.ingest(frame(900, above ? -70 : 130)) == ScrollStep::Limit &&
                equal(limited.finish(), bounded), "shared pixel cap protects both ends of an interrupted capture");
        require(equal(limited.take_output(), bounded) && limited.take_output().empty(),
                "the pixel limit must not disturb the final transfer");
        require(limited.ingest(frame(900, 0)) == ScrollStep::Started && equal(limited.take_output(), frame(900, 0)),
                "a consumed stitcher can capture another frame on the same axis");
    }
}

void verify_multiple_gaps() {
    constexpr int h = 260, base = 1600;
    Image source(width, 3500);
    for (int y = 0; y < source.height(); ++y)
        for (int x = 0; x < width; ++x)
            source.row(y)[x] = 0xff000000u | ((y * 15331u + x * 811u + x * y * 73u) & 0xffffffu);
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool above : {false, true}) {
        const auto turn = [axis](Image image) { return axis == ScrollAxis::Horizontal ? transpose(image) : std::move(image); };
        const auto frame = [&](int offset) {
            const int top = base + (above ? -offset : offset);
            return turn(source.crop({0, top, width, top + h}));
        };
        // Coordinates are viewport starts relative to the initial frame, increasing outwards.
        const auto expected = [&](std::initializer_list<std::pair<int, int>> ranges) {
            int length = -2;
            for (const auto& [start, last] : ranges) length += last - start + h + 2;
            Image result(width, length, 0xff808080u);
            int at = 0;
            for (const auto& [start, last] : ranges) {
                const int count = last - start + h;
                const int first = base + (above ? -last : start);
                const int dest = above ? length - at - count : at;
                for (int i = 0; i < count; ++i) std::copy_n(source.row(first + i), width, result.row(dest + i));
                at += count + 2;
            }
            return turn(std::move(result));
        };
        const auto populate = [&](ScrollStitcher& st) {
            for (int x : {0, 80, 160, 500, 570, 670, 780, 1120, 1190, 1190, 1290, 1400}) st.ingest(frame(x));
        };
        ScrollStitcher st(axis);
        populate(st);
        const auto split = expected({{0, 160}, {500, 780}, {1120, 1400}});
        const auto first = expected({{0, 160}, {500, 780}});
        const auto whole = expected({{0, 1400}});
        // When capture misses one refresh there can still be 50 exact rows
        // between consecutive observations on the far side of the jump.
        for (int omitted : {670, 1290}) {
            ScrollStitcher quick(axis);
            for (int x : {0, 80, 160, 500, 570, 670, 780, 1120, 1190, 1290, 1400}) {
                if (x == omitted) continue;
                quick.ingest(frame(x));
                quick.ingest(frame(x));
            }
            require(quick.preview(0, 0).gap_count == 2 && equal(quick.finish(), split),
                    "a skipped intermediate frame preserves both gaps and the exact separators");
            quick.ingest(frame(950));
            quick.ingest(frame(330));
            require(!quick.preview(0, 0).gap_count && equal(quick.finish(), whole),
                    "bridge both gaps after a skipped intermediate frame");
        }
        {
            // The first changed read can be half old. While following
            // a detached section the current screen is the unplaced
            // viewport, not the last frame in the original article.
            const Rect crop = scroll_axes({0, 30, width, h + 30}, axis);
            const auto display = [&](int pos) {
                Image out(width, h + 60, 0xff405762u);
                std::copy_n(source.row(base + (above ? -pos : pos)), width * h, out.row(30));
                return turn(std::move(out));
            };
            ScrollStitcher moving(axis);
            auto previous = display(0);
            moving.observe_capture(previous, crop, true, previous.bounds());
            for (int pos : {80, 160, 500, 570, 780, 1120, 1190, 1400, 330, 950}) {
                const auto current = display(pos);
                auto split_read = current;
                std::copy_n(previous.row(0), previous.pixels().size() / 2, split_read.row(0));
                require(!moving.needs_border_resample(previous, crop, true),
                        "do not consume a new wheel gesture on the unchanged detached viewport");
                require(moving.needs_border_resample(split_read, crop, true),
                        "recheck a partially repainted viewport before confirming another gap");
                moving.observe_capture(current, crop, true, current.bounds());
                if (pos == 1400)
                    require(moving.preview(0, 0).gap_count == 2 && equal(moving.finish(), split),
                            "preserve both gaps when both intermediate frames are missing");
                previous = current;
            }
            require(!moving.preview(0, 0).gap_count && equal(moving.finish(), whole),
                    "restore the original page from both bridges after a mixed read");
        }
        for (bool damage : {false, true}) {
            ScrollStitcher unsafe(axis);
            for (int x : {0, 80, 160, 500, 570}) unsafe.ingest(frame(x));
            auto bad = turn(frame(damage ? 780 : 810));
            if (damage) bad.row(above ? h - 1 : 0)[width - 1] ^= 1;
            unsafe.ingest(turn(std::move(bad)));
            require(!unsafe.preview(0, 0).gap_count && equal(unsafe.finish(), expected({{0, 160}})),
                    "short or damaged overlaps cannot confirm a new section");
        }
        const auto preview = st.preview(width, 2500);
        require(equal(st.finish(), split) && equal(preview.image, split) && preview.gap_count == 2 &&
                scroll_axes(preview.viewport, axis).top == (above ? 0 : 1244),
                "two jumps preserve all three sections and locate the outermost viewport");
        auto back = st;
        require(back.undo() && equal(back.finish(), first) && back.undo() && equal(back.finish(), expected({{0, 160}})),
                "undo drops one confirmed part at a time");
        for (int y : {18, 232}) {
            auto damaged = turn(frame(950));
            damaged.row(y)[width - 1] ^= 1u;
            st.ingest(turn(std::move(damaged)));
            require(equal(st.finish(), split), "a single different pixel on either side blocks an outer bridge");
        }
        auto inside = st;
        inside.ingest(frame(330));
        require(equal(inside.finish(), expected({{0, 780}, {1120, 1400}})) && inside.preview(0, 0).gap_count,
                "closing the first gap preserves the far section");
        inside.ingest(frame(950));
        require(equal(inside.finish(), whole) && !inside.preview(0, 0).gap_count, "fill both gaps from the inside out");

        st.ingest(frame(950));
        const auto joined = expected({{0, 160}, {500, 1400}});
        const auto focused = st.preview(width, 2500);
        require(equal(st.finish(), joined) && equal(focused.image, joined) && focused.gap_count == 1 &&
                scroll_axes(focused.viewport, axis).top == (above ? 450 : 872), "close just the outer gap and show its bridge");
        auto transfer = st;
        CheckedOutput batches;
        require(equal(transfer.take_output(&batches), joined), "release disconnected and joined strips during export");
        auto removed = st;
        require(removed.undo() && equal(removed.finish(), first), "undo after an outer bridge leaves the inner part intact");
        st.ingest(frame(330));
        require(equal(st.finish(), whole) && !st.preview(0, 0).gap_count, "fill both gaps from the outside in");
        require(st.undo() && equal(st.finish(), expected({{0, 160}})), "undo a single connection with multiple followers");

        ScrollStitcher capped(axis, 24000, 1504ull * width);
        populate(capped);
        require(capped.ingest(frame(950)) == ScrollStep::Limit && equal(capped.finish(), split),
                "all fragments and bridges share one pixel limit");
        ScrollStitcher resumed(axis);
        populate(resumed);
        for (int x : {500, 570, 670, 780, 1120, 1190, 1290, 1400, 160, 1400, 1490}) resumed.ingest(frame(x));
        require(equal(resumed.finish(), expected({{0, 160}, {500, 780}, {1120, 1490}})),
                "backtracking cannot duplicate fragments and an exact tip can resume");
        ScrollStitcher wide(axis);
        for (int x : {0, 80, 160, 500, 570, 670, 780, 1300, 1370, 1470, 1580, 911}) wide.ingest(frame(x));
        require(equal(wide.finish(), expected({{0, 160}, {500, 911}, {1300, 1580}})),
                "a partial step from a middle section cannot erase the gap");
        for (int x : {1100, 330}) wide.ingest(frame(x));
        require(equal(wide.take_output(), expected({{0, 1580}})), "several steps fill a gap wider than a bridge viewport");

        for (int jump : {262, 248}) {
            // A narrow overlap consisting only of blank rows cannot establish a
            // position. A later bridge provides distinctive rows on each side.
            if (jump < h) {
                const int start = base + (above ? -780 : 780 + jump);
                for (int y = start; y < start + h - jump; ++y) std::fill_n(source.row(y), width, paper);
            }
            ScrollStitcher short_gap(axis);
            for (int x : {0, 80, 160, 500, 570, 670, 780, 780 + jump, 850 + jump, 950 + jump, 1060 + jump})
                short_gap.ingest(frame(x));
            const auto revision = short_gap.fragment_revision();
            const auto before = short_gap.output_size();
            require(short_gap.preview(0, 0).gap_count == 2, "both barriers are visible before the short bridge");
            short_gap.ingest(frame(780 + jump / 2));
            require(short_gap.fragment_revision() != revision && short_gap.preview(0, 0).gap_count == 1 &&
                    (jump != 262 || before == short_gap.output_size()), "replacing a divider by two real rows must refresh the preview");
            auto copy = short_gap;
            CheckedOutput tiles;
            require(equal(copy.take_output(&tiles), expected({{0, 160}, {500, 1060 + jump}})),
                    "trim only shared blank pixels during batched export");
            short_gap.ingest(frame(330));
            require(equal(short_gap.take_output(), expected({{0, 1060 + jump}})), "move correctly trimmed strips into the main page");
        }
        ScrollStitcher both(axis);
        for (int x : {0, 80, 160, 500, 570, 670, 780, 160, 80, 0, -80, -160, -500, -570, -670, -780}) both.ingest(frame(x));
        require(equal(both.finish(), expected({{-780, -500}, {-160, 160}, {500, 780}})), "separate gaps at both ends");
        auto undo = both;
        require(undo.undo() && equal(undo.finish(), expected({{-160, 160}, {500, 780}})) &&
                undo.undo() && equal(undo.finish(), expected({{-160, 160}})), "undo in confirmation order across both ends");
        both.ingest(frame(330));
        require(equal(both.finish(), expected({{-780, -500}, {-160, 780}})), "connect the end away from the main viewport");
        both.ingest(frame(-330));
        require(equal(both.take_output(), expected({{-780, 780}})), "reconnect opposite ends without duplicating any rows");
    }
}

void verify_split_boundaries() {
    const auto page = scroll_fixture::article(width, 1280, 1111);
    const auto frame = [&](int pos) {
        auto result = page.crop({0, pos, width, pos + 260});
        for (int y = 0; y < 260; ++y) {
            if (y >= 26 && y < 236) std::copy_n(page.row(pos + y - 26), width, result.row(y));
            else for (int x = 0; x < width; ++x) result.row(y)[x] =
                0xff000000u | ((x * 7 + y * 19) & 0xffu) * 0x010101u;
        }
        return result;
    };
    ScrollStitcher rails;
    for (int pos : {0, 60, 120, 440, 510, 580, 650}) rails.ingest(frame(pos));
    const auto output = rails.finish();
    const auto outer = frame(0);
    require(output.height() == 802 && equal(output.crop({0, 0, width, 26}), outer.crop({0, 0, width, 26})) &&
            equal(output.crop({0, 778, width, 802}), outer.crop({0, 236, width, 260})) &&
            equal(output.crop({0, 26, width, 356}), page.crop({0, 0, width, 330})) &&
            equal(output.crop({0, 358, width, 778}), page.crop({0, 440, width, 860})),
            "the omitted middle never repeats fixed headers and footers");

    // Three lines of print in each overlap, separated by broad margins and whitespace.
    Image list(width, 1280, paper);
    for (int i = 0; i < 32; ++i) for (int y = 0; y < 10; ++y) {
        auto row = list.row(40 * i + 15 + y);
        for (int x = 78; x < 219; ++x)
            if (((x * 173 + y * 71 + i * 249) ^ (x * 29 + i * 139)) % 7 < 3) row[x] = 0xff131313;
    }
    for (bool above : {false, true}) {
        ScrollStitcher sparse;
        for (int pos : {0, 120, 240, 640, 800, 960}) {
            const int start = above ? 960 - pos : pos;
            sparse.ingest(list.crop({0, start, width, start + 320}));
        }
        const auto before = sparse.finish();
        require(sparse.preview(0, 0).gap_count && before.height() == 1202, "retain both parts of a sparse list");
        const int pos = above ? 520 : 440;
        auto bridge = list.crop({0, pos, width, pos + 320});
        auto conflict = bridge;
        for (int y = 0; y < 10; ++y) std::fill_n(conflict.row((above ? 15 : 215) + y) + 78, 160, 0xff555555);
        sparse.ingest(std::move(conflict));
        require(equal(before, sparse.finish()), "a changed line in the sparse overlap blocks the whole bridge");
        sparse.ingest(std::move(bridge));
        require(equal(list, sparse.finish()), "a narrow list bridges through both short overlaps");
    }

    ScrollStitcher periodic;
    for (int x : {0, 60, 120}) periodic.ingest(page.crop({0, x, width, x + 260}));
    const auto known = periodic.finish();
    for (int shift : {0, 70, 145, 230}) {
        Image repeated(width, 260);
        for (int y = 0; y < 260; ++y) std::copy_n(page.row(820 + (y + shift) % 40), width, repeated.row(y));
        periodic.ingest(std::move(repeated));
    }
    require(!periodic.preview(0, 0).gap_count && equal(known, periodic.finish()), "repeating rows cannot create a second section");
}
