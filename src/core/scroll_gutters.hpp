#pragma once

#include "core/scroll_context.hpp"

namespace wsnip::scroll_detail {
std::shared_ptr<const GutterSeed> remember_gutter_seed(const ContextView& previous, PanelInsets gutters);
void refresh_gutter_seed(ContextSample& current, Rect alignment);
std::optional<ContextTravel> tiled_gutter_travel(const ContextView& previous, const ContextRows& incoming, bool& unresolved);
} // namespace wsnip::scroll_detail
