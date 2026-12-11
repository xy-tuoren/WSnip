#include "win/long_shot_layout.hpp"

namespace wsnip::win {
namespace {
struct Placement { Rect area; Rect frame; bool trailing; bool below; };

Rect place(const Placement& part, int width, int height) {
    if (width <= 0 || height <= 0 || width > part.area.width() || height > part.area.height()) return {};
    const int x = std::clamp(part.trailing ? part.frame.left - width : part.frame.right - width,
                             part.area.left, part.area.right - width);
    const int y = std::clamp(part.below ? part.frame.bottom : part.frame.top,
                             part.area.top, part.area.bottom - height);
    return {x, y, x + width, y + height};
}
} // namespace

AutoScrollTargets auto_scroll_targets(Rect selection, Rect client, int dpi) {
    if (selection.empty()) return {};
    const auto scale = [dpi](int dip) { return (dip * dpi + 48) / 96; };
    const Rect clipped = intersect(selection, client);
    if (!clipped.empty() && clipped.width() >= std::min(scale(48), selection.width() / 2) &&
        clipped.height() >= std::min(scale(48), selection.height() / 2)) selection = clipped;
    const auto at = [selection](int x, int y) {
        return Point{selection.left + selection.width() * x / 100, selection.top + selection.height() * y / 100};
    };
    if (selection.width() < scale(120)) return {{at(50, 55)}, 1};
    return {{at(56, 55), at(30, 52), at(78, 52)}, 3};
}

Rect scroll_hint_badge(Point selection, int dpi, int text_width) {
    const auto scale = [dpi](int n) { return (n * dpi + 48) / 96; };
    if (std::min(selection.x, selection.y) < scale(46)) return {};
    const int height = scale(34), full = scale(50) + text_width;
    const int width = text_width > 0 && selection.x >= full + scale(16) ? full : height;
    const int left = (selection.x - width) / 2, top = (selection.y - height) / 2;
    return {left, top, left + width, top + height};
}

ScrollEdgeMarker scroll_edge_marker(Rect image, bool horizontal, bool at_start, int dpi, Point text_size) {
    if (image.empty()) return {};
    const auto scale = [dpi](int n) { return (n * dpi + 48) / 96; };
    const int inset = std::min(scale(3), (horizontal ? image.width() : image.height()) / 2);
    ScrollEdgeMarker mark;
    if (horizontal) {
        const int x = at_start ? image.left + inset : image.right - 1 - inset;
        mark.from = {x, image.top}; mark.to = {x, image.bottom - 1};
    } else {
        const int y = at_start ? image.top + inset : image.bottom - 1 - inset;
        mark.from = {image.left, y}; mark.to = {image.right - 1, y};
    }
    const int w = text_size.x + scale(12), h = text_size.y + scale(4), gap = scale(3);
    const int x = horizontal && !at_start ? mark.from.x - gap - w : mark.from.x + gap;
    const int y = !horizontal && !at_start ? mark.from.y - gap - h : mark.from.y + gap;
    const Rect label{x, y, x + w, y + h};
    if (intersect(label, image) == label) mark.label = label;
    return mark;
}

LongShotLayout layout_long_shot(Rect selection, Rect work, int dpi, bool horizontal) {
    LongShotLayout layout;
    if (selection.empty() || work.empty()) return layout;
    const auto scale = [dpi](int value) { return (value * dpi + 48) / 96; };
    const Rect frame = selection.inflated(scale(9));
    const Placement below{{work.left, std::max(work.top, frame.bottom), work.right, work.bottom}, frame, false, true};
    const Placement above{{work.left, work.top, work.right, std::min(work.bottom, frame.top)}, frame, false, false};
    const Placement right{{std::max(work.left, frame.right), work.top, work.right, work.bottom}, frame, false, false};
    const Placement left{{work.left, work.top, std::min(work.right, frame.left), work.bottom}, frame, true, false};
    const std::array parts{below, above, right, left};
    const int pad = scale(6), status_h = scale(38), button_h = scale(29), unit = scale(79), gap = scale(3);
    int columns = 0;
    for (int count = scroll_button_count; count >= 1 && !columns; --count) {
        const int rows = (scroll_button_count + count - 1) / count;
        const int width = std::max(scale(160), count * unit + (count - 1) * gap + 2 * pad);
        const int height = rows * button_h + (rows - 1) * gap + status_h + 2 * pad;
        for (const auto& part : parts) {
            if (const auto located = place(part, width, height); !located.empty()) {
                layout.controls = located;
                columns = count;
                break;
            }
        }
    }
    if (!columns) return layout;
    const int width = layout.controls.width();
    const int button_w = (width - 2 * pad - (columns - 1) * gap) / columns;
    layout.status = {pad + scale(3), pad, width - pad - scale(3), pad + status_h};
    for (int i = 0; i < scroll_button_count; ++i) {
        const int x = pad + i % columns * (button_w + gap);
        const int y = pad + status_h + i / columns * (button_h + gap);
        layout.buttons[i] = {x, y, x + button_w, y + button_h};
    }
    const std::array preferred = horizontal ? std::array{below, above, right, left} : std::array{right, left, below, above};
    for (auto part : preferred) {
        if (!intersect(part.area, layout.controls).empty()) {
            const Rect room = part.area;
            const Rect occupied = layout.controls.inflated(scale(6));
            // Try the portion beside the controls as well as the space above and below them.
            const std::array rest{Rect{room.left, room.top, occupied.left, room.bottom},
                                  Rect{occupied.right, room.top, room.right, room.bottom},
                                  Rect{room.left, room.top, room.right, occupied.top},
                                  Rect{room.left, occupied.bottom, room.right, room.bottom}};
            int largest = 0;
            for (auto next : rest) {
                next = intersect(next, room);
                if (next.width() < scale(104) || next.height() < scale(84)) continue;
                const int pixels = std::min(next.width(), scale(horizontal ? 382 : 156)) *
                                   std::min(next.height(), scale(horizontal ? 148 : 380));
                if (pixels > largest) { part.area = next; largest = pixels; }
            }
            if (!largest) continue;
        }
        const int w = std::min(part.area.width(), scale(horizontal ? 382 : 156));
        const int h = std::min(part.area.height(), scale(horizontal ? 148 : 380));
        if (w < scale(104) || h < scale(84)) continue;
        if (part.area.left >= frame.right) part.frame.right = part.area.left + w;
        layout.preview = place(part, w, h);
        if (layout.preview.empty()) continue;
        layout.thumb = {pad, scale(34), w - pad, h - scale(25)};
        break;
    }
    return layout;
}

} // namespace wsnip::win
