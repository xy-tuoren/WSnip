#include "core/scroll_motion.hpp"
#include "core/scroll_stitcher.hpp"
#include "scroll_edge_fixture.hpp"
#include "scroll_footer_fixture.hpp"
#include "scroll_gutter_fixture.hpp"
#include "scroll_repaint_fixture.hpp"
#include "scroll_sticky_directory_fixture.hpp"
#include "scroll_stopping_sidebar_fixture.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace wsnip;
using namespace wsnip::scroll_detail;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

// A short strip next to a plain title bar can move completely out of
// view. Sparse labels in the bars have few distinct row transitions.
void short_strip_between_bars() {
    const scroll_fixture::RepaintPage page;
    constexpr int w = page.w, head = page.top, first = page.start;
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool reverse : {false, true}) {
        const auto orient = [=](Image image) { return axis == ScrollAxis::Horizontal ? transpose(image) : std::move(image); };
        for (auto [top, step] : {std::pair{72, 100}, {154, 200}, {214, 300}, {406, 100}}) {
            const Rect box{0, top, w, top + 84};
            const auto selected = scroll_axes(box, axis);
            auto a = page.frame(0), b = page.frame(step);
            if (reverse) std::swap(a, b);
            ScrollStitcher stitch(axis);
            check(stitch.ingest_capture(orient(a), selected) == ScrollStep::Started, "start between the fixed bars");
            auto dirty = b;
            dirty.row(head + 30 + (reverse ? step : 0))[100] ^= 1u;
            check(stitch.ingest_capture(orient(std::move(dirty)), selected) == ScrollStep::LostOverlap &&
                  stitch.position() == 0, "reject a changed pixel in the shared article");
            check(stitch.ingest_capture(orient(b), selected) == ScrollStep::Extended &&
                  stitch.position() == (reverse ? -step : step), "bridge the short strip between sparse toolbars");
            const auto expected = orient(page.text.crop({0, first + top - head, w, first + box.bottom - head + step}));
            check(std::ranges::equal(stitch.finish().pixels(), expected.pixels()), "exclude both bars from the splice");
            check(stitch.undo() && stitch.position() == 0 &&
                  std::ranges::equal(stitch.finish().pixels(), orient(a.crop(box)).pixels()), "undo the full gap");
        }
    }
}

void stopping_sidebar_with_footer() {
    using Page = scroll_fixture::StoppingSidebar;
    for (bool glass : {false, true}) for (bool left : {false, true}) {
        const Page page(glass, left);
        for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
            ScrollStitcher stitch(axis);
            const auto orient = [=](Image image) { return axis == ScrollAxis::Horizontal ? transpose(image) : std::move(image); };
            const auto feed = [&](int position) {
                auto frame = orient(page.frame(position));
                const auto box = frame.bounds();
                return stitch.ingest_capture(std::move(frame), box);
            };
            const auto verify = [&](int last) {
                const auto original = orient(page.expected(0, last));
                const auto preview = stitch.preview(Page::width, Page::height + last);
                check(!preview.gap_count && preview.image.bounds() == original.bounds() &&
                      std::ranges::equal(preview.image.pixels(), original.pixels()), "keep the complete last menu label in preview");
                const auto output = stitch.finish();
                check(output.bounds() == original.bounds() && std::ranges::equal(output.pixels(), original.pixels()),
                      "export a single directory above the original footer without repeating the toolbar");
            };
            check(feed(0) == ScrollStep::Started && feed(page.before) == ScrollStep::Extended, "establish the footer");
            verify(page.before);
            const auto transition = feed(page.crossing);
            if (glass) {
                check(transition == ScrollStep::LostOverlap && stitch.position() == page.before,
                      "do not use the first translucent header as a position");
                verify(page.before);
            } else {
                check(transition == ScrollStep::Extended && stitch.position() == page.crossing, "use the opaque divider");
            }
            check(feed(page.settled) == ScrollStep::Extended && stitch.position() == page.settled, "resolve the partial step");
            verify(page.settled);
            check(feed(320) == ScrollStep::Extended && feed(page.end) == ScrollStep::Extended, "continue below the menu");
            for (int pos : {page.settled, page.crossing, page.settled, page.end}) {
                check(feed(pos) == ScrollStep::Revisited && stitch.position() == pos, "revisit through the pinned navigation");
                verify(page.end);
            }
            for (int pos : {320, page.settled}) {
                check(stitch.undo() && stitch.position() == pos, "restore the last visible strip");
                verify(pos);
            }
            check(feed(320) == ScrollStep::Extended && stitch.position() == 320, "resume below the toolbar after undo");
            verify(320);
            if (glass) {
                check(stitch.undo() && stitch.undo() && stitch.position() == page.crossing, "undo back to the recovered frame");
                verify(page.crossing);
                check(stitch.undo() && stitch.position() == page.before, "undo before the directory stopped");
                verify(page.before);
            }
        }
    }
}

void disputed_sidebar() {
    const scroll_fixture::StoppingSidebar page(true, false);
    auto before = page.frame(page.before);
    auto pending = page.frame(page.crossing);
    auto current = page.frame(page.settled);
    const auto stable = match(Frame(pending), Frame(current), {0, page.footer}, page.before, false);
    check(stable && stopping_sidebar(before, pending, current, *stable), "verify a stopped directory");
    const auto reject = [&](Image& image, int x, int y) {
        image.row(y)[x] ^= 0x40u;
        check(!stopping_sidebar(before, pending, current, *stable), "refuse a disputed pixel in a confirmed join");
        image.row(y)[x] ^= 0x40u;
    };
    reject(current, page.rail + 3, page.bar + 1);
    reject(current, 0, page.height - page.footer);
    reject(pending, 35, page.height - page.footer - 1);
    reject(before, 185, page.height - page.footer - 1);
    auto stationary = pending;
    for (int y = page.bar; y < page.height - page.footer; ++y)
        std::copy_n(before.row(y), page.rail, stationary.row(y));
    check(!stopping_sidebar(before, stationary, current, *stable), "a moving sidebar alone cannot advance the article");

    ScrollStitcher limited(ScrollAxis::Vertical, page.height + page.settled - 1);
    for (int pos : {0, page.before, page.crossing}) limited.ingest(page.frame(pos));
    const auto saved = limited.finish();
    check(limited.ingest(page.frame(page.settled)) == ScrollStep::Limit && limited.position() == page.before &&
          std::ranges::equal(limited.finish().pixels(), saved.pixels()), "enforce the length limit before either strip is written");
}

