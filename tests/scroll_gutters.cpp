#include "core/scroll_stitcher.hpp"
#include "scroll_gutter_fixture.hpp"

#include <stdexcept>
#include <string>

void verify_scroll_gutters() {
    using namespace wsnip;
    constexpr int width = 320, height = 512, origin = 600;
    constexpr Rect selected{0, 208, width, 304};
    Image paper(width, 1700, 0xfffafafau);
    for (int y = 0; y < paper.height(); ++y) {
        if (y % 19 < 5) continue;
        for (int x = 40; x < width - 40; ++x) {
            const unsigned ink = (static_cast<unsigned>(y) * 1319 + (x / 4) * 957u) * 2654435761u;
            if (ink & (1u << (x % 13))) paper.row(y)[x] = 0xff294050u;
        }
    }
    for (const auto sides : {1, 2, 3}) {
        const auto view = [&](int offset) {
            auto image = paper.crop({0, origin + offset, width, origin + offset + height});
            scroll_fixture::gutters(image, origin + offset, 0, sides & 1, sides & 2);
            return image;
        };
        const auto expected = [&](int first, int last) {
            auto image = paper.crop({0, origin + selected.top + first, width, origin + selected.bottom + last});
            scroll_fixture::gutters(image, origin + selected.top + first, selected.top + first, sides & 1, sides & 2);
            return image;
        };
        const auto check = [](const Image& actual, const Image& expected, int position) {
            if (actual.bounds() != expected.bounds() || !std::equal(actual.pixels().begin(), actual.pixels().end(), expected.pixels().begin()))
                throw std::runtime_error("tiled edge or article changed at position " + std::to_string(position));
        };
        for (const Rect band : {Rect{0, 0, width, height}, Rect{0, 19, width, height - 15}})
        for (const int sign : {-1, 1}) {
            ScrollStitcher stitch;
            int first = 0, last = 0;
            for (const int travel : {0, 138, 152, 306, 316, 150, -7, -164}) {
                const int offset = sign * travel;
                const auto step = stitch.ingest_capture(view(offset), selected, band);
                if (stitch.position() != offset || step == ScrollStep::LostOverlap)
                    throw std::runtime_error("tiled article expected " + std::to_string(offset) + ", got " + std::to_string(stitch.position()));
                first = std::min(first, offset); last = std::max(last, offset);
                check(stitch.finish(), expected(first, last), offset);
            }
            check(stitch.preview(width, 1024).image, expected(first, last), stitch.position());
            if (!stitch.undo() || stitch.position() != -7 * sign || stitch.ingest_capture(view(-150 * sign), selected, band) != ScrollStep::Extended)
                throw std::runtime_error("recover textured margins after undo");
            check(stitch.finish(), expected(std::min(-150 * sign, 316 * sign), std::max(-150 * sign, 316 * sign)), stitch.position());
        }
        for (int x : {width / 2, sides & 1 ? 14 : width - 15, sides & 1 ? 1 : width - 2}) {
            ScrollStitcher damaged;
            damaged.ingest_capture(view(0), selected);
            auto changed = view(138);
            changed.row(selected.bottom + 5 - 138)[x] ^= 0xffu;
            if (damaged.ingest_capture(std::move(changed), selected) != ScrollStep::LostOverlap || damaged.can_undo())
                throw std::runtime_error("a changed pixel in an unconfirmed bridge advanced a textured page");
            check(damaged.finish(), expected(0, 0), 0);
            if (damaged.ingest_capture(view(138), selected) != ScrollStep::Extended) throw std::runtime_error("retry a clear textured frame");
        }
    }
    // A moving rule in whitespace has no unique text inside the selection.
    // Text in the surrounding context corroborates it only when the rule moves.
    const int first = origin + selected.top - 16, last = origin + selected.bottom + 16;
    for (int y = first; y < last; ++y)
        std::fill_n(paper.row(y), width, y >= first + 64 && y < first + 68 ? 0xff567180u : 0xfffafafau);
    const auto sparse = [&](int offset) {
        auto image = paper.crop({0, origin + offset, width, origin + offset + height});
        scroll_fixture::gutters(image, origin + offset, 0);
        return image;
    };
    ScrollStitcher moving;
    moving.ingest_capture(sparse(0), selected);
    if (moving.ingest_capture(sparse(8), selected) != ScrollStep::Extended || moving.position() != 8)
        throw std::runtime_error("short movement across a sparse section");
    ScrollStitcher still;
    auto initial = sparse(0), changed = sparse(8);
    for (int y = selected.top; y < selected.bottom; ++y) std::copy_n(initial.row(y), width, changed.row(y));
    changed.row(selected.top + 12)[width / 2] ^= 0xffu;
    still.ingest_capture(std::move(initial), selected);
    still.ingest_capture(std::move(changed), selected);
    if (still.can_undo()) throw std::runtime_error("surrounding panels cannot move a stationary strip");
}
