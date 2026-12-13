#include "core/scroll_auto_pilot.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <stdexcept>
#include <utility>

namespace {
using namespace wsnip;
void expect(bool value, const char* message) { if (!value) throw std::runtime_error(message); }

void manual_direction() {
    for (int sign : {1, -1}) {
        const auto forward = sign > 0 ? ScrollEdge::End : ScrollEdge::Start;
        const auto backward = sign > 0 ? ScrollEdge::Start : ScrollEdge::End;
        for (bool inverted : {false, true}) {
            ScrollDirection direction;
            direction.moved(0, sign);
            direction.wheel(0, -sign);
            expect(direction.edge() == forward, "ordinary manual scrolling follows confirmed movement only");
            direction.stopped(0, inverted);
            direction.moved(0, -402 * sign);
            for (int i = 1; i <= 4; ++i) direction.moved(16 * i, 12 * sign);
            direction.reached(68, forward);
            expect(direction.edge() == backward, "residual Auto frames cannot undo a larger position change");
            direction.moved(200, 354 * sign);
            expect(direction.edge() == backward, "zero net travel preserves the last observed direction");
            direction.moved(249, sign);
            expect(direction.edge() == forward, "a real reversal can outweigh the first manual movement");
            direction.stopped(1000, inverted);
            const int units = inverted ? -sign : sign;
            direction.wheel(1000, -units);
            direction.moved(1080, 48 * sign);
            direction.reached(1081, forward);
            expect(direction.edge() == backward, "manual wheel beats a late forward frame or stale edge");
            direction.wheel(1100, units);
            direction.moved(1249, -48 * sign);
            direction.wheel(1249, 0);
            expect(direction.edge() == forward, "a second user wheel immediately changes course");
            direction.moved(1250, -sign);
            direction.wheel(1251, units);
            expect(direction.edge() == backward, "after settling a single pixel can override wheel direction");
            direction.reached(1300, forward);
            expect(direction.edge() == forward, "a subsequent confirmed edge can determine the next direction");
        }
    }
}

void yield_on_reverse() {
    for (int sign : {1, -1}) {
        const auto target = sign > 0 ? ScrollEdge::End : ScrollEdge::Start;
        ScrollAutoPilot pilot(1200, 96, 0, false, 1, target);
        expect(pilot.next(0) * sign > 0, "probe the requested direction");
        pilot.set_viewport(600);
        pilot.observe(100, -300 * sign, false);
        expect(pilot.reversed() && !pilot.yield_movement(), "first inverted motion calibrates, even beyond rebound range");
        pilot.observe(200, -180 * sign, false);
        pilot.observe(300, -380 * sign, false);
        expect(!pilot.yield_movement(), "one third of the actual article still allows a rebound");
        pilot.observe(400, -320 * sign, false);
        pilot.observe(500, -400 * sign, false);
        expect(!pilot.yield_movement(), "forward motion separates two rebounds");
        auto recovery = pilot;
        pilot.observe(550, -400 * sign, false);
        pilot.observe(600, -530 * sign, false);
        expect(pilot.yield_movement() == -210 * sign && !pilot.next(1800) && !pilot.next(2200) &&
               pilot.end() == AutoScrollEnd::None, "continuous reversal surrenders input without declaring the page end");
        recovery.observe(600, -400 * sign, true);
        recovery.next(1500);
        recovery.observe(1600, -680 * sign, false);
        expect(!recovery.yield_movement(), "automatic recovery is not a manual reversal");
        recovery.observe(1650, -980 * sign, false);
        expect(!recovery.yield_movement(), "wait for fresh forward progress after recovery");
    }
}

void preview_handoff() {
    for (const int sign : {1, -1}) for (const int viewport : {120, 220, 384, 1200}) {
        const auto edge = sign > 0 ? ScrollEdge::End : ScrollEdge::Start;
        ScrollAutoPilot pilot(viewport, 144, 0, false, 1, edge);
        const int probe = pilot.next(0);
        expect(probe * sign > 0, "a new session can send its first probe immediately");
        pilot.observe(32, probe, false);
        expect(!pilot.next(400), "observe the settled probe");
        const int first = pilot.next(432);
        expect(first * sign > 0, "a verified direction enables a fractional burst");
        pilot.expect_wheel(first);
        pilot.observed_wheel(first);
        pilot.observe(464, probe + first, false);
        auto regular = pilot, late = pilot, unsampled = pilot;
        expect(!pilot.next(464) && !pilot.next(480), "leave the newly presented frame free for user input");
        const auto quota = [sign](ScrollAutoPilot& state, int interval, bool sampled) {
            int sum = 0, count = 0;
            for (int tick = 432 + interval; count < 47; tick += interval) {
                const int amount = sign * state.next(tick, sampled);
                if (!amount) break;
                expect(amount > 0 && amount <= 30, "the first delayed pulse still respects the fractional limit");
                sum += amount;
                ++count;
            }
            expect(sum > 0 && count < 47, "the burst must resume and settle");
            return std::pair{sum, count};
        };
        const auto normal = quota(regular, 64, true), delayed = quota(pilot, 64, true);
        const auto slow = quota(late, 320, true);
        expect(quota(unsampled, 320, false) == normal, "a late timer without a fresh frame cannot increase the pulse");
        expect(delayed.first == normal.first && delayed.second <= normal.second && slow.first == normal.first &&
               slow.second <= normal.second,
               "a handoff opportunity cannot increase or drop the remaining movement");
        if (viewport == 120)
            expect(delayed.second < normal.second && slow.second < normal.second, "combine small delayed inputs within the same budget");
    }
}

void slow_wheel_delivery() {
    // The page paints each wheel immediately, then keeps the UI thread busy.
    // Include the short horizontal crop and the smooth vertical desktop case.
    for (int sign : {1, -1}) for (bool inverted : {false, true}) for (int length : {84, 220}) {
        const auto target = sign > 0 ? ScrollEdge::End : ScrollEdge::Start;
        const int limit = length == 84 ? 48 : 391;
        const uint64_t deadline = length == 84 ? 10000 : 16000;
        ScrollAutoPilot pilot(length, 192, 0, inverted, 1, target);
        int position = 0;
        uint64_t now = 0, arrived = 0;
        for (; now < deadline; now += 32) {
            const int delta = pilot.next(now);
            if (pilot.end() != AutoScrollEnd::None) break;
            if (!delta) continue;
            const int travel = sign * (inverted ? -delta : delta);
            expect(travel > 0 && travel <= 30, "slow smooth wheels must stay fractional and keep their direction");
            pilot.expect_wheel(delta);
            expect(!pilot.next(now + 160, false), "do not combine with an outstanding unsampled wheel");
            pilot.observed_wheel(delta);
            now += 335;
            if (position == limit) continue;
            position = std::min(limit, position + travel);
            pilot.observe(now, sign * position, false, target);
            if (position == limit) arrived = now;
        }
        expect(arrived && now - arrived >= 1500 && now < deadline && pilot.end() == AutoScrollEnd::Edge,
               "a busy UI must reach and verify the exact edge inside the original time limit");
    }
}

void coalesced_wheels() {
    for (int sign : {1, -1}) for (bool inverted : {false, true}) {
        const auto target = sign > 0 ? ScrollEdge::End : ScrollEdge::Start;
        ScrollAutoPilot pilot(288, 96, 460 * sign, inverted, 1, target);
        const int probe = pilot.next(0);
        pilot.expect_wheel(probe);
        pilot.observed_wheel(probe);
        pilot.observe(32, 480 * sign, false);
        expect(!pilot.next(400), "allow an initial stationary sample");
        const int forward = pilot.next(432);
        expect(forward * sign * (inverted ? -1 : 1) > 0, "continue in the calibrated direction");
        pilot.expect_wheel(forward);
        auto normal = pilot, delayed = pilot, still = pilot;
        normal.observed_wheel(forward);
        normal.observe(480, 433 * sign, false);
        expect(!normal.yield_movement(), "an observed small rebound is still permitted");

        // An untagged -60 and a tagged +13 reached the original window
        // as one tagged -47. Neither low-level callback was delivered.
        expect(!pilot.next(464, false), "wait for a sample after a missing wheel notification");
        pilot.observe(480, 433 * sign, false);
        expect(pilot.yield_movement() == -47 * sign && !pilot.next(512),
               "a verified reverse displacement takes priority when the hook was missed");
        auto merged = delayed;
        merged.observed_wheel(-47 * sign);
        merged.observe(480, 433 * sign, false);
        expect(merged.yield_movement() == -47 * sign, "a different delta cannot acknowledge the command");
        expect(!delayed.next(464, false), "no second pending injection");
        delayed.observed_wheel(forward);
        expect(delayed.next(496, false) != 0, "normal cadence resumes after a delayed callback");
        still.observe(464, 480 * sign, false);
        expect(!still.yield_movement() && still.next(496, true) != 0, "a sampled stationary page can still advance");
        auto first = ScrollAutoPilot(288, 96, 0, false, 1, target);
        first.expect_wheel(first.next(0));
        first.observe(32, -47 * sign, false);
        expect(first.reversed() && !first.yield_movement(), "calibrate a missed first probe without handing off");
    }
}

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
            pilot.observe(time, position, false, ScrollEdge::End);
        }
        if ((ended = pilot.end()) != AutoScrollEnd::None) {
            expect(time >= 1500 && pilot.next(time + 5000) == 0, "End detection left too early or sent more input");
            break;
        }
    }
    if (page == Page::Still) {
        expect(ended == AutoScrollEnd::NoMovement && detents > 0, "Unscrollable control needs a full-detent trial");
    } else {
        expect(ended == AutoScrollEnd::Edge && confirmed == bottom, "Capture must reach the true end, including delayed content");
        expect(largest_step < viewport, "Adaptive scrolling should retain an overlapping frame");
        if (page == Page::Detents) expect(detents > 1, "Controls that discard partial deltas need whole detents");
    }
}