void shadow_below_fixed_header() {
    using Page = scroll_fixture::FadingHeaderPage;
    constexpr int w = Page::width, h = Page::height, bar = Page::bar, shade = Page::shade, start = Page::start;
    for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (const int sign : {-1, 1}) {
        const Page page(sign);
        const auto orient = [=](Image image) { return axis == ScrollAxis::Horizontal ? transpose(image) : std::move(image); };
        const auto view = [&](int offset) { return page.frame(offset); };
        const auto expected = [&](int offset) { return orient(page.expected(offset, start)); };
        ScrollStitcher stitch(axis);
        const auto add = [&](int offset) {
            auto image = orient(view(offset));
            const auto region = image.bounds();
            return stitch.ingest_capture(std::move(image), region);
        };
        const auto verify = [&](int offset) {
            const auto original = expected(offset);
            check(stitch.position() == offset - start, "exact position through a fading header edge");
            check(std::ranges::equal(stitch.finish().pixels(), original.pixels()),
                  "only the first visible header casts a shadow on the exported article");
            check(std::ranges::equal(stitch.preview(w, h + start - offset).image.pixels(), original.pixels()),
                  "the shadow is removed from the same page rows in preview");
        };
        const Frame lower(view(180)), upper(view(110));
        const auto step = match(lower, upper, {bar, 0}, -92, false);
        check(step && step->displacement == -70 && step->incoming_top == bar + shade,
              "the body alone would discard the shaded rows");
        const auto patch = revealed_header_rows(lower, upper, *step, {});
        check(patch == Rect{0, bar + 70, w, bar + 70 + shade}, "repair the old bar in incoming coordinates");
        // A tiny residual tint may be restored after a normal body
        // match, but it cannot resolve an uncertain first visible row.
        auto faint = view(180);
        for (int y = bar; y < bar + shade; ++y) {
            std::copy_n(upper.image.row(70 + y), w, faint.row(y));
            if (y >= bar + shade - 3)
                for (int x = 0; x < (y == bar + shade - 3 ? 1 : w / 2); ++x)
                    faint.row(y)[x] += sign * 0x010101;
        }
        const Frame residual(std::move(faint));
        auto visible = *step;
        visible.incoming_top = visible.overlap_top = 0;
        check(revealed_header_rows(residual, upper, *step, {}).empty() &&
              revealed_header_rows(residual, upper, visible, {}) == patch,
              "two broad tinted rows need an independently verified join");
        for (int error = 0; error < 6; ++error) {
            auto damaged = view(110);
            auto& pixel = damaged.row(bar + 70 + 2)[w / 2];
            switch (error) {
            case 0: pixel ^= 0x40u; break;
            case 1: pixel ^= 0x01000000u; break;
            case 2: pixel = lower.image.row(bar + 2)[w / 2] + sign; break;
            case 3: damaged.row(bar + 70 + 11)[w / 2] -= sign; break;
            case 4:
                for (int y = bar; y < bar + 7; ++y) std::fill_n(damaged.row(y), w, 0xfffafafau);
                break;
            case 5:
                for (int y = bar + 70 + 28; y < h; ++y) std::fill_n(damaged.row(y), w, 0xfffefefeu);
                break;
            }
            check(revealed_header_rows(lower, Frame(damaged), *step, {}).empty(),
                  "reject changed text, alpha, reversed tint, a solid bar or a missing article");
            if (error != 0 && error != 4) continue;
            ScrollStitcher rejected(axis);
            const auto ingest = [&](Image pixels) {
                auto source = orient(std::move(pixels));
                const auto region = source.bounds();
                return rejected.ingest_capture(std::move(source), region);
            };
            ingest(view(start));
            check(ingest(view(180)) == ScrollStep::Extended, "lock the old toolbar");
            const auto prior = rejected.finish();
            check(ingest(std::move(damaged)) == ScrollStep::LostOverlap &&
                  std::ranges::equal(rejected.finish().pixels(), prior.pixels()), "a real obstruction keeps the old image intact");
            check(ingest(view(180)) == ScrollStep::Revisited && ingest(view(110)) == ScrollStep::Extended &&
                  std::ranges::equal(rejected.finish().pixels(), expected(110).pixels()),
                  "a verified return to the article restores normal prepending");
        }
        check(add(start) == ScrollStep::Started, "start below an unshaded bar");
        for (int offset : Page::offsets) {
            check(add(offset) == ScrollStep::Extended, "prepend a viewport past the faint toolbar shadow");
            verify(offset);
        }
        auto consuming = stitch;
        check(std::ranges::equal(consuming.take_output().pixels(), expected(0).pixels()),
              "dropping reverse history leaves the repaired article intact");
        for (int offset : {14, 101, 110, 180, start}) {
            check(stitch.undo(), "undo a full viewport prepend");
            verify(offset);
        }
    }
}

void shadow_outside_selection() {
    constexpr int w = 320, h = 520, step = 244, bar = 46;
    for (bool bottom : {false, true}) for (int length : {5, 7, 8, 9}) {
        auto page = scroll_fixture::test_texture(w, h + step);
        const Rect crop = bottom ? Rect{0, h - 148, w, h - 58} : Rect{0, 58, w, 148};
        const auto index = [=](int i) { return bottom ? h - 1 - i : i; };
        for (int offset : {0, step}) for (int y = bar; y < bar + 10; ++y)
            std::fill_n(page.row(index(y) + offset), w, 0xff25282au);
        const auto paint = [&](int offset, int fault) {
            auto frame = page.crop({0, offset, w, h + offset});
            for (int i = 0; i < bar; ++i) {
                auto* row = frame.row(index(i));
                if (i < bar - length - 1) std::fill_n(row, w, offset ? 0xff123445u : 0xff432110u);
                else if (i == bar - length - 1) std::fill_n(row, w, fault == 2 ? 0xff28292au : 0xff232729u);
                else {
                    std::fill_n(row, w, 0xff242729u);
                    std::fill_n(row, 2 * (i - bar + length), 0xff25282au);
                    if (fault == 1 && offset && i == bar - 3) row[65] ^= 1u;
                    if (fault == 3) std::fill_n(row, w / 4, 0xff25282au);
                }
            }
            return frame;
        };
        for (int fault : {0, 1, 2, 3}) {
            const bool valid = length <= 8 && !fault;
            auto a = paint(0, fault), b = paint(step, fault);
            const int measured = outer_bar(a, b, {}, {}, 58, bottom);
            if ((measured == bar) != valid) throw std::runtime_error("shade " + std::to_string(length) +
                " fault " + std::to_string(fault) + " detected " + std::to_string(measured));
            ScrollStitcher stitch;
            stitch.ingest_capture(std::move(a), crop);
            const auto status = stitch.ingest_capture(std::move(b), crop);
            if (!valid) {
                check(status == ScrollStep::LostOverlap && !stitch.can_undo(), "reject a shadow with conflicting pixels");
                continue;
            }
            const auto expected = page.crop({0, crop.top, w, crop.bottom + step});
            check(status == ScrollStep::Extended && std::ranges::equal(stitch.finish().pixels(), expected.pixels()),
                  "export only the unshaded original article");
        }
    }
}

