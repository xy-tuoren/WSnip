#pragma once

#include "core/scroll_context.hpp"

namespace wsnip::scroll_detail {
std::shared_ptr<const GutterSeed> remember_gutter_seed(const ContextSample& previous, PanelInsets gutters);
void refresh_gutter_seed(ContextSample& current);
std::optional<ContextTravel> tiled_gutter_travel(const ContextSample& previous, const Image& incoming, bool& unresolved);
} // namespace wsnip::scroll_detail
