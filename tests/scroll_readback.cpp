#include "core/scroll_stitcher.hpp"
#include "scroll_article_fixture.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace wsnip;
void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

bool same(const Image& first, const Image& second) {
    return first.bounds() == second.bounds() && std::ranges::equal(first.pixels(), second.pixels());
}

void mapped_rows() {
    check(transpose({}).empty(), "empty frame has no transposed pixels");
    for (Point size : {Point{1, 1}, Point{31, 1}, Point{1, 17}, Point{3, 16}, Point{4, 16}, Point{13, 31},
                       Point{33, 32}, Point{64, 64}, Point{191, 113}}) {
        const int w = size.x, h = size.y;
        for (int padding : {0, 9}) {
            const size_t stride = w + padding;
            std::vector<uint32_t> raw(stride * (h - 1) + w);
            uint32_t seed = 187;
            for (auto& pixel : raw) pixel = seed = seed * 1664525u + 1013904223u;
            const auto image = Image::from_bgrx(w, h, raw, stride);
            const auto across = transpose(image);
            check(across.width() == h && across.height() == w, "transpose dimensions");
            const auto original = transpose(across);
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    const auto expected = raw[y * stride + x] | 0xff000000u;
                    check(across.row(x)[y] == expected && original.row(y)[x] == expected,
                          "screen position survives either orientation");
                }
            }
            const auto match = [&](bool horizontal) {
                return (horizontal ? across : image).matches_bgrx(w, h, raw, padding ? stride : 0, horizontal);
            };
            for (auto& pixel : raw) pixel ^= 0xff000000u;
            if (padding && h > 1) raw[w] ^= 0x00fffff0u;
            for (bool horizontal : {false, true}) {
                check(match(horizontal), "alpha, padding and the absent last row padding do not change BGRX content");
                for (Point p : {Point{}, Point{w / 2, h / 2}, Point{w - 1, h - 1}, Point{0, h - 1}, Point{w - 1, 0}}) {
                    for (uint32_t bit : {1u, 0x100u, 0x10000u}) {
                        auto& value = raw[stride * p.y + p.x];
                        value ^= bit;
                        check(!match(horizontal), "a one-bit visible change must produce a new frame");
                        value ^= bit;
                    }
                }
            }
            check(!image.matches_bgrx(w + 1, h, raw, stride) &&
                  (h == 1 || !image.matches_bgrx(w, h, raw, SIZE_MAX)), "mismatched dimensions and pitch");
            if (h == 1) check(image.matches_bgrx(w, h, raw, SIZE_MAX), "last row needs no padding");
            if (w == 13) {
                for (int y = 0; y < h; ++y) {
                    for (int x = 0; x < w; ++x) {
                        raw[stride * y + x] ^= 1u << ((x + y) % 24);
                        check(!match(false) && !match(true), "detect each pixel in full blocks and remainders");
                        raw[stride * y + x] ^= 1u << ((x + y) % 24);
                    }
                }
            }
            raw.pop_back();
            check(!match(false) && !match(true), "truncated data cannot be a repeat");
        }
    }
}

void reference_lifetime(ScrollAxis axis, bool whole) {
    const auto page = scroll_fixture::article(229, 620, 394);
    const auto orient = [axis](Image frame) {
        return axis == ScrollAxis::Vertical ? std::move(frame) : transpose(frame);
    };
    const auto capture = [&](int offset) { return orient(page.crop({0, offset, 229, offset + 397})); };
    const auto initial = capture(0);
    const auto selected = whole ? initial.bounds() : scroll_axes({0, 120, 229, 243}, axis);
    ScrollStitcher stitch(axis);
    const auto repeated = [&](const Image& input) {
        const auto ref = stitch.capture_reference(selected);
        return ref.image && ref.image->matches_bgrx(input.width(), input.height(), input.pixels(), 0, ref.transposed);
    };
    check(!repeated(initial), "read the first frame");
    check(stitch.observe_capture(initial, selected, true) == ScrollStep::Started && repeated(initial),
          "borrow the complete first view, in its stored orientation");
    check(!stitch.capture_reference(selected.offset(0, 1)).image, "a moved crop needs a new sample");
    auto popup = initial;
    popup.pixels().front() ^= 1;
    check(!repeated(popup), "compare even pixels outside a short selection");
    stitch.observe_capture(popup, selected, false);
    check(repeated(popup) && !repeated(initial), "an idle popup must not suppress a return to the original frame");
    stitch.observe_capture(initial, selected, false);
    check(repeated(initial) && !repeated(popup), "remove the stale idle view");
    const auto next = capture(76);
    check(stitch.observe_capture(next, selected, true) == ScrollStep::Extended && repeated(next) && !repeated(initial),
          "the reference follows the last aligned window");
    check(stitch.begin_edge_push(ScrollEdge::End) && !repeated(next),
          "an outward push must see the current pixels even when the page is still");
    stitch.cancel_edge_push();
    check(repeated(next), "comparisons resume after an edge check");
    const Image unrelated(next.width(), next.height(), 0xff1834ed);
    check(stitch.observe_capture(unrelated, selected, true) == ScrollStep::LostOverlap && !repeated(next),
          "a return to the last good view must recover from a lost frame");
    stitch.observe_capture(next, selected, true);
    check(repeated(next) && stitch.undo() && !repeated(initial), "undo needs an independent frame");
    stitch.observe_capture(initial, selected, true);
    check(repeated(initial), "reactivate comparison after confirming the restored image");
    stitch.reset_context();
    check(!repeated(initial), "a geometry change invalidates the reference");
}