void article_rounding() {
    constexpr int step = 140, width = 320, height = 520;
    const auto page = scroll_fixture::test_texture(width, height + step);
    const auto a = page.crop({0, 0, width, height});
    const Rect overlap{72, 220, width, 474};
    for (int fault : {0, 1, 2, 3, 4, 5}) {
        auto b = page.crop({0, step, width, height + step});
        auto before = a;
        for (int i = 0; i < (fault == 1 ? 1 : 24); ++i) {
            const int x = 98 + 8 * (i % 6), y = 128 + 7 * (i / 6);
            if (fault == 4) for (int j = -1; j <= 1; ++j) {
                std::fill_n(before.row(y + step + j) + x - 1, 3, 0xff838383u);
                std::fill_n(b.row(y + j) + x - 1, 3, 0xff838383u);
            }
            before.row(y + step)[x] = 0xff838383u;
            b.row(y)[x] = (i % 2 && fault != 2) ? 0xff838384u : 0xff838382u;
        }
        if (fault == 3) b.row(128)[98] = 0xff838385u;
        if (fault == 5) b.row(128)[98] ^= 0x01000000u;
        check(rounded_article(before, b, overlap, step) == !fault,
              "require balanced one-level changes on verified high-contrast edges");
    }
}
void rounded_gap() {
    for (const bool right : {false, true}) for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        const scroll_fixture::RoundedArticle page{right};
        const auto orient = [=](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
        const auto crop = scroll_axes(page.crop, axis);
        ScrollStitcher stitch(axis);
        for (int pos : {0, 104}) stitch.ingest_capture(orient(page.frame(pos)), crop);
        check(stitch.position() == 104, "confirm the fixed menu before the text rounds");
        const auto before = stitch.finish();
        auto bad = page.frame(page.end);
        bad.row(185)[118] ^= 0x10u;
        check(stitch.ingest_capture(orient(std::move(bad)), crop) == ScrollStep::LostOverlap &&
              std::ranges::equal(stitch.finish().pixels(), before.pixels()), "preserve the old capture after one conflicting edge");
        const auto status = stitch.ingest_capture(orient(page.frame(page.end)), crop);
        const auto expected = page.expected(0, page.end);
        check(status == ScrollStep::Extended && stitch.position() == page.end &&
              std::ranges::equal(orient(stitch.finish()).pixels(), expected.pixels()), "keep the original glyphs in the gap");
        check(stitch.undo() && std::ranges::equal(stitch.finish().pixels(), before.pixels()), "undo a rounded edge crossing");
    }
}
void card_edges() {
    for (bool right : {false, true}) {
        const scroll_fixture::CardEdgeArticle page{right};
        constexpr int step = page.end - 104;
        const int left = right ? 0 : page.page.edge;
        const Rect overlap{left, page.crop.top, left + page.width - page.page.edge, page.crop.bottom + step};
        auto a = page.frame(104), b = page.frame(page.end);
        for (bool reverse : {false, true}) {
            if (reverse) for (auto* image : {&a, &b}) for (int y = 0; y < page.height / 2; ++y)
                std::swap_ranges(image->row(y), image->row(y) + page.width, image->row(page.height - 1 - y));
            const auto index = [&](int y) { return reverse ? page.height - 1 - y - step : y; };
            // Keep the same overlap after exchanging the two captures.
            const auto& upper = reverse ? b : a;
            const auto& lower = reverse ? a : b;
            for (int fault : {0, 1, 2, 3, 4, 5}) {
                auto bad = lower;
                if (fault == 1) bad.row(index(page.crop.top - 1))[left + 12] ^= 1u;
                if (fault == 2) bad.row(index(page.crop.bottom - 18))[left + 16] ^= 0x01000000u;
                if (fault == 3) bad.row(index(page.crop.bottom - 18))[left + 16] = 0xff010101u;
                if (fault == 4) bad.row(index(page.crop.bottom - 12))[left + 100] ^= 1u;
                if (fault == 5) for (int y = page.crop.bottom - 18; y < page.crop.bottom - 11; ++y)
                    std::copy_n(upper.row(index(y) + step) + left, 48, bad.row(index(y)) + left);
                check(rasterized_article_ends(upper, bad, overlap, step, page.crop) == !fault,
                      "require both corners, neighboring colors and intact seams");
            }
        }
        for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
            const auto orient = [=](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
            const auto crop = scroll_axes(page.crop, axis);
            ScrollStitcher stitch(axis);
            for (int pos : {0, 104}) stitch.ingest_capture(orient(page.frame(pos)), crop);
            const auto saved = stitch.finish();
            auto bad = page.frame(page.end);
            bad.row(page.crop.top - 1)[left + 12] ^= 1u;
            check(stitch.ingest_capture(orient(std::move(bad)), crop) == ScrollStep::LostOverlap &&
                  std::ranges::equal(stitch.finish().pixels(), saved.pixels()), "a gap with an extra changed pixel remains unresolved");
            stitch.ingest_capture(orient(page.frame(page.end)), crop);
            const auto expected = page.expected(0, page.end);
            check(stitch.position() == page.end && std::ranges::equal(orient(stitch.finish()).pixels(), expected.pixels()),
                  "draw original pixels past the seam with the new card corners");
            check(stitch.undo() && std::ranges::equal(stitch.finish().pixels(), saved.pixels()), "undo the card edges");
        }
    }
}
void mirrored_edges() {
    for (bool right : {false, true}) {
        const scroll_fixture::CardEdgeArticle page{right, true};
        const auto a = page.frame(104);
        const int left = right ? 0 : page.page.edge;
        constexpr int step = page.end - 104;
        const Rect overlap{left, page.crop.top, left + page.width - page.page.edge, page.crop.bottom + step};
        for (int fault : {0, 1, 2, 3, 4}) {
            auto b = page.frame(page.end);
            auto* line = b.row(page.crop.bottom - 42);
            if (fault == 1) line[left + 19] ^= 1u;
            if (fault == 2) line[left + 19] = 0xff808080u;
            if (fault == 3) line[left + 19] = line[overlap.right - 19] = 0xff9a9a9au;
            if (fault == 4) line[left + 21] ^= 1u;
            check(rasterized_article_ends(a, b, overlap, step, page.crop) == !fault,
                  "require a complete mirrored pair, consistent coverage and no extra pixels");
        }
        ScrollStitcher stitch;
        for (int pos : page.offsets) stitch.ingest_capture(page.frame(pos), page.crop);
        const auto expected = page.expected(0, page.end);
        check(stitch.position() == page.end && std::ranges::equal(stitch.finish().pixels(), expected.pixels()),
              "keep both original mirrored corners");
    }
}

