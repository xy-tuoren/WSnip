#include "core/scroll_auto_pilot.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace {
using namespace wsnip;
void expect(bool value, const char* message) { if (!value) throw std::runtime_error(message); }

enum class Page { Smooth, Detents, Delayed, Still };
void replay(Page page) {
    constexpr int viewport = 224, bottom = 1537;
    ScrollAutoPilot pilot(viewport, 96, 0);
    int position = 0, confirmed = 0, detents = 0, samples = 0, largest_step = 0;
    auto ended = AutoScrollEnd::None;
    for (uint64_t time = 0; time < 65'000; time += 32) {
        const int delta = pilot.next(time);
        expect(delta >= 0, "An aligned document should never be scrolled backwards");
        if (delta == 120) ++detents;
        if (delta && page != Page::Still) {
            const int travel = page == Page::Detents ? (delta / 120) * 48 : std::max(1, delta * 2);
            const int limit = page == Page::Delayed && time < 1250 ? 160 : bottom;
            position = std::clamp(position + travel, 0, limit);
        }
        if (++samples % 3 == 0 && confirmed != position) {
            largest_step = std::max(largest_step, position - confirmed);
            confirmed = position;
            pilot.observe(time, position, false);
        }
        if ((ended = pilot.end()) != AutoScrollEnd::None) {
            expect(time >= 1500 && pilot.next(time + 5000) == 0, "End detection left too early or sent more input");
            break;
        }
    }
    if (page == Page::Still) {
        expect(ended == AutoScrollEnd::NoMovement && detents > 0, "Unscrollable control needs a full-detent trial");
    } else {
        expect(ended == AutoScrollEnd::Bottom && confirmed == bottom, "Capture must reach the true end, including delayed content");
        expect(largest_step < viewport, "Adaptive scrolling should retain an overlapping frame");
        if (page == Page::Detents) expect(detents > 1, "Controls that discard partial deltas need whole detents");
    }
}

void recover(bool realign, bool resume_while_settling) {
    ScrollAutoPilot pilot(480, 144, 600);
    expect(pilot.next(0) > 0 && pilot.next(32) > 0, "Start the first step");
    pilot.observe(64, 600, true);
    uint64_t first_back = 0, last_back = 0;
    int bursts = 0;
    for (uint64_t time = 64; time < 7000; time += 32) {
        if (resume_while_settling && time == 448) pilot.observe(time, 640, false);
        const int command = pilot.next(time);
        if (resume_while_settling && command > 0) {
            expect(!first_back && !pilot.finding_overlap(), "An animation that settles should not need a reverse wheel");
            return;
        }
        if (command < 0) {
            expect(time >= 864, "Give transient content a chance to settle before reversing");
            if (!first_back || time - last_back > 100) ++bursts;
            if (!first_back) first_back = time;
            last_back = time;
            if (realign) pilot.observe(time, 600, false); // Same source viewport is also a valid recovery.
        } else if (command > 0) {
            expect(realign && first_back && !pilot.finding_overlap(), "No forward input until a verified alignment");
            return;
        }
        if (pilot.end() != AutoScrollEnd::None) {
            expect(!realign && !resume_while_settling && bursts == 2 && pilot.end() == AutoScrollEnd::Lost,
                   "Two unsuccessful reverse attempts must hand control back to the user");
            return;
        }
        if (!realign && !resume_while_settling) pilot.observe(time, 600, true); // Repeated unmatched frames must not reset the timeout.
    }
    throw std::runtime_error("Recovery did not resolve");
}
}

void verify_scroll_auto_pilot() {
    for (auto page : {Page::Smooth, Page::Detents, Page::Delayed, Page::Still}) replay(page);
    recover(true, false);
    recover(false, false);
    recover(false, true);
}
