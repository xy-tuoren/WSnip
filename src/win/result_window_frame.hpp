#pragma once

#include "core/geometry.hpp"

#include <optional>
#include <windows.h>

namespace wsnip::win {

enum class ResultWindowKind;

struct ResultWindowFrame {
    Rect bounds;
    int dpi{};
    bool operator==(const ResultWindowFrame&) const = default;
};

std::optional<ResultWindowFrame> load_result_window_frame(ResultWindowKind kind);
bool save_result_window_frame(ResultWindowKind kind, ResultWindowFrame frame);
void remember_result_window_frame(ResultWindowKind kind, HWND window, int dpi, Rect& prior, bool force = false);
Rect resolve_result_window_frame(Rect area, int dpi, Point defaults, Point minimum,
    std::optional<ResultWindowFrame> saved, std::optional<Point> invocation_point = {});
void follow_result_window_screen(HWND window, Point anchor, ResultWindowKind kind, int dpi,
                                 Rect& prior, bool& moving);
Rect selection_bubble_frame(Point anchor, Rect work, int dpi);

} // namespace wsnip::win