void shadow_fling() {
    for (bool right : {false, true}) {
        const scroll_fixture::ShadowFlingPage page{right};
        const auto a = page.frame(page.middle), b = page.frame(page.end);
        const auto crop = page.crop;
        const auto mask = right ? PanelInsets{0, page.menu} : PanelInsets{page.menu, 0};
        const auto x = [&](int i) { return right ? page.width - 1 - i : i; };
        for (const bool reverse : {false, true}) {
            const auto& first = reverse ? b : a;
            const auto& last = reverse ? a : b;
            const auto motion = measure_motion(first, last, crop);
            check(motion.dy == (reverse ? -page.jump : page.jump), "measure the jump between two separated crops");
            for (int fault : {0, 1, 2, 3, 4, 5}) {
                auto changed = last;
                if (fault == 1) changed.row(page.bar + 6 + (reverse ? page.jump : 0))[x(110)] ^= 0x40u;
                if (fault == 2) changed.row(180)[x(50)] ^= 1u;
                if (fault == 3) changed.row((reverse ? page.height : page.height - page.jump) - 1)[x(100)] ^= 1u;
                if (fault == 4) std::fill_n(changed.row(page.bar - 2), page.width, 0xff3a4145u);
                if (fault == 5) changed.row(reverse ? 460 : 132)[x(270)] ^= 1u;
                const auto result = past_shaded_bar({first, crop}, changed, motion, mask);
                if (result.has_value() != !fault) throw std::runtime_error("shadow jump fault " +
                    std::to_string(fault) + (right ? " right" : " left") + (reverse ? " up" : " down"));
            }
        }
        for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
            const auto orient = [=](Image frame) { return axis == ScrollAxis::Vertical ? std::move(frame) : transpose(frame); };
            ScrollStitcher stitch(axis);
            const auto selected = scroll_axes(crop, axis);
            stitch.ingest_capture(orient(page.frame(0)), selected);
            stitch.ingest_capture(orient(a), selected);
            check(stitch.position() == page.middle, "establish the original directory before the long jump");
            const auto saved = stitch.finish();
            stitch.ingest_capture(orient(b), selected);
            check(stitch.position() == page.end, "continue past the shaded rule outside both selections");
            const auto expected = page.expected(0, page.end);
            check(std::ranges::equal(orient(stitch.finish()).pixels(), expected.pixels()), "never print the toolbar shadow");
            check(stitch.undo() && std::ranges::equal(stitch.finish().pixels(), saved.pixels()), "undo the shadow crossing");
        }
    }
}

// These pairs model a desktop refresh which crosses the selection
// while Auto is moving. Both rims can be newer than the center.
void paired_rim_repaint() {
    const scroll_fixture::RepaintPage page;
    for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        const auto orient = [=](Image im) { return axis == ScrollAxis::Horizontal ? transpose(im) : std::move(im); };
        const auto selected = scroll_axes(page.crop, axis);
        for (const auto& [prior, center, border] : {std::array{12, 17, 22}, std::array{69, 74, 79},
                                                  std::array{119, 123, 127}, std::array{235, 239, 243}}) {
            ScrollStitcher stitch(axis);
            const auto feed = [&](int pos) { stitch.observe_capture(orient(page.frame(pos)), selected, true); };
            for (int i = 0; i < prior; i += std::min(45, prior / 2)) feed(i);
            feed(prior);
            for (int sides : {0, 6}) {
                const auto split = orient(page.outline(center, border, sides));
                check(stitch.needs_border_resample(split, selected) && stitch.mixed_scroll_positions(split, selected),
                      "request a complete refresh even if the two rims are both newer than the article");
            }
            for (int i = border; i < page.end; i += 40) feed(i);
            feed(page.end);
            const auto mark = stitch.edge_mark(ScrollEdge::End);
            check(mark && stitch.confirm_edge(*mark) && std::ranges::equal(stitch.finish().pixels(), orient(page.expected()).pixels()),
                  "the later coherent sample must preserve all rows at both sides of the crop");
        }
    }
}

void footer_during_manual_repaint() {
    const scroll_fixture::LateFooterPage page{true, false};
    const auto view = [&](int pos) { return page.frame(pos, pos >= page.first && pos < 550); };
    const Rect box{0, 0, page.w, page.h};
    ScrollStitcher stitch;
    int last = 0;
    stitch.observe_capture(view(0), box, true);
    for (int pos : {96, 192, 332, 408, 451, 512, 567}) {
        auto before = view(last);
        auto after = view(pos);
        auto split = after;
        std::copy_n(before.row(481), page.w * (page.h - 481), split.row(481));
        if (!std::ranges::equal(split.pixels(), before.pixels()))
            check(stitch.needs_border_resample(split, box, true), "verify the first manual frame before adding a footer");
        check(!stitch.needs_border_resample(before, box, true), "an untouched viewport is not the first changed frame");
        stitch.observe_capture(std::move(after), box, true);
        last = pos;
    }
    const auto expected = page.expected(last, false);
    check(std::ranges::equal(stitch.finish().pixels(), expected.pixels()),
          "the restored footer area contains all of the last paragraph");

    // A shallow selection relies on rows outside the crop both to
    // align the next step and to supply the final rows on export.
    const Rect strip{0, 214, page.w, 298};
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        const auto orient = [axis](Image im) { return axis == ScrollAxis::Horizontal ? transpose(im) : std::move(im); };
        const auto selected = scroll_axes(strip, axis);
        ScrollStitcher narrow(axis);
        auto start = view(0);
        auto changed = view(96);
        std::copy_n(start.row(398), page.w * (page.h - 398), changed.row(398));
        narrow.ingest_capture(orient(start), selected);
        check(!narrow.needs_border_resample(orient(start), selected, true) &&
              narrow.needs_border_resample(orient(changed), selected, true),
              "reread the first changed narrow selection before using its still-repainting margins");
    }
}