void probe_panes(int scrollable_pane) {
    constexpr int viewport = 320, end = 240;
    ScrollAutoPilot pilot(viewport, 96, 0, false, 3);
    int position = 0;
    std::array<int, 3> fractional{}, detents{};
    for (uint64_t time = 0; time < 12'000; time += 32) {
        const int delta = pilot.next(time);
        const int probe = pilot.probe_index();
        expect(delta >= 0 && probe <= scrollable_pane, "Never try another pane after the document moves");
        if (delta) {
            ++(delta == 120 ? detents : fractional)[probe];
            // The third pane scrolls only with a full detent. The middle pane in
            // the other replay takes fractional input, even after the first pane was still.
            if (probe == scrollable_pane && (scrollable_pane != 2 || delta == 120) && position < end) {
                position = std::min(end, position + delta);
                pilot.observe(time, position, false, ScrollEdge::End);
            }
        }
        if (pilot.end() == AutoScrollEnd::None) continue;
        expect(pilot.end() == AutoScrollEnd::Edge && position == end, "Find the pane and stop at its end");
        for (int skipped = 0; skipped < scrollable_pane; ++skipped) {
            expect(fractional[skipped] == 1 && detents[skipped] == 1, "Try both styles of wheel input at each still pane");
        }
        expect(fractional[scrollable_pane] > 0, "Reset wheel granularity at the next pane");
        return;
    }
    throw std::runtime_error("Auto-scroll did not find the scrollable pane");
}

