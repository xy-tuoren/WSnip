#include "core/visual_snap.hpp"

#include <iostream>
#include <stdexcept>

using namespace wsnip;

namespace {

void check(bool result, const char* message) {
    if (!result) throw std::runtime_error(message);
}

void fill(Image& image, Rect r, uint32_t color) {
    for (int y = r.top; y < r.bottom; ++y) std::fill(image.row(y) + r.left, image.row(y) + r.right, color);
}

void fill_rounded(Image& image, Rect r, int radius, uint32_t color) {
    for (int y = r.top; y < r.bottom; ++y) for (int x = r.left; x < r.right; ++x) {
        const int dx = x - std::clamp(x, r.left + radius, r.right - 1 - radius);
        const int dy = y - std::clamp(y, r.top + radius, r.bottom - 1 - radius);
        if (dx * dx + dy * dy <= radius * radius) image.row(y)[x] = color;
    }
}

void browser_regions() {
    Image desktop(1200, 720, 0xfff5f5f5);
    const Rect browser{24, 16, 1176, 704};
    const Rect drawer{670, 76, browser.right, browser.bottom};
    const Rect card{710, 295, 1118, 539};
    fill(desktop, browser, 0xff888888);
    fill(desktop, {browser.left, browser.top, browser.right, drawer.top}, 0xff383838);
    fill(desktop, drawer, 0xfffafafa);
    fill(desktop, card, 0xffeee4e4);
    for (int y = 90; y < 194; y += 8) fill(desktop, {720, y, 1134, y + 2}, 0xff777777);
    for (int y = 570; y < 650; y += 8) fill(desktop, {720, y, 1134, y + 2}, 0xff777777);

    check(visual_snap_rect(desktop, browser, {965, 252}) == drawer,
          "A docked drawer should keep its exact right and lower boundaries beyond dense text lines");
    check(visual_snap_rect(desktop, browser, {905, 421}) == card,
          "A smaller verified card is preferred over its enclosing drawer");
    check(visual_snap_rect(desktop, browser, {browser.right, 480}).empty(),
          "A scope's right edge is exclusive even if other image pixels exist there");
}

void scaled_and_faint_panels() {
    Image desktop(1000, 680, 0xff404040);
    const Rect native_control{51, 28, 941, 623};
    const Rect card{191, 96, 653, 541};
    fill_rounded(desktop, card, 29, 0xfff8f8f8);
    check(visual_snap_rect(desktop, native_control, {417, 326}, 144) == card,
          "150% DPI should tolerate rounded corners and snap at physical pixel boundaries");

    Image dark(712, 480, 0xff1e2022);
    const Rect sidebar{0, 0, 247, 480};
    fill(dark, sidebar, 0xff202224);
    check(visual_snap_rect(dark, dark.bounds(), {88, 388}) == sidebar,
          "A faint, continuous edge can close a full-height sidebar against the window");
}

void reject_open_edges() {
    Image desktop(450, 360, 0xfff2f2f2);
    const uint32_t ink = 0xff333333;
    fill(desktop, {90, 138, 92, 210}, ink);
    fill(desktop, {330, 138, 332, 210}, ink);
    fill(desktop, {167, 90, 273, 92}, ink);
    fill(desktop, {167, 270, 273, 272}, ink);
    check(visual_snap_rect(desktop, desktop.bounds(), {220, 174}).empty(),
          "Unrelated ray intersections must not produce a selection without a continuous perimeter");

    uint32_t rng = 19;
    for (auto& pixel : desktop.pixels()) {
        rng = rng * 1664525u + 1013904223u;
        pixel = 0xff000000u | rng >> 8;
    }
    check(visual_snap_rect(desktop, desktop.bounds(), {225, 180}).empty(),
          "Pixel texture should not be treated as a verified boundary");
}

void stable_hover() {
    VisualSnapTrail trail;
    const Rect window{0, 0, 700, 570};
    const Rect panel{350, 20, 700, 570};
    const Rect card{392, 100, 656, 316};
    const Point inside{514, 223};
    check(trail.resolve(window, inside, panel) == panel, "Initial panel is accepted");
    check(trail.resolve(window, inside, card) == card, "A verified nested card can replace its parent");
    check(trail.resolve(window, inside) == card && trail.resolve(window, inside, panel) == card,
          "Failed probes and coarser matches do not make the highlight jump out");
    check(trail.resolve(window, inside, {391, 90, 640, 312}) == card &&
          trail.resolve(window, inside, {393, 101, 655, 315}) == card,
          "Overlaps and near-identical matches do not move the verified bounds");
    check(trail.resolve(window, {575, 320}) == panel, "Leaving the card restores its verified parent");
    check(trail.resolve({210, 0, 610, 570}, inside) == Rect{210, 0, 610, 570}, "Changing native scope resets the trail");
    trail.reset();
    check(trail.resolve(window, inside) == window, "Reset clears previously matched regions");
}

} // namespace

int main() {
    try {
        browser_regions();
        scaled_and_faint_panels();
        reject_open_edges();
        stable_hover();
        std::cout << "Visual snap tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Visual snap tests failed: " << error.what() << '\n';
        return 1;
    }
}