void scan_during_rebound() {
    using Check = ScrollStitcher::EdgeCheck;
    for (bool menus : {false, true}) for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        scroll_fixture::LateFooterPage page{true, menus};
        std::fill(page.page.row(512 + page.edge), page.page.row(512 + page.h + 32), page.paper);
        const auto orient = [=](Image im) { return axis == ScrollAxis::Horizontal ? transpose(im) : std::move(im); };
        const auto view = [&](int pos) { return orient(page.frame(pos, pos >= page.first)); };
        const auto box = scroll_axes({0, 0, page.w, page.h}, axis);
        for (int fixed : {0, 1}) {
            auto partly_still = view(fixed ? 520 : 512);
            const auto first = view(fixed ? 512 : 520);
            std::copy_n(first.row(0), box.width() * box.height() / 2, partly_still.row(0));
            ScrollStitcher stitch(axis);
            for (int pos : {0, 96, 192, 332, 408, 512}) stitch.observe_capture(view(pos), box, true);
            check(!stitch.mixed_scroll_positions(partly_still, box), "a sticky region alone cannot veto a capture");
            check(!stitch.uncertain_edge_frame(partly_still, box), "ordinary sticky content has no edge delay");
            check(stitch.begin_edge_push(ScrollEdge::End), "start a whole-window edge check");
            const auto clean = view(520);
            check(!stitch.uncertain_edge_frame(clean, box), "skip the extra check for a fully drawn frame");
            check(stitch.uncertain_edge_frame(partly_still, box), "recheck a stationary half during an edge push");
            auto tile = view(532);
            const auto old = view(512);
            for (int y = 186; y < 250; ++y) std::copy_n(old.row(y) + 131, 42, tile.row(y) + 131);
            check(stitch.uncertain_edge_frame(tile, box), "do not stitch a stale tile straight into the article");
            stitch.cancel_edge_push();
            check(!stitch.uncertain_edge_frame(tile, box), "release the extra check on cancellation");
        }
        for (bool peak : {true, false}) {
            ScrollStitcher stitch(axis);
            const auto feed = [&](int pos) { stitch.observe_capture(view(pos), box, true); };
            for (int pos : {0, 96, page.before, page.first, 408, 512}) feed(pos);
            check(stitch.begin_edge_push(ScrollEdge::End), "mark the last aligned page before a repaint");
            if (peak) { feed(520); feed(532); feed(544); }
            const auto before = stitch.position();
            auto blank = Image(box.width(), box.height(), 0xff737373);
            check(stitch.observe_capture(std::move(blank), box, true) == ScrollStep::LostOverlap &&
                  stitch.position() == before && stitch.edge_push_pending() && !stitch.reached_edge(),
                  "one unreadable refresh keeps a pending mark without confirming any page");
            if (!peak) { feed(532); feed(544); }
            feed(538);
            feed(516);
            feed(512);
            check(stitch.check_edge_push() == Check::Waiting && stitch.check_edge_push() == Check::Reached &&
                  std::ranges::equal(stitch.finish().pixels(), orient(page.expected(512, true)).pixels()),
                  "the verified return after a lost frame removes every overscroll row");
        }
        for (bool peak : {true, false}) {
            ScrollStitcher stitch(axis);
            const auto feed = [&](int pos) { stitch.observe_capture(view(pos), box, true); };
            for (int pos : {0, 96, page.before, page.first, 408, 512}) feed(pos);
            check(stitch.begin_edge_push(ScrollEdge::End), "mark the edge before the stretch");
            if (peak) { feed(520); feed(532); }
            const auto next = view(peak ? 538 : 532);
            auto split = view(peak ? 544 : 520);
            const int cut = axis == ScrollAxis::Horizontal ? 144 : peak ? 200 : 219;
            std::copy_n(next.row(0), cut * box.width() + 57, split.row(0));
            check(stitch.needs_border_resample(split, box) && stitch.mixed_scroll_positions(split, box),
                  "a scan crossing two moving positions cannot cancel the pending rebound");
            check(!stitch.mixed_scroll_positions(next, box), "a complete rebound frame must be usable");
            if (peak) feed(538);
            else { feed(532); feed(544); feed(526); }
            feed(516);
            feed(512);
            check(stitch.check_edge_push() == Check::Waiting && stitch.check_edge_push() == Check::Reached &&
                  std::ranges::equal(stitch.finish().pixels(), orient(page.expected(512, true)).pixels()),
                  "trim the overshoot without losing the original footer");
        }
    }
}

auto repaint_orientation(ScrollAxis axis, bool up) {
    return [=](Image image) {
        if (up) for (int y = 0; y < image.height() / 2; ++y)
            std::swap_ranges(image.row(y), image.row(y) + image.width(), image.row(image.height() - 1 - y));
        return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image);
    };
}

void repaint_outside_strip() {
    const scroll_fixture::RepaintPage page;
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool up : {false, true}) {
        const auto orient = repaint_orientation(axis, up);
        const auto crop = page.crop;
        const auto box = scroll_axes(up ? crop.offset(0, page.h - crop.top - crop.bottom) : crop, axis);
        const auto client = scroll_axes({0, 0, page.w, page.h}, axis);
        const auto band = scroll_capture_plan(box, client, 96, axis).alignment;
        const auto edge = up ? ScrollEdge::Start : ScrollEdge::End;
        const auto expected = orient(page.expected());
        for (int offset : {200, 300}) for (int cut : {346, 392, 415, 461}) {
            ScrollStitcher stitch(axis);
            const auto feed = [&](int pos) { stitch.observe_capture(orient(page.frame(pos)), box, true, band); };
            feed(0);
            for (int pos : {100, 200, 300}) {
                stitch.begin_edge_push(edge);
                if (pos == offset) {
                    const auto old = page.frame(pos - 100);
                    auto partial = page.frame(pos);
                    std::copy_n(old.row(0), page.w * cut + 27, partial.row(0));
                    const auto frame = orient(std::move(partial));
                    const auto before = stitch.position();
                    // A second composition may still contain the same split.
                    for (int i = 0; i < 2; ++i) stitch.observe_capture(frame, box, true, band);
                    check(stitch.position() == before, "a repaint outside the strip cannot move the selection");
                }
                feed(pos);
                check(stitch.position() == (up ? -pos : pos), "recover a narrow strip after the margin moves first");
            }
            check(stitch.begin_edge_push(edge), "reach the end after a margin repaint");
            for (int extra : {8, 20, 32, 26, 14, 4, 0}) feed(page.end + extra);
            using Check = ScrollStitcher::EdgeCheck;
            check(stitch.check_edge_push() == Check::Waiting && stitch.check_edge_push() == Check::Reached &&
                  std::ranges::equal(stitch.finish().pixels(), expected.pixels()),
                  "exclude fixed bars and retain the full page after the strip catches up");
        }
    }
}

// No row tags here. Letter strokes may repeat across adjacent rows
// and the last line ends in unmarked white space above the composer.
void last_line_between_bars() {
    const scroll_fixture::RepaintPage page(false);
    const Rect crop{0, page.top + 2, page.w, page.top + 86};
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool up : {false, true}) {
        const auto orient = repaint_orientation(axis, up);
        const auto box = scroll_axes(up ? crop.offset(0, page.h - crop.top - crop.bottom) : crop, axis);
        const auto expected = orient(page.text.crop({0, page.start + 2, page.w, page.text.height()}));
        const auto edge = up ? ScrollEdge::Start : ScrollEdge::End;
        for (const auto [jump, rebound] : {std::pair{100, false}, {300, true}, {300, false}}) {
            ScrollStitcher stitch(axis);
            const auto feed = [&](int pos) { stitch.observe_capture(orient(page.frame(pos)), box, true); };
            for (int pos = 0; pos <= page.end; pos += jump) feed(pos);
            check(stitch.position() == (up ? -page.end : page.end) && stitch.begin_edge_push(edge),
                  "reach the last short selection under the title");
            if (rebound) {
                for (int offset : {8, 20, 32, 26, 14, 4, 0}) feed(page.end + offset);
            }
            check(stitch.check_edge_push() == ScrollStitcher::EdgeCheck::Waiting &&
                  stitch.check_edge_push() == ScrollStitcher::EdgeCheck::Reached &&
                  std::ranges::equal(stitch.finish().pixels(), expected.pixels()),
                  "keep the final glyphs and spaces up to the fixed bar");
        }
        // A single long step leaves a central area with no common
        // pixels. A floating notice in that area must stop completion.
        for (bool stationary : {true, false}) {
            ScrollStitcher stitch(axis);
            for (int offset : {0, page.end}) {
                auto frame = page.frame(offset);
                if (stationary || offset)
                    for (int y = 257; y < 287; ++y) std::fill_n(frame.row(y) + 32, 208, 0xff2c3558);
                stitch.observe_capture(orient(std::move(frame)), box, true);
            }
            const auto mark = stitch.edge_mark(edge);
            if (mark) stitch.confirm_edge(*mark);
            check(stitch.finish().pixels().size() <= size_t(page.w) * (257 - crop.top + page.end),
                  "do not extend through a floating notice between the two crops");
        }
    }
}

