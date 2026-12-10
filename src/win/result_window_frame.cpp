#include "win/result_window_frame.hpp"

#include "win/preferences.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"

#include <array>
#include <cstdint>

namespace wsnip::win {
namespace {
constexpr auto product_key = L"Software\\WSnip";
constexpr std::array frame_keys{L"OcrWindowFrameV1", L"FormulaWindowFrameV1", L"TextTranslationFrameV1"};
using StoredFrame = std::array<int32_t, 5>;

bool valid(ResultWindowFrame frame) {
    constexpr int limit = 1'000'000;
    const auto area = frame.bounds;
    return frame.dpi >= 48 && frame.dpi <= 960 && !area.empty() && area.left >= -limit && area.top >= -limit &&
        area.right <= limit && area.bottom <= limit && area.width() <= 32768 && area.height() <= 32768;
}
} // namespace

std::optional<ResultWindowFrame> load_result_window_frame(ResultWindowKind kind) {
    StoredFrame record{};
    DWORD bytes = sizeof(record);
    if (RegGetValueW(HKEY_CURRENT_USER, product_key, frame_keys[static_cast<size_t>(kind)], RRF_RT_REG_BINARY,
        nullptr, record.data(), &bytes) != ERROR_SUCCESS || bytes != sizeof(record)) return {};
    const auto [left, top, right, bottom, dpi] = record;
    ResultWindowFrame frame{{left, top, right, bottom}, dpi};
    if (!valid(frame)) return {};
    return frame;
}

bool save_result_window_frame(ResultWindowKind kind, ResultWindowFrame frame) {
    if (!valid(frame)) return false;
    const auto [left, top, right, bottom] = frame.bounds;
    const StoredFrame record{left, top, right, bottom, frame.dpi};
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, product_key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    const auto status = RegSetValueExW(key, frame_keys[static_cast<size_t>(kind)], 0, REG_BINARY,
        reinterpret_cast<const BYTE*>(record.data()), sizeof(record));
    RegCloseKey(key);
    return status == ERROR_SUCCESS;
}

void remember_result_window_frame(ResultWindowKind kind, HWND window, int dpi, Rect& prior, bool force) {
    RECT bounds{};
    if (!IsWindowVisible(window) || IsIconic(window) || IsZoomed(window) || !GetWindowRect(window, &bounds)) return;
    const auto current = rect(bounds);
    if ((force || current != prior) && save_result_window_frame(kind, {current, dpi})) prior = current;
}

Rect resolve_result_window_frame(Rect area, int dpi, Point defaults, Point minimum,
    std::optional<ResultWindowFrame> saved, std::optional<Point> invocation_point) {
    if (area.empty() || dpi <= 0) return {};
    if (saved && !valid(*saved)) saved.reset();
    const auto size = saved ? Point{MulDiv(saved->bounds.width(), dpi, saved->dpi), MulDiv(saved->bounds.height(), dpi, saved->dpi)}
                            : Point{dip(defaults.x, dpi), dip(defaults.y, dpi)};
    auto frame = centered_window_frame(area, {std::max(size.x, dip(minimum.x, dpi)), std::max(size.y, dip(minimum.y, dpi))}, dpi, dpi);
    if (frame.empty()) return {};
    Point position{frame.left, frame.top};
    if (invocation_point) {
        position = {invocation_point->x + dip(14, dpi), invocation_point->y + dip(14, dpi)};
    } else if (saved) {
        const auto visible = intersect(area, saved->bounds);
        if (visible.width() >= std::min(dip(120, dpi), frame.width() / 2) &&
            visible.height() >= std::min(dip(80, dpi), frame.height() / 2)) {
            position = {saved->bounds.left, saved->bounds.top};
        }
    }
    position.x = std::clamp(position.x, area.left, area.right - frame.width());
    position.y = std::clamp(position.y, area.top, area.bottom - frame.height());
    return frame.offset(position.x - frame.left, position.y - frame.top);
}

void follow_result_window_screen(HWND window, Point anchor, ResultWindowKind kind, int dpi, Rect& prior, bool& moving) {
    const auto target = MonitorFromPoint({anchor.x, anchor.y}, MONITOR_DEFAULTTONEAREST);
    if (!target || target == MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST)) return;
    const auto area = work_area(anchor);
    if (area.empty()) return;
    const bool maximized = IsZoomed(window);
    if (maximized) ShowWindow(window, SW_RESTORE);
    RECT bounds{};
    if (GetWindowRect(window, &bounds)) {
        const auto current = rect(bounds);
        remember_result_window_frame(kind, window, dpi, prior);
        const auto next = centered_window_frame(area, {current.width(), current.height()}, monitor_dpi(anchor), dpi);
        if (!next.empty()) {
            moving = true;
            SetWindowPos(window, nullptr, next.left, next.top, next.width(), next.height(), SWP_NOACTIVATE | SWP_NOZORDER);
            moving = false;
            prior = GetWindowRect(window, &bounds) ? rect(bounds) : next;
        }
    }
    if (maximized) ShowWindow(window, SW_MAXIMIZE);
}

Rect selection_bubble_frame(Point anchor, Rect work, int dpi) {
    if (work.empty() || dpi <= 0) return {};
    const int size = std::min({dip(24, dpi), work.width(), work.height()});
    const int gap = dip(8, dpi);
    const int inset_x = std::min(gap, (work.width() - size) / 2);
    const int inset_y = std::min(gap, (work.height() - size) / 2);
    const Rect available{work.left + inset_x, work.top + inset_y, work.right - inset_x, work.bottom - inset_y};
    int left = anchor.x + gap;
    if (left + size > available.right) left = anchor.x - gap - size;
    int top = anchor.y - dip(6, dpi) - size;
    if (top < available.top) top = anchor.y + gap;
    left = std::clamp(left, available.left, available.right - size);
    top = std::clamp(top, available.top, available.bottom - size);
    return {left, top, left + size, top + size};
}

} // namespace wsnip::win