void recover(bool realign, bool resume_while_settling) {
    ScrollAutoPilot pilot(480, 144, 600);
    const auto requested = pilot.next(0);
    expect(requested > 0, "Start the first step");
    int reversed = 0;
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
            reversed -= command;
            expect(reversed <= requested, "Recovery must never exceed the lost forward step");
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
            expect(!realign && !resume_while_settling && bursts == 2 && reversed == requested && pilot.end() == AutoScrollEnd::Lost,
                   "Two unsuccessful reverse attempts must hand control back to the user");
            return;
        }
        if (!realign && !resume_while_settling) pilot.observe(time, 600, true); // Repeated unmatched frames must not reset the timeout.
    }
    throw std::runtime_error("Recovery did not resolve");
}

void delayed_captures() {
    // The source responds immediately but capture and delivery to the UI
    // can both take longer than the usual settling interval.
    struct Sample { int time, position; };
    struct Timing { int interval, delivery, phase; };
    constexpr Timing cases[]{{32, 0, 0}, {80, 320, 0}, {352, 16, 288}, {576, 64, 288}, {960, 512, 320}};
    for (const auto [interval, delivery, phase] : cases) for (bool detents : {false, true}) {
        constexpr int viewport = 288, end = 1500;
        ScrollAutoPilot pilot(viewport, 96, 0, true);
        int source = 0, last_frame = 0, preview = 0, next_frame = phase;
        int checked = -1, last_wheel = -2;
        std::deque<Sample> pending;
        for (int now = 0; now < 60000 && pilot.end() == AutoScrollEnd::None; now += 16) {
            if (now >= next_frame) {
                expect(source - last_frame < viewport, "a slow capture must keep enough overlap");
                last_frame = source;
                pending.push_back({now, source});
                next_frame += interval;
            }
            while (!pending.empty() && pending.front().time + delivery <= now) {
                const auto sample = pending.front();
                pending.pop_front();
                checked = sample.time;
                if (preview == sample.position) continue;
                preview = sample.position;
                pilot.observe(now, preview, false, ScrollEdge::End);
            }
            if (now % 32) continue;
            const int delta = pilot.next(now, checked > last_wheel);
            if (!delta) continue;
            expect(delta < 0 && (detents || delta > -120),
                   "a late preview cannot reverse the remembered direction or force detent mode");
            source = std::min(end, source - (detents ? delta / 120 * 48 : delta));
            last_wheel = now;
        }
        expect(pilot.end() == AutoScrollEnd::Edge && source == end && preview == end,
               "only confirm the edge after a final stationary sample");
    }

    ScrollAutoPilot pending(288, 96, 0);
    expect(pending.next(0) > 0, "start a fractional probe");
    for (uint64_t now = 32; now < 3000; now += 32)
        expect(!pending.next(now, false) && pending.end() == AutoScrollEnd::None,
               "no elapsed timeout substitutes for a post-wheel frame");
}

