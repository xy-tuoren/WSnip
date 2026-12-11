#include "core/scroll_stitcher.hpp"
#include "win/long_shot_layout.hpp"
#include "scroll_article_fixture.hpp"

#include <cstdlib>
#include <stdexcept>
#include <utility>

namespace {
using namespace wsnip;
void check(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
}

void verify_scroll_guidance() {
    for (int dpi : {96, 144, 192}) {
        const auto scaled = [dpi](int n) { return (n * dpi + 48) / 96; };
        const Rect wide{-scaled(600), -scaled(300), -scaled(100), -scaled(100)};
        const Rect client = wide.inflated(-scaled(20));
        const auto targets = win::auto_scroll_targets(wide, client, dpi);
        check(targets.count == 3 && targets.points[0] == Point{client.left + client.width() * 56 / 100,
                    client.top + client.height() * 55 / 100} &&
                  targets.points[1].x < targets.points[0].x && targets.points[2].x > targets.points[0].x &&
                  client.contains(targets.points[1]) && client.contains(targets.points[2]),
              "pick the main article and both split panes in the clipped client on a negative-coordinate monitor");
        const Rect thin{-70, 25, -70 + scaled(45), 26};
        const auto one = win::auto_scroll_targets(thin, {}, dpi);
        check(one.count == 1 && one.points[0] == Point{thin.left + thin.width() / 2, thin.top},
              "a thin or one-pixel selection still has a reachable landing point");
        const int text = scaled(100);
        check(win::scroll_hint_badge({scaled(200), scaled(45)}, dpi, text).empty(), "short selections use the toolbar direction");
        const auto icon = win::scroll_hint_badge({scaled(53), scaled(95)}, dpi, text);
        check(!icon.empty() && icon.width() == icon.height(), "a narrow selection fits the arrow alone");
        const auto badge = win::scroll_hint_badge({scaled(320), scaled(84)}, dpi, text);
        check(badge.width() >= scaled(50) + text && std::abs(badge.left * 2 + badge.width() - scaled(320)) <= 1,
              "the measured label and arrow fit at the center of a shallow selection");
        for (bool horizontal : {false, true}) for (bool start : {false, true}) {
            const Rect image{13, 21, 13 + scaled(210), 21 + scaled(175)};
            const auto mark = win::scroll_edge_marker(image, horizontal, start, dpi, {text, scaled(14)});
            check(image.contains(mark.from) && image.contains(mark.to) && !mark.label.empty() && intersect(image, mark.label) == mark.label,
                  "both ends of the marker and its label fit within the visible image");
            check(horizontal ? (start ? mark.label.left > mark.from.x : mark.label.right < mark.from.x)
                             : (start ? mark.label.top > mark.from.y : mark.label.bottom < mark.from.y),
                  "the stop label sits inside the captured side of each of the four edges");
            check(win::scroll_edge_marker({0, 0, 12, 7}, horizontal, start, dpi, {text, scaled(14)}).label.empty(),
                  "keep only the line if the tag would clip");
        }
    }
    const auto page = scroll_fixture::article(144, 1000, 719);
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        ScrollStitcher stitch(axis);
        const auto ingest = [&](int start) {
            auto frame = page.crop({0, start, 144, start + 120});
            return stitch.ingest(axis == ScrollAxis::Vertical ? std::move(frame) : transpose(frame));
        };
        for (int offset = 200; offset <= 600; offset += 40) ingest(offset);
        auto preview = stitch.preview(72, 125);
        check(preview.last_extension == ScrollEdge::End && preview.shows_extended_edge, "view of the newly appended edge");
        check(ingest(200) == ScrollStep::Revisited && !stitch.preview(72, 125).shows_extended_edge,
              "a clipped preview cannot mark a distant edge while revisiting the start");
        check(ingest(160) == ScrollStep::Extended, "prepend at the opposite edge");
        preview = stitch.preview(72, 125);
        check(preview.last_extension == ScrollEdge::Start && preview.shows_extended_edge, "view of the newly prepended edge");
        check(stitch.undo() && stitch.preview(0, 0).last_extension == ScrollEdge::End, "undo restores direction even without a thumbnail");
    }
}
