#pragma once

#include "core/document.hpp"
#include "core/recording.hpp"

namespace wsnip {

inline constexpr int64_t ripple_duration = 46 * media_second / 100;
inline constexpr int64_t badge_duration = 115 * media_second / 100;
inline constexpr int64_t laser_duration = 26 * media_second / 10;

struct RecordingInk {
    std::shared_ptr<const Mark> mark;
    std::optional<int64_t> fades_from;
    float opacity(int64_t time) const;
};

using InkMarks = std::vector<RecordingInk>;

class RecordingInkHistory {
public:
    const InkMarks& marks() const { return undo_[cursor_]; }
    bool can_undo() const { return cursor_ > 0; }
    bool can_redo() const { return cursor_ + 1 < undo_.size(); }
    void push(Mark mark, std::optional<int64_t> fades_from);
    void clear();
    void undo();
    void redo();
    bool expire(int64_t time);
    int next_number() const;

private:
    void commit(InkMarks marks);
    std::vector<InkMarks> undo_{1};
    size_t cursor_{};
};

struct ClickRipple {
    Point position;
    bool secondary{};
    int64_t time{};
};

struct ShortcutBadge {
    std::wstring label;
    int64_t time{};
};

struct RecordingOverlay {
    std::shared_ptr<const InkMarks> ink;
    std::shared_ptr<const Mark> draft;
    std::vector<ClickRipple> clicks;
    std::optional<ShortcutBadge> badge;

    bool visible(int64_t time) const;
    // Includes the first sample after a transient disappears, so a frozen
    // desktop also gets a clean frame when a ripple, badge or stroke expires.
    bool evolves(int64_t previous, int64_t now) const;
};

// Virtual key values are the stable Win32 VK values, not translated text.
// Alt combinations are omitted because some keyboard layouts use Ctrl+Alt
// for ordinary character input.
std::wstring recording_shortcut_label(unsigned key, bool control, bool windows, bool shift, bool alt);

enum class CursorFormat { Color, MaskedColor, Monochrome };

struct CursorShape {
    CursorFormat format{};
    Point size;
    size_t pitch{};
    std::vector<uint8_t> bytes;

    bool valid() const;
    // origin and source are in capture pixels. Destination can be smaller
    // than source when the recording quality presets downscale the video.
    void draw(Image& destination, Point origin, Point source) const;
};

} // namespace wsnip