void late_settling_frames() {
    for (const auto direction : {ScrollEdge::Start, ScrollEdge::End}) for (bool inverted : {false, true}) {
        const int sign = (direction == ScrollEdge::End) != inverted ? 1 : -1;
        const int offset = direction == ScrollEdge::End ? 1 : -1;
        ScrollAutoPilot jump(220, 96, 0, inverted, 1, direction);
        expect(jump.next(0) == sign * 27, "Start with the measured fractional trial");
        expect(!jump.next(256) && jump.next(288) == sign * 120, "The first sample was stationary");
        jump.observe(320, offset * 27, false, direction);
        jump.observe(416, offset * 147, false, direction);
        expect(!jump.next(608) && jump.next(640) == sign * 120, "Continue on the verified axis");
        expect(!jump.next(896), "Wait before sending another step");
        // The previous step snapped to a distant section. Its frame arrived
        // after the quiet interval and before the next wheel was sent.
        jump.observe(912, offset * 147, true);
        expect(!jump.next(1696) && !jump.next(1728) && jump.next(1760) == -sign * 120,
               "A delayed jump must return the last whole detent even between two steps");
        jump.observe(1792, offset * 147, false);
        expect(!jump.finding_overlap() && jump.next(1824) == sign * 120, "Resume after recovering the viewport");

        ScrollAutoPilot slow(220, 96, 0, inverted, 1, direction);
        const auto trial = slow.next(0);
        expect(trial == sign * 27 && !slow.next(256), "Delay the first partial response past quiet time");
        slow.observe(272, offset * 27, false, direction);
        expect(slow.direction_confirmed() && slow.next(288) == 0, "Wait for late calibrated motion to settle");
        int delta = 0;
        for (uint64_t t = 320; !delta && t < 1024; t += 32) delta = slow.next(t);
        expect(delta * sign > 0 && std::abs(delta) < 120, "A late partial response still rules out whole detents");
    }
}

