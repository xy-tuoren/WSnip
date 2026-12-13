#include "core/scroll_auto_pilot.hpp"
#include "core/scroll_stitcher.hpp"
#include "../scroll_article_fixture.hpp"

#include <algorithm>
#include <cstdio>
#include <deque>
#include <stdexcept>
#include <utility>

namespace {
using namespace wsnip;

struct Delivery {
    int interval, delay, phase;
};

struct Article {
    // Both pages are represented in the stitcher's row coordinates. The
    // horizontal fixture has only 16 extra columns on either side.
    Image pixels;
    Rect capture;
    Rect crop;
};

void scroll(const Article& page, Delivery delivery, int end, bool detents, bool overlay = false) {
    ScrollStitcher stitch;
    auto capture = [&](int offset) { return stitch.ingest_capture(page.pixels.crop(page.capture.offset(0, offset)), page.crop); };
    if (capture(0) != ScrollStep::Started) throw std::runtime_error("No initial viewport");
    // In the overlay cases the source moves exactly the calibrated
    // distance, either one pixel per unit or 48 pixels per detent.
    ScrollAutoPilot pilot(stitch.viewport_length(), overlay && !detents ? 240 : 96, 0, true);
    struct Frame { int sampled, offset, length; bool lost; };
    std::deque<Frame> pending;
    int next_capture = delivery.phase;
    int source = 0, displayed = 0;
    int last_input = -2, confirmed = -1;
    bool appeared = false, probed = false;
    // Run a virtual clock. Image capture, UI delivery and wheel timers are
    // independent, including ticks which deliver an unchanged source.
    for (int time = 0; time < 45000 && pilot.end() == AutoScrollEnd::None; time += 16) {
        if (time >= next_capture) {
            next_capture += delivery.interval;
            bool lost = false;
            if (overlay && !appeared && source > page.crop.height() / 3 && source < end &&
                source == stitch.position() && time - last_input >= 128) {
                // A full-width popup appears after a confirmed step and
                // stays on screen until the next wheel event.
                Image cover(page.capture.width(), page.capture.height(), 0xff926435);
                if (stitch.ingest_capture(std::move(cover), page.crop) != ScrollStep::LostOverlap)
                    throw std::runtime_error("Popup unexpectedly advanced the article");
                appeared = lost = true;
            } else if (source != stitch.position()) {
                if (capture(source) != ScrollStep::Extended || stitch.position() != source)
                    throw std::runtime_error("Lost or misaligned a scroll step");
            }
            pending.push_back({time, stitch.position(), stitch.viewport_length(), lost});
        }
        while (!pending.empty() && pending.front().sampled + delivery.delay <= time) {
            const auto frame = pending.front();
            pending.pop_front();
            confirmed = frame.sampled;
            if (frame.lost) pilot.observe(time, displayed, true);
            else if (frame.offset != displayed) {
                displayed = frame.offset;
                pilot.set_viewport(frame.length);
                pilot.observe(time, displayed, false, ScrollEdge::End);
            }
        }
        if (time % 32) continue;
        const int wheel = pilot.next(time, confirmed > last_input);
        if (!wheel) continue;
        if (wheel > 0) throw std::runtime_error("Unexpected reversal on an inverted control");
        if (appeared && pilot.finding_overlap()) probed = true;
        if (!detents && wheel <= -120) throw std::runtime_error("Late frame forced a whole detent");
        source = std::min(end, source - (detents ? wheel / 120 * 48 : wheel));
        last_input = time;
    }
    if (overlay && !probed) throw std::runtime_error("Did not try a short step after the popup");
    if (pilot.end() != AutoScrollEnd::Edge || source != end || displayed != end || confirmed <= last_input)
        throw std::runtime_error("End was not confirmed at the last visible position");
    const auto output = stitch.take_output();
    if (output.width() != page.crop.width() || output.height() != end + page.crop.height())
        throw std::runtime_error("Unexpected export dimensions");
    for (int y = 0; y < output.height(); ++y) {
        const auto* expected = page.pixels.row(page.capture.top + page.crop.top + y) + page.capture.left + page.crop.left;
        if (!std::equal(output.row(y), output.row(y) + output.width(), expected))
            throw std::runtime_error("Mismatch in the assembled article");
    }
}
} // namespace

void check_wheel_delivery() {
    const Article vertical{scroll_fixture::article(320, 560 + 1500, 9876), {16, 0, 304, 560}, {0, 150, 288, 370}};
    const Article horizontal{scroll_fixture::article(560, 320 + 1500, 9876), {150, 0, 370, 320}, {0, 16, 220, 304}};
    int count = 0;
    for (const auto* page : {&vertical, &horizontal}) {
        for (bool detents : {false, true}) {
            scroll(*page, {32, 0, 0}, 391, detents, true);
            scroll(*page, {64, 48, 16}, 391, detents, true);
            count += 2;
        }
        for (int interval : {32, 64, 96, 192, 256, 304, 352, 448, 512, 576, 624, 704, 816, 960}) {
            for (int delay : {0, 48, 160, 240, 288, 352, 416, 512}) {
                for (int phase = 0; phase < interval; phase += 64) {
                    try {
                        scroll(*page, {interval, delay, phase}, 391, false);
                        scroll(*page, {interval, delay, phase}, 1500, false);
                        scroll(*page, {interval, delay, phase}, 391, true);
                        count += 3;
                    } catch (...) {
                        std::fprintf(stderr, "%s interval=%d delay=%d phase=%d after %d cases\n",
                                     page == &vertical ? "vertical" : "horizontal", interval, delay, phase, count);
                        throw;
                    }
                }
            }
        }
    }
    std::printf("Verified %d delayed scrolls, positions and complete output pixels\n", count);
}