void staggered_article_refresh() {
    using scroll_fixture::SplitRefresh;
    // The extra read can still contain the same two screen positions.
    // Include both orders, an edge hidden by a blank line and a change
    // too far below the selection to match the new position yet.
    constexpr std::array cases{SplitRefresh{0, 104, 319, false}, SplitRefresh{0, 104, 329, true},
                               SplitRefresh{104, 184, 240, true}, SplitRefresh{184, 264, 336, true},
                               SplitRefresh{264, 344, 380, true}, SplitRefresh{344, 424, 165, false},
                               SplitRefresh{344, 424, 280, true}, SplitRefresh{424, 596, 390, false}};
    for (bool right : {false, true}) for (bool up : {false, true}) {
        const scroll_fixture::WideningArticle page{right};
        const auto orient = repaint_orientation(ScrollAxis::Vertical, up);
        const auto crop = page.crop;
        auto expected = orient(page.expected(0, page.end));
        if (up) {
            // A fixed directory belongs at the top of the final page.
            const auto head = orient(page.frame(page.end)).crop(crop);
            const int x = right ? page.width - page.outer : 0;
            for (int y = 0; y < expected.height(); ++y) {
                auto* column = expected.row(y) + x;
                if (y < head.height()) std::copy_n(head.row(y) + x, page.outer, column);
                else std::fill_n(column, page.outer, page.paper);
            }
        }
        for (auto split : cases) {
            ScrollStitcher stitch;
            for (int pos : page.offsets) {
                if (pos == split.position) {
                    auto partial = orient(split.frame(page));
                    const bool retry = stitch.needs_border_resample(partial, crop);
                    const bool mixed = stitch.mixed_scroll_positions(partial, crop);
                    if (pos == 264 || (pos == 424 && split.old_below))
                        check(retry && mixed, "recognize two positions across or just beyond the short crop");
                    if (!retry || !mixed) stitch.observe_capture(std::move(partial), crop, true);
                }
                auto frame = orient(page.frame(pos));
                check(!stitch.mixed_scroll_positions(frame, crop), "accept the completed refresh without another gesture");
                stitch.observe_capture(std::move(frame), crop, true);
                check(stitch.position() == (up ? -pos : pos), "follow the next turn after a split desktop read");
            }
            const auto result = stitch.finish();
            check(result.bounds() == expected.bounds() && std::ranges::equal(result.pixels(), expected.pixels()),
                  "the directory and the widening article must both survive delayed rows");
        }
        for (int boundary : {375, 384, 416}) {
            const scroll_fixture::ArticleAbovePane article{{right}, boundary};
            ScrollStitcher pane;
            for (int pos : page.offsets) {
                auto fixed = orient(article.frame(pos));
                check(!pane.mixed_scroll_positions(fixed, crop), "a real stationary pane is not a partial refresh");
                pane.observe_capture(std::move(fixed), crop, true);
                check(pane.position() == (up ? -pos : pos), "only the moving article may determine the step");
            }
            check(std::ranges::equal(pane.finish().pixels(), expected.pixels()),
                  "a stationary pane cannot replace a row of the gap or hide an emerging line of text");
        }
        const scroll_fixture::ArticleAbovePane hidden{{right}, 364};
        ScrollStitcher uncertain;
        for (int pos : {0, 104, 184, 264, 344, 424}) uncertain.observe_capture(orient(hidden.frame(pos)), crop, true);
        check(uncertain.position() == (up ? -344 : 344), "keep the last verified strip when the pane hides new text");
    }
}

void fixed_pane_witnesses() {
    const scroll_fixture::ArticleAbovePane article{{false}, 384};
    const auto box = article.crop;
    const Rect visible{0, 0, article.width, article.boundary};
    const Rect body{article.edge, 0, article.width, article.boundary};
    ContextSample prior{article.frame(104), box, 104, {}, {}, visible, body};
    auto incoming = article.frame(184);
    const ScrollPanels panels;
    const auto retry = [&] { return panels.beside_fixed_pane(prior, incoming, {article.edge, 0}); };
    const auto travel = retry();
    check(travel && travel->dy == 80, "recover a short selection above a previously observed fixed pane");
    incoming.row(article.boundary + 73)[148] ^= 1;
    check(!retry(), "an edit below the previously visible edge disqualifies that boundary");
    incoming.row(article.boundary + 73)[148] ^= 1;
    prior.moving_rows = box;
    check(!retry(), "an unverified area outside the selected rows cannot justify trimming the window");
}

void fixed_pane_after_partial_refresh() {
    for (bool right : {false, true}) for (bool columns : {false, true}) {
        const scroll_fixture::ArticleAbovePane page{{right}, 384};
        ScrollStitcher stitch;
        for (int offset : page.offsets) {
            if (offset == 344) {
                auto split = page.frame(offset);
                const auto earlier = page.frame(264);
                const int rows = columns ? page.height : page.height / 2;
                const int cols = columns ? page.width / 2 : page.width;
                for (int y = 0; y < rows; ++y) std::copy_n(earlier.row(y), cols, split.row(y));
                stitch.observe_capture(std::move(split), page.crop, true);
                check(stitch.position() == 264, "a partial refresh cannot establish a step above a fixed pane");
            }
            stitch.observe_capture(page.frame(offset), page.crop, true);
            check(stitch.position() == offset, "keep the recovered article boundary for subsequent steps");
        }
        check(std::ranges::equal(stitch.finish().pixels(), page.expected(0, page.end).pixels()),
              "retain the wider lines after a partial refresh above a fixed pane");
    }
}

void fixed_pane_margin() {
    const scroll_fixture::ArticleAbovePane page{{false}, 384};
    for (int cut : {73, 80}) for (bool earlier : {true, false}) {
        ScrollStitcher stitch;
        for (int pos : page.offsets) {
            if (pos == 344) {
                auto partial = page.frame(earlier ? 264 : 344);
                const auto other = page.frame(earlier ? 344 : 264);
                for (int y = 0; y < page.height; ++y) std::copy_n(other.row(y), cut, partial.row(y));
                stitch.observe_capture(std::move(partial), page.crop, true);
            }
            stitch.observe_capture(page.frame(pos), page.crop, true);
            check(stitch.position() == pos, "a late gutter must not shorten the confirmed moving body");
        }
        check(std::ranges::equal(stitch.finish().pixels(), page.expected(0, page.end).pixels()),
              "a wider paragraph retains its first visible pixels beside a delayed gutter");
    }
}