// A delayed animation covers an already verified step. Backing out the
// whole burst would scroll the user away from the last known position.
void after_verified_motion(bool reversed, ScrollEdge target, bool detents) {
    const int direction = target == ScrollEdge::End ? 1 : -1;
    const int sign = reversed ? -direction : direction;
    const int viewport = detents ? 240 : 300;
    ScrollAutoPilot pilot(viewport, detents ? 96 : 240, 0, reversed, 1, target);
    uint64_t time = 0;
    int position = 0;
    const auto apply = [&](int units) {
        position += direction * (detents ? units / 120 * 48 : units);
        pilot.observe(time + 8, position, false, target);
    };
    const int trial = sign * pilot.next(time);
    expect(trial > 0 && trial < 120, "start with the fractional trial");
    if (detents) {
        expect(!pilot.next(288) && sign * pilot.next(320) == 120, "a whole detent is needed");
        time = 320;
        apply(120);
    } else apply(trial);
    const int start = position;
    time += 288;
    expect(!pilot.next(time), "allow the last preview to settle");
    const int step = detents ? 240 : 120;
    for (int sent = 0; sent < step;) {
        time += 32;
        const int units = sign * pilot.next(time);
        expect(units > 0 && sent + units <= step, "calibrated burst");
        sent += units;
        if (sent < step) apply(units);
    }
    // A lost last wheel has no confirmed destination. Recover normally.
    auto partial = pilot;
    partial.observe(time + 8, position, true);
    expect(!partial.next(time + 832) && sign * partial.next(time + 864) < 0, "back out an unconfirmed step");
    apply(detents ? 120 : 15);
    expect(direction * (position - start) == viewport * 2 / 5, "a complete step was captured");
    const int verified = position;
    const auto lost = time + 232;
    auto inaccurate = pilot;
    inaccurate.observe(time + 64, verified + direction * 4, false, target);
    inaccurate.observe(lost, verified + direction * 4, true);
    expect(!inaccurate.next(lost + 832) && sign * inaccurate.next(lost + 864) < 0,
           "do not probe when the motion exceeded the calibrated distance");
    pilot.observe(lost, verified, true);
    expect(!pilot.next(lost + 799) && !pilot.next(lost + 800), "allow an overlay to clear");
    expect(pilot.finding_overlap() && !pilot.next(lost + 832, false), "a stale capture cannot authorize a probe");
    auto waiting = pilot;
    const int probe = sign * waiting.next(lost + 864);
    expect(probe > 0 && probe <= (detents ? 120 : 30), "a verified step gets a short forward probe");
    waiting.observe(lost + 880, verified, false);
    expect(!waiting.finding_overlap() && !waiting.yield_movement() && waiting.reversed() == reversed,
           "a delayed clean frame resolves the loss without changing direction");
    int forward = 0, back = 0;
    for (uint64_t now = lost + 864; now <= lost + 7000 && pilot.end() == AutoScrollEnd::None; now += 32) {
        const int units = sign * pilot.next(now);
        if (units > 0) {
            expect(!back, "a single probe cannot bounce forever");
            forward += units;
        } else back -= units;
        expect(back <= forward, "never back up into the previously verified step");
    }
    expect(pilot.end() == AutoScrollEnd::Lost && forward == (detents ? 120 : 38) && back == forward,
           "undo only the short probe, then return control");
}

void bounded_recovery() {
    for (const auto target : {ScrollEdge::Start, ScrollEdge::End}) {
        const int sign = target == ScrollEdge::Start ? -1 : 1;
        ScrollAutoPilot pilot(320, 96, 0, false, 1, target);
        for (int attempt = 0; attempt < 3; ++attempt) {
            const uint64_t start = attempt * 1000;
            const auto sent = pilot.next(start);
            expect(sent * sign > 0, "Keep the chosen direction through recovery");
            pilot.observe(start + 32, 0, true);
            pilot.next(start + 864);
            if (attempt == 2) {
                expect(pilot.end() == AutoScrollEnd::Lost && !pilot.next(start + 896),
                       "Repeatedly rejoining at the same point must not loop forever");
                break;
            }
            const auto back = pilot.next(start + 896);
            expect(back * sign < 0 && std::abs(back) <= std::abs(sent), "Back up within the current step");
            pilot.observe(start + 928, 0, false);
        }
    }

    ScrollAutoPilot detent(320, 96, 0);
    detent.next(0);
    detent.next(300);
    expect(detent.next(332) == 120, "Use one whole wheel detent");
    detent.observe(364, 0, true);
    detent.next(1200);
    expect(detent.next(1232) == -120 && !detent.next(2800) && detent.end() == AutoScrollEnd::Lost,
           "A single indivisible detent may only be returned once");
}

