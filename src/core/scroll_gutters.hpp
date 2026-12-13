#pragma once

#include "core/scroll_context.hpp"

namespace wsnip::scroll_detail {
std::shared_ptr<const GutterSeed> remember_gutter_seed(const ContextView& previous, PanelInsets gutters);
void refresh_gutter_seed(ContextSample& current, Rect alignment);
std::optional<ContextTravel> tiled_gutter_travel(const ContextView& previous, const ContextRows& incoming, bool& unresolved);

struct TiledWindow {
    Margins fixed;
    ContextTravel travel;
};
std::optional<TiledWindow> tiled_window_travel(const Frame& previous, const Frame& incoming,
                                               std::optional<Margins> fixed, int position, int predicted,
                                               bool reconstructed, const Match* accepted = nullptr);
} // namespace wsnip::scroll_detail
