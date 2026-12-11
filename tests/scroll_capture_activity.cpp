#include "core/scroll_stitcher.hpp"
#include "scroll_article_fixture.hpp"
#include "scroll_reflow_fixture.hpp"

#include <stdexcept>
#include <string>

namespace {
using namespace wsnip;
void check(bool condition, const char* error) { if (!condition) throw std::runtime_error(error); }
bool same(const Image& a, const Image& b) {
    return a.bounds() == b.bounds() && std::equal(a.pixels().begin(), a.pixels().end(), b.pixels().begin());
}
}

void verify_scroll_capture_activity() {
    using namespace wsnip;
    const auto page = scroll_fixture::article(260, 1300, 6341);
    const auto ad = scroll_fixture::insert_ad(page, 96, 36);
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        const auto orient = [&](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
        for (int band : {0, 1, 2}) {
            if (band && axis == ScrollAxis::Horizontal) continue; // The Windows context capture expands vertically only.
            const Rect rows = band ? Rect{0, 136, 260, 220} : Rect{0, 0, 260, 340};
            const auto selected = axis == ScrollAxis::Vertical ? rows : Rect{0, 0, rows.height(), rows.width()};
            const auto viewport = [&](const Image& source, int offset) {
                auto image = source.crop({0, offset, 260, offset + 340});
                if (band == 2) // Fixed app chrome above and below the selected web content.
                    for (int y = 0; y < 340; ++y) if (y < 31 || y >= 310)
                        std::copy_n(page.row(y), 260, image.row(y));
                return orient(std::move(image));
            };
            for (int scenario : {0, 1, 2}) { // A transient ad, a persistent ad or a dismissed popup.
                ScrollStitcher stitch(axis);
                const auto origin = viewport(page, 0);
                check(stitch.observe_capture(origin, selected, false) == ScrollStep::Started, "accept the initial idle frame");
                auto idle = viewport(ad, 0);
                if (scenario == 2) {
                    idle = origin;
                    for (int y = 70; y < 195; ++y) std::fill_n(idle.row(y) + 54, 155, 0xff282838);
                }
                const auto preview = stitch.preview(80, 140);
                check(!stitch.observe_capture(idle, selected, false) && !stitch.observe_capture(idle, selected, false),
                      "idle samples are not alignment evidence");
                const auto after = stitch.preview(80, 140);
                check(same(preview.image, after.image) && preview.viewport == after.viewport && preview.output_size == after.output_size &&
                      !stitch.can_undo() && same(stitch.finish(), origin.crop(selected)), "preserve the preview and unscrolled export");
                if (scenario == 1) check(!stitch.observe_capture(idle, selected, true), "a gesture can precede its first repaint");
                if (scenario == 2) stitch.observe_capture(origin, selected, true);
                const auto& expected = scenario == 1 ? ad : page;
                for (int n : {40, 80, 120, 160, 200}) {
                    const auto step = stitch.observe_capture(viewport(expected, n), selected, true);
                    if (step != ScrollStep::Extended || stitch.position() != n)
                        throw std::runtime_error("Expected offset " + std::to_string(n) + ", got " + std::to_string(stitch.position()) +
                            ", band " + std::to_string(band) + ", scenario " + std::to_string(scenario));
                }
                auto expected_rows = rows;
                expected_rows.bottom += 200;
                check(same(stitch.finish(), orient(expected.crop(expected_rows))), "no idle modal, stale article or repeated rows in the long image");
                const auto distant = viewport(expected, 900);
                check(stitch.observe_capture(distant, selected, true) == ScrollStep::LostOverlap, "genuine loss is reported");
                const auto aligned = viewport(expected, 200);
                check(!stitch.observe_capture(aligned, selected, false) && stitch.position() == 200 &&
                      same(stitch.finish(), orient(expected.crop(expected_rows))), "an idle return cannot clear the loss or replace existing rows");
                check(stitch.observe_capture(aligned, selected, true).has_value(), "a real gesture can recheck the known position");
            }
        }
    }
}
