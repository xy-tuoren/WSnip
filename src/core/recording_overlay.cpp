#include "core/recording_overlay.hpp"

#include <cstring>

namespace wsnip {
namespace {
constexpr size_t max_marks = 80;
constexpr size_t max_history = 41;
constexpr int64_t badge_fade = 26 * media_second / 100;

bool overlaps_time(int64_t previous, int64_t now, int64_t start, int64_t end) {
    return previous != now && previous < end && now >= start;
}

uint32_t blend_cursor(uint32_t background, uint32_t pixel) {
    const auto alpha = pixel >> 24;
    uint32_t result = 0xff000000;
    for (unsigned shift : {0u, 8u, 16u}) {
        const auto a = (background >> shift) & 255u;
        const auto b = (pixel >> shift) & 255u;
        result |= ((a * (255u - alpha) + b * alpha + 127u) / 255u) << shift;
    }
    return result;
}
} // namespace

float RecordingInk::opacity(int64_t time) const {
    if (!fades_from) return 1.0f;
    const auto ratio = static_cast<float>(time - *fades_from) / laser_duration;
    return 1.0f - std::clamp(ratio, 0.0f, 1.0f);
}

void RecordingInkHistory::commit(InkMarks marks) {
    undo_.resize(cursor_ + 1);
    undo_.push_back(std::move(marks));
    if (undo_.size() > max_history) undo_.erase(undo_.begin());
    cursor_ = undo_.size() - 1;
}

void RecordingInkHistory::push(Mark mark, std::optional<int64_t> fades_from) {
    if (!mark.has_shape()) return;
    auto next = marks();
    if (next.size() == max_marks) next.erase(next.begin());
    next.push_back({std::make_shared<const Mark>(std::move(mark)), fades_from});
    commit(std::move(next));
}

void RecordingInkHistory::clear() { if (!marks().empty()) commit({}); }
void RecordingInkHistory::undo() { if (can_undo()) --cursor_; }
void RecordingInkHistory::redo() { if (can_redo()) ++cursor_; }

bool RecordingInkHistory::expire(int64_t time) {
    const auto expired = [time](const RecordingInk& item) { return item.opacity(time) <= 0; };
    bool changed = false;
    for (auto& snapshot : undo_) changed |= std::erase_if(snapshot, expired) != 0;
    if (!changed) return false;
    // Remove equivalent neighbors left by expired strokes. Undo after a laser
    // expires still reaches the last meaningful edit and never revives it.
    for (std::size_t i = 1; i < undo_.size();) {
        const auto& prior = undo_[i - 1];
        const auto& next = undo_[i];
        const bool equal = std::equal(prior.begin(), prior.end(), next.begin(), next.end(),
                                     [](const auto& a, const auto& b) { return a.mark == b.mark; });
        if (!equal) { ++i; continue; }
        undo_.erase(undo_.begin() + static_cast<ptrdiff_t>(i));
        if (cursor_ >= i) --cursor_;
    }
    return true;
}

int RecordingInkHistory::next_number() const {
    int result = 1;
    for (const auto& item : marks())
        if (item.mark->tool == Tool::Number) result = std::max(result, item.mark->number + 1);
    return result;
}

bool RecordingOverlay::visible(int64_t time) const {
    if (draft && draft->has_shape()) return true;
    if (ink && std::any_of(ink->begin(), ink->end(), [time](const auto& item) { return item.opacity(time) > 0; })) return true;
    if (badge && time >= badge->time && time < badge->time + badge_duration) return true;
    return std::any_of(clicks.begin(), clicks.end(), [time](const auto& click) {
        return time >= click.time && time < click.time + ripple_duration;
    });
}

bool RecordingOverlay::evolves(int64_t previous, int64_t now) const {
    if (ink) for (const auto& item : *ink)
        if (item.fades_from && overlaps_time(previous, now, *item.fades_from, *item.fades_from + laser_duration)) return true;
    if (badge && overlaps_time(previous, now, badge->time + badge_duration - badge_fade, badge->time + badge_duration)) return true;
    return std::any_of(clicks.begin(), clicks.end(), [&](const auto& click) {
        return overlaps_time(previous, now, click.time, click.time + ripple_duration);
    });
}

std::wstring recording_shortcut_label(unsigned key, bool control, bool windows, bool shift, bool alt) {
    if (key > 0xff || alt || control == windows) return {};
    std::wstring key_name;
    if ((control && std::wstring_view(L"ACFNOPSTVWXYZ").find(static_cast<wchar_t>(key)) != std::wstring_view::npos) ||
        (windows && std::wstring_view(L"DEILRSVWX").find(static_cast<wchar_t>(key)) != std::wstring_view::npos)) {
        key_name = static_cast<wchar_t>(key);
    } else if (key >= 0x70 && key <= 0x7b) {
        key_name = L"F" + std::to_wstring(key - 0x70 + 1);
    } else {
        switch (key) {
        case 0x09: key_name = L"Tab"; break;
        case 0x0d: key_name = L"Enter"; break;
        case 0x1b: key_name = L"Esc"; break;
        case 0x25: key_name = L"←"; break;
        case 0x26: key_name = L"↑"; break;
        case 0x27: key_name = L"→"; break;
        case 0x28: key_name = L"↓"; break;
        case 0x2e: key_name = L"Delete"; break;
        default: return {};
        }
    }
    std::wstring result = control ? L"Ctrl+" : L"Win+";
    if (shift) result += L"Shift+";
    return result + key_name;
}

bool CursorShape::valid() const {
    if (size.x <= 0 || size.y <= 0 || size.x > 1024 || size.y > 1024) return false;
    const bool monochrome = format == CursorFormat::Monochrome;
    const auto row = static_cast<size_t>(monochrome ? (size.x + 7) / 8 : size.x * 4);
    const auto rows = static_cast<size_t>(size.y) * (monochrome ? 2u : 1u);
    return pitch >= row && pitch <= bytes.size() / rows;
}

void CursorShape::draw(Image& destination, Point origin, Point source) const {
    if (!valid() || destination.empty() || source.x <= 0 || source.y <= 0) return;
    const auto inside = intersect({0, 0, source.x, source.y}, {origin.x, origin.y, origin.x + size.x, origin.y + size.y});
    if (inside.empty()) return;
    const auto ceil_scale = [](int coordinate, int output, int input) {
        return static_cast<int>((static_cast<int64_t>(coordinate) * output + input - 1) / input);
    };
    const auto left = ceil_scale(inside.left, destination.width(), source.x);
    const auto right = ceil_scale(inside.right, destination.width(), source.x);
    const auto top = ceil_scale(inside.top, destination.height(), source.y);
    const auto bottom = ceil_scale(inside.bottom, destination.height(), source.y);
    for (int y = top; y < bottom; ++y) {
        const auto sy = static_cast<size_t>(static_cast<int64_t>(y) * source.y / destination.height() - origin.y);
        const auto* row = bytes.data() + sy * pitch;
        for (int x = left; x < right; ++x) {
            const auto sx = static_cast<size_t>(static_cast<int64_t>(x) * source.x / destination.width() - origin.x);
            auto& background = destination.row(y)[x];
            if (format == CursorFormat::Monochrome) {
                const auto bit = 0x80u >> (sx % 8);
                const auto and_pixel = (row[sx / 8] & bit) ? 0xffffffu : 0u;
                const auto xor_pixel = (row[static_cast<size_t>(size.y) * pitch + sx / 8] & bit) ? 0xffffffu : 0u;
                background = 0xff000000u | ((background & and_pixel) ^ xor_pixel);
                continue;
            }
            uint32_t pixel{};
            std::memcpy(&pixel, row + sx * sizeof(pixel), sizeof(pixel));
            if (format == CursorFormat::MaskedColor)
                background = 0xff000000u | (((pixel >> 24) ? background ^ pixel : pixel) & 0xffffffu);
            else
                background = blend_cursor(background, pixel);
        }
    }
}

} // namespace wsnip
