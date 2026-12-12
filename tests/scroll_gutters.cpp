#include "core/scroll_stitcher.hpp"
#include "scroll_article_fixture.hpp"
#include "scroll_directory_fixture.hpp"
#include "scroll_gutter_fixture.hpp"

#include <stdexcept>
#include <string>

namespace {
// Hold the physical selection and document constant. The alignment band
// grows with the monitor DPI and can reach the edges of the source window.
void verify_physical_fling() {
    using namespace wsnip;
    constexpr Rect client{0, 0, 320, 560}, selected{0, 238, 320, 322};
    constexpr int origin = 500;
    const auto paper = scroll_fixture::article(client.width(), 1700, 1337);
    enum class Side { Directory, Borderless, Hatch };
    for (auto side : {Side::Directory, Side::Borderless, Side::Hatch}) {
        const auto frame = [&](int offset) {
            auto pixels = paper.crop(client.offset(0, origin + offset));
            if (side == Side::Hatch) scroll_fixture::gutters(pixels, origin + offset, 0);
            else scroll_fixture::directories(pixels, true, true, 0, client.height(), 0, side == Side::Borderless);
            return pixels;
        };
        auto expected = paper.crop({0, origin + selected.top - 190, selected.right, origin + selected.bottom + 388});
        if (side == Side::Hatch) scroll_fixture::gutters(expected, origin + selected.top - 190, selected.top - 190);
        else {
            // The lower boundary clips three pixels of the next label.
            scroll_fixture::directories(expected, true, true, 0, selected.height() - 3, selected.top, side == Side::Borderless);
        }
        for (int dpi : {96, 110, 120, 124, 132, 144, 192}) {
            const auto plan = scroll_capture_plan(selected, client, dpi, ScrollAxis::Vertical);
            ScrollStitcher stitch;
            const auto feed = [&](int offset) {
                stitch.ingest_capture(frame(offset), selected, plan.alignment);
                if (stitch.position() != offset)
                    throw std::runtime_error("Physical fling lost position at " + std::to_string(dpi) + " DPI");
            };
            feed(0);
            feed(205);
            if (!stitch.undo() || stitch.position() != 0 || stitch.can_undo())
                throw std::runtime_error("Undo the first fling in one step");
            for (int offset : {0, 205, 278, 388, 278, 112, -52, -190}) feed(offset);
            const auto actual = stitch.finish();
            if (actual.bounds() != expected.bounds() || !std::ranges::equal(actual.pixels(), expected.pixels()))
                throw std::runtime_error("Preserve physical rows and both margins at " + std::to_string(dpi) + " DPI");
        }
    }
}
} // namespace

void verify_scroll_gutters() {
    verify_physical_fling();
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
