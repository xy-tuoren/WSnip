#include "core/scroll_stitcher.hpp"
#include "scroll_article_fixture.hpp"

#include <algorithm>
#include <stdexcept>
#include <vector>

namespace {
using namespace wsnip;
void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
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
} // namespace

void verify_scroll_readback() {
    mapped_rows();
    for (auto axis : {wsnip::ScrollAxis::Vertical, wsnip::ScrollAxis::Horizontal})
        for (bool whole : {false, true}) reference_lifetime(axis, whole);
}