// The top of a horizontal desktop scan can stay at the same page
// position for two wheel deliveries. Its apparent "menu" then jumps
// directly to the body. Mirror the scan, reverse it and exercise both axes.
void delayed_side(ScrollAxis axis, bool right, bool reverse, int depth, bool twice, bool advance) {
    const int start = depth == 72 ? 48 : 39;
    const int first = depth == 72 ? 96 : 68;
    const int last = depth == 72 ? 144 : 96;
    const int after = last + (advance ? 32 : 0);
    const auto page = scroll_fixture::article(560, 711, 9876);
    const auto orient = [&](Image pixels) {
        if (reverse) {
            std::ranges::reverse(pixels.pixels());
            pixels.flip_horizontal();
        }
        if (right) pixels.flip_horizontal();
        return axis == ScrollAxis::Horizontal ? transpose(pixels) : std::move(pixels);
    };
    const auto view = [&](int pos, bool late) {
        auto image = page.crop({150, pos, 370, pos + 320});
        if (late) {
            for (int y = 0; y < image.height(); ++y)
                std::copy_n(page.row(start + y) + 150, depth, image.row(y));
        }
        return orient(std::move(image));
    };
    const auto expected = [&](int pos) { return orient(page.crop({150, 16, 370, 304 + pos})); };
    const auto selected = scroll_axes({0, 16, 220, 304}, axis);
    ScrollStitcher stitch(axis);
    const auto read = [&](int pos, bool late) {
        auto capture = view(pos, late);
        stitch.observe_capture(std::move(capture), selected, true);
        if (stitch.position() != (reverse ? -pos : pos))
            throw std::runtime_error("a delayed screen band changed the measured position at " + std::to_string(pos));
    };
    read(0, false);
    read(start, false);
    if (twice) read(first, true);
    read(last, true);
    read(after, false);
    const auto output = expected(after);
    check(same(stitch.finish(), output) && same(stitch.preview(220, after + 288).image, output),
          "a late side must not leave a blank stripe or replay old pixels");
    if (advance) check(stitch.undo() && same(stitch.finish(), expected(last)), "undo the later clean step");
    if (twice) check(stitch.undo() && same(stitch.finish(), expected(first)), "undo retains the earlier repaired strip");
    check(stitch.undo() && same(stitch.finish(), expected(start)), "undo up to the earliest partial repaint");
    read(after, false);
    check(same(stitch.take_output(), output), "a new wheel step after repair and undo uses the clean article");
}

void conflicting_side() {
    const auto page = scroll_fixture::article(560, 711, 9876);
    const Rect selected{0, 16, 220, 304};
    const auto view = [&](int y, int side) {
        auto frame = page.crop({150, y, 370, y + 320});
        for (int i = 0; i < 320; ++i) std::copy_n(page.row(side + i) + 150, 72, frame.row(i));
        return frame;
    };
    for (int fault : {0, 1, 2, 3, 4}) {
        ScrollStitcher stitch;
        for (int y : {0, 48, 96, 144}) stitch.ingest_capture(view(y, std::min(48, y)), selected);
        const auto before = stitch.finish();
        auto next = view(144, fault == 0 ? 48 : fault == 1 ? 113 : 144);
        if (fault == 2) next.row(132)[19] ^= 1;
        if (fault == 3) next.row(132)[190] ^= 1;
        if (fault == 4) next.row(244)[171] ^= 1;
        stitch.ingest_capture(std::move(next), selected);
        check(same(stitch.finish(), before), "an independent control or conflicting overlap cannot remove a menu");
    }
}
} // namespace

void verify_scroll_readback() {
    mapped_rows();
    conflicting_side();
    for (auto axis : {wsnip::ScrollAxis::Vertical, wsnip::ScrollAxis::Horizontal}) {
        for (bool whole : {false, true}) reference_lifetime(axis, whole);
        for (bool right : {false, true}) for (bool reverse : {false, true})
            for (int depth : {36, 72}) for (bool twice : {false, true}) for (bool advance : {false, true})
                delayed_side(axis, right, reverse, depth, twice, advance);
    }
}
