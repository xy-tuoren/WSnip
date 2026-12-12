#include "core/scroll_motion.hpp"
#include "core/scroll_stitcher.hpp"
#include "scroll_edge_fixture.hpp"
#include "scroll_gutter_fixture.hpp"

#include <stdexcept>
#include <string>

namespace {
using namespace wsnip;
using namespace wsnip::scroll_detail;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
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
} // namespace

void verify_article_edges() {
    shadow_outside_selection();
    article_rounding();
    rounded_gap();
    card_edges();
    mirrored_edges();
    shadow_fling();
}