void toward_start() {
    for (bool inverted : {false, true}) {
        ScrollAutoPilot pilot(320, 96, 200, false, 1, ScrollEdge::Start);
        int position = 200;
        for (uint64_t now = 0; now < 12000 && pilot.end() == AutoScrollEnd::None; now += 32) {
            const int delta = pilot.next(now);
            if (!now) expect(delta < 0, "Default upward or leftward wheel after a manual prepend");
            if (!delta) continue;
            const auto next = std::max(0, position + (inverted ? -delta : delta));
            if (next != position) pilot.observe(now, next, false);
            position = next;
        }
        expect(position == 0 && pilot.reversed() == inverted && pilot.forward_edge() == ScrollEdge::Start &&
               pilot.end() == AutoScrollEnd::Edge, "Distinguish intended motion from wheel inversion");
    }
}

void wheel_direction() {
    ScrollAutoPilot pilot(320, 96, 0);
    pilot.observe(0, -15, false, ScrollEdge::Start); // A manual frame already in flight before Auto started.
    expect(!pilot.forward_edge() && !pilot.direction_confirmed() && pilot.next(32) > 0, "Wait for an actual forward wheel trial");
    expect(pilot.next(64) == 0 && pilot.next(80) == 0,
           "One unverified wheel is enough until the sampler can capture the turning point");
    pilot.observe(88, -20, false); // Auto restarted over previously captured rows.
    expect(pilot.direction_confirmed() && pilot.reversed(), "Use the first measured displacement even on a revisit");
    pilot.observe(96, -30, false, ScrollEdge::Start);
    expect(pilot.forward_edge() == ScrollEdge::Start && pilot.direction_confirmed() && pilot.reversed(),
           "A first prepend records the real motion and reverses subsequent wheel input");
    pilot.observe(128, -36, false, ScrollEdge::Start);
    pilot.observe(160, 4, false, ScrollEdge::End);
    expect(pilot.forward_edge() == ScrollEdge::End && pilot.reversed(), "Delayed strips must not flip the wheel twice");
    int command = 0;
    for (uint64_t now = 192; now < 1000 && !command; now += 32) command = pilot.next(now);
    expect(command < 0, "Send forward using the corrected sign");
    pilot.observe(1024, 4, true);
    command = 0;
    for (uint64_t now = 1056; now < 2200 && !command; now += 32) command = pilot.next(now);
    expect(command > 0, "Use the opposite of the corrected forward sign to find overlap");

    ScrollAutoPilot recovery(320, 96, 200, true);
    expect(recovery.next(0) < 0, "Resume with the last confirmed wheel direction");
    recovery.observe(32, 200, true);
    recovery.next(864);
    expect(recovery.next(896) > 0, "Recovery really sent a backward step before rejoining");
    recovery.observe(928, 160, false, ScrollEdge::Start);
    expect(!recovery.forward_edge() && !recovery.direction_confirmed() && recovery.reversed(), "An intentional reverse must not calibrate forward");
    expect(recovery.next(960) < 0, "Resume forward after recovery");
    recovery.observe(992, 208, false, ScrollEdge::End);
    expect(recovery.direction_confirmed() && recovery.reversed(), "Growing at the end confirms the remembered direction");
    ScrollAutoPilot changed(320, 96, 0, true);
    changed.next(0);
    changed.observe(32, -15, false, ScrollEdge::Start);
    expect(!changed.reversed(), "Recheck the remembered direction if the target changes its wheel settings");
}

}

void verify_scroll_auto_pilot() {
    for (auto page : {Page::Smooth, Page::Detents, Page::Delayed, Page::Still}) replay(page);
    probe_panes(1);
    probe_panes(2);
    wheel_direction();
    manual_direction();
    yield_on_reverse();
    coalesced_wheels();
    preview_handoff();
    slow_wheel_delivery();
    delayed_captures();
    late_settling_frames();
    for (const auto target : {ScrollEdge::Start, ScrollEdge::End})
        for (bool reversed : {false, true}) for (bool detents : {false, true})
            after_verified_motion(reversed, target, detents);
    bounded_recovery();
    toward_start();
    recover(true, false);
    recover(false, false);
    recover(false, true);
}