void repaint_near_selection() {
    const scroll_fixture::RepaintPage page;
    for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool up : {false, true}) {
        const auto orient = repaint_orientation(axis, up);
        const auto crop = page.crop;
        const auto selected = scroll_axes(up ? crop.offset(0, page.h - crop.bottom - crop.top) : crop, axis);
        ScrollStitcher stitch(axis);
        for (int offset : {0, 60, 120, 180, 225, 240})
            stitch.observe_capture(orient(page.frame(offset)), selected, true);
        check(stitch.position() == (up ? -240 : 240), "align the short strip before the split repaint");
        for (int lag : {5, 15, 23}) for (const auto patch : {
                 Rect{0, crop.top, 10, crop.bottom}, Rect{304, crop.top, page.w, crop.bottom},
                 Rect{0, crop.top, page.w, crop.top + 1}, Rect{0, crop.bottom - 4, page.w, crop.bottom}}) {
            auto split = orient(page.delayed(255, lag, patch));
            check(stitch.needs_border_resample(split, selected) && stitch.mixed_scroll_positions(split, selected),
                  "a delayed row or column cannot enter a short selection");
        }
        for (int offset : {201, 239, 240, 241, 251, 255, 271, 279, 285, 299}) {
            const auto clean = orient(page.frame(offset));
            check(!stitch.mixed_scroll_positions(clean, selected), "a clean turn at a short selection needs no retry");
        }
        auto changed = page.frame(255);
        changed.row(crop.bottom - 1)[121] ^= 1u;
        check(!stitch.mixed_scroll_positions(orient(std::move(changed)), selected), "an edit is not a second scroll position");
        for (int offset : {255, 270, 285, 300}) stitch.observe_capture(orient(page.frame(offset)), selected, true);
        const auto mark = stitch.edge_mark(up ? ScrollEdge::Start : ScrollEdge::End);
        check(mark && stitch.confirm_edge(*mark) && std::ranges::equal(stitch.finish().pixels(), orient(page.expected()).pixels()),
              "preserve every row through the final page edge after a partial repaint");
    }
}

void delayed_return_outside_crop() {
    const scroll_fixture::RepaintPage page;
    for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool up : {false, true}) {
        const auto orient = repaint_orientation(axis, up);
        const auto box = page.crop;
        const auto selected = scroll_axes(up ? box.offset(0, page.h - box.bottom - box.top) : box, axis);
        const auto plan = scroll_capture_plan(selected, scroll_axes({0, 0, page.w, page.h}, axis), 96, axis);
        ScrollStitcher stitch(axis);
        const auto move = [&](int pos) { stitch.observe_capture(orient(page.frame(pos)), selected, true, plan.alignment); };
        for (int pos : {0, 100, 200, 300}) move(pos);
        const auto edge = up ? ScrollEdge::Start : ScrollEdge::End;
        check(stitch.begin_edge_push(edge), "Watch the outward gesture on a short crop");
        // Either the middle of the stretch or the beginning of the return
        // can be the first frame delivered by the desktop compositor.
        move(320);
        const auto peak = page.frame(332);
        for (Rect area : {Rect{0, 70, 320, 199}, Rect{0, 70, 137, 492}, Rect{0, 298, 320, 492}}) {
            auto split = page.frame(320);
            for (int y = area.top; y < area.bottom; ++y)
                std::copy_n(peak.row(y) + area.left, area.width(), split.row(y) + area.left);
            check(stitch.uncertain_edge_frame(orient(std::move(split)), selected),
                  "A split while moving towards the peak must not consume the pending edge");
        }
        check(!stitch.uncertain_edge_frame(orient(peak), selected), "A complete outward frame needs no extra delay");
        move(332);
        move(326);
        const auto earlier = page.frame(326), next = page.frame(314);
        for (Rect area : {Rect{0, 70, 320, 150}, Rect{0, 453, 320, 492}, Rect{0, 70, 137, 492},
                          Rect{0, 70, 320, 214}, Rect{58, 102, 224, 207}}) {
            auto split = earlier;
            for (int y = area.top; y < area.bottom; ++y)
                std::copy_n(next.row(y) + area.left, area.width(), split.row(y) + area.left);
            check(stitch.uncertain_edge_frame(orient(std::move(split)), selected),
                  "Keep the pending return when only part of the article has refreshed outside the crop");
        }
        for (int rows : {1, 6, 12}) {
            auto incomplete = next;
            std::copy_n(earlier.row(page.top), rows * page.w, incomplete.row(page.top));
            check(stitch.uncertain_edge_frame(orient(std::move(incomplete)), selected),
                  "Verify newly exposed rows against the original unstrained page");
        }
        for (int pos : {326, 314, 304, 300}) {
            check(!stitch.uncertain_edge_frame(orient(page.frame(pos)), selected), "A clean return needs no extra delay");
            move(pos);
        }
        check(stitch.check_edge_push() == ScrollStitcher::EdgeCheck::Waiting &&
              stitch.check_edge_push() == ScrollStitcher::EdgeCheck::Reached &&
              std::ranges::equal(stitch.finish().pixels(), orient(page.expected()).pixels()),
              "Recover the complete article after the end animation returns");
    }
}

void repaint_before_fixed_bar() {
    const scroll_fixture::RepaintPage page;
    for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool up : {false, true}) {
        const auto orient = repaint_orientation(axis, up);
        const auto area = page.crop;
        const auto selected = scroll_axes(up ? area.offset(0, page.h - area.bottom - area.top) : area, axis);
        const auto expected = orient(page.expected());
        // A wheel step can exceed the crop. In that case the crop alone
        // cannot prove a correction in the last screenful of the article.
        for (int width : {90, page.w}) for (int depth : {1, 16, 100}) for (int lag : {15, 100, 120}) {
            ScrollStitcher stitch(axis);
            const auto plan = scroll_capture_plan(selected, scroll_axes({0, 0, page.w, page.h}, axis), 96, axis);
            const auto sample = [&](Image frame) {
                stitch.observe_capture(orient(std::move(frame)), selected, true, plan.alignment);
            };
            for (int pos : {0, 96, 200}) sample(page.frame(pos));
            const auto partial = page.delayed(300, lag, {0, page.bottom - depth, width, page.bottom});
            sample(partial);
            sample(partial);
            sample(page.frame(300));
            const auto mark = stitch.edge_mark(up ? ScrollEdge::Start : ScrollEdge::End);
            check(mark && stitch.confirm_edge(*mark) && std::ranges::equal(stitch.finish().pixels(), expected.pixels()),
                  "restore the verified margin after two stale reads without a rebound");
        }
        for (bool last : {false, true}) for (int lag : {5, 15, 23}) for (int depth : {1, 16}) {
            ScrollStitcher stitch(axis);
            const auto sample = [&](Image image) { stitch.observe_capture(orient(std::move(image)), selected, true); };
            for (int offset : {0, 60, 120, 180, 240, 255, 270}) sample(page.frame(offset));
            if (last) sample(page.frame(285));
            sample(page.delayed(last ? 300 : 285, lag, {0, page.bottom - depth, page.w, page.bottom}));
            sample(page.frame(300));
            const auto mark = stitch.edge_mark(up ? ScrollEdge::Start : ScrollEdge::End);
            check(mark && stitch.confirm_edge(*mark) && std::ranges::equal(stitch.finish().pixels(), expected.pixels()),
                  "the repainted end must include the last rows next to a stationary bar");
        }
        for (bool large_step : {false, true}) for (int fault : {0, 1, 2}) {
            ScrollStitcher stitch(axis);
            if (large_step) {
                for (int pos : {0, 96, 200}) stitch.observe_capture(orient(page.frame(pos)), selected, true);
            } else {
                for (int pos : {0, 60, 120, 180, 240, 270, 285}) stitch.observe_capture(orient(page.frame(pos)), selected, true);
            }
            auto partial = page.delayed(300, 15, {0, page.bottom - 8, large_step ? 90 : page.w, page.bottom});
            if (fault == 0) partial.row(page.bottom - 2)[23] ^= 1;
            stitch.observe_capture(orient(std::move(partial)), selected, true);
            auto latest = page.frame(300);
            if (fault == 1) latest.row(page.bottom + 3)[41] ^= 1;
            if (fault == 2) latest.row(page.bottom - 32)[38] ^= 1;
            stitch.observe_capture(orient(std::move(latest)), selected, true);
            const auto mark = stitch.edge_mark(up ? ScrollEdge::Start : ScrollEdge::End);
            check(mark && stitch.confirm_edge(*mark) && stitch.finish().pixels().size() < expected.pixels().size(),
                  "a conflicting row, fixed bar or shared pixel cannot restore the margin");
        }
    }
}

