#pragma once

#include "core/scroll_match.hpp"

namespace wsnip::scroll_detail {

std::vector<Rect> stationary_overlays(const Frame& previous, const Frame& current, int dy, Rect body,
                                      std::span<const Rect> known_overlays);
bool overlay_still_in_place(const Image& previous, const Image& current, Rect area, bool scrolled);
// Keep the portions of area outside cut, without widening either rectangle.
void subtract_rect(std::vector<Rect>& remaining, Rect area, Rect cut);

} // namespace wsnip::scroll_detail
