#pragma once

#include <array>

namespace wsnip {

enum class SelectionReading { Unavailable, Empty, Text, Blocked };
enum class SelectionStep { Retry, Stop, Show, Terminal, MenuCopy };

// All times are measured from mouse-up. A late provider may expose text after reporting an
// empty range. An empty range is still a definitive answer for purposes of permission to copy.
struct SelectionInspection {
    static constexpr std::array delays_ms{40, 120, 245};

    explicit SelectionInspection(SelectionReading before, bool terminal, bool allow_menu)
        : blocked_(before == SelectionReading::Blocked), terminal_(terminal),
          menu_(!terminal && allow_menu && before == SelectionReading::Unavailable) {}

    SelectionStep step(SelectionReading reading, bool stale, bool final, bool menu_safe) {
        menu_ = menu_ && menu_safe;
        if (blocked_ || reading == SelectionReading::Blocked) return SelectionStep::Stop;
        if (reading == SelectionReading::Text) {
            terminal_ = menu_ = false;
            if (!stale) return SelectionStep::Show;
        } else if (reading == SelectionReading::Empty) menu_ = false;
        if (!final) return SelectionStep::Retry;
        if (terminal_) return SelectionStep::Terminal;
        if (menu_) return SelectionStep::MenuCopy;
        return SelectionStep::Stop;
    }

private:
    bool blocked_{};
    bool terminal_{};
    bool menu_{};
};

} // namespace wsnip