void cropped_header_round_trip() {
    using Page = scroll_fixture::ClippedHeaderPage;
    for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal})
    for (bool highlight : {false, true}) for (bool mirror : {false, true}) for (int top : {38, 60}) {
        const Page page(highlight, mirror, top);
        const auto selected = scroll_axes(page.selection, axis);
        const auto orient = [=](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
        ScrollStitcher stitch(axis);
        std::vector<Image> undo;
        const auto expected = orient(page.expected(0, page.end));
        for (int pos : page.offsets) {
            auto prior = stitch.finish();
            const auto step = stitch.observe_capture(orient(page.frame(pos)), selected, true);
            check(stitch.position() == pos - page.start, "follow the article as its breadcrumb bar unpins");
            if (step == ScrollStep::Extended) undo.push_back(std::move(prior));
            if (pos == 0 || step == ScrollStep::Revisited) {
                check(std::ranges::equal(stitch.finish().pixels(), expected.pixels()),
                      "show the original upper rows and only one copy of each pinned directory");
                const auto preview = stitch.preview(page.width, page.selection.height() + page.end);
                check(std::ranges::equal(preview.image.pixels(), expected.pixels()), "preview the unpinned header at native size");
            }
        }
        check(undo.size() == 6, "only extensions of the article add undo steps");
        for (auto it = undo.rbegin(); it != undo.rend(); ++it) {
            check(stitch.undo() && std::ranges::equal(stitch.finish().pixels(), it->pixels()),
                  "undo restores every clipped header, column and article pixel");
        }
        check(!stitch.can_undo(), "revisiting a pinned column adds no phantom step");
    }
}

void highlighted_directory_evidence() {
    const scroll_fixture::ClippedHeaderPage page(true, false, 38);
    const auto old = page.frame(page.start), next = page.frame(276);
    const int top = page.bar - page.selection.top, dy = 276 - page.start;
    const auto verify = [&](const Image& a, const Image& b, int step, int header) {
        return highlighted_directories({a, page.selection}, b, step, header);
    };
    const auto move = verify(old, next, dy, top);
    check(move && move->background[0] == page.paper && move->background[1] == page.paper,
          "use the measured margin color beyond a selected chapter");
    check(!verify(old, next, dy - 1, top) && !verify(old, next, dy, top - 1), "require the same divider and motion");
    for (int fault : {0, 1, 2}) {
        auto first = old, second = next;
        if (fault == 0) second.row(255)[26] ^= 1u;
        if (fault == 1) second.row(284)[245] ^= 1u;
        if (fault == 2) {
            for (int y = page.bar; y < page.selection.bottom; ++y)
                for (auto* frame : {&first, &second}) std::fill_n(frame->row(y), page.left, 0xff665544u);
        }
        check(!verify(first, second, dy, top), "do not synthesize a hidden or disputed column background");
    }
}

void clipped_header_conflicts() {
    using Page = scroll_fixture::ClippedHeaderPage;
    const Page page(false);
    for (int fault : {0, 1, 2, 3, 4, 5}) {
        ScrollStitcher stitch;
        for (int pos : {page.start, 276, 244, 214, 110}) stitch.ingest_capture(page.frame(pos), page.selection);
        const bool above = fault >= 4;
        if (above) stitch.ingest_capture(page.frame(page.before), page.selection);
        const auto saved = stitch.finish();
        const auto position = stitch.position();
        auto split = page.frame(above ? 0 : page.before);
        if (fault == 0) split.row(page.bar + page.stop - page.before - 1)[124] ^= 1u;
        if (fault == 1) split.row(210)[130] ^= 1u;
        if (fault == 2) split.row(210)[30] ^= 1u;
        if (fault == 3) split.row(210)[276] ^= 1u;
        if (fault == 4) split.row(page.selection.top + page.before + 1)[100] ^= 1u;
        if (fault == 5) split.row(page.selection.bottom + page.before - 2)[230] ^= 1u;
        stitch.ingest_capture(std::move(split), page.selection);
        if (stitch.position() != position || !std::ranges::equal(stitch.finish().pixels(), saved.pixels()))
            throw std::runtime_error("a disputed header release changed the canvas at fault " + std::to_string(fault));
        const int next = above ? 0 : page.before;
        check(stitch.ingest_capture(page.frame(next), page.selection) == ScrollStep::Extended &&
              stitch.position() == next - page.start, "confirm the same movement after the disputed area repaints");
        check(stitch.undo() && std::ranges::equal(stitch.finish().pixels(), saved.pixels()),
              "undo the clean movement without reintroducing a disputed header");
    }
}
} // namespace

void verify_article_edges() {
    short_strip_between_bars();
    last_line_between_bars();
    stopping_sidebar_with_footer();
    disputed_sidebar();
    shadow_below_fixed_header();
    shadow_outside_selection();
    article_rounding();
    rounded_gap();
    card_edges();
    mirrored_edges();
    shadow_fling();
    repaint_near_selection();
    staggered_article_refresh();
    fixed_pane_witnesses();
    fixed_pane_after_partial_refresh();
    fixed_pane_margin();
    paired_rim_repaint();
    footer_during_manual_repaint();
    scan_during_rebound();
    repaint_outside_strip();
    repaint_before_fixed_bar();
    delayed_return_outside_crop();
    cropped_header_round_trip();
    highlighted_directory_evidence();
    clipped_header_conflicts();
}
