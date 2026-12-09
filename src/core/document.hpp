#pragma once

#include "core/geometry.hpp"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace wsnip {

enum class Tool {
    Select, Rectangle, Ellipse, Arrow, Line, Pen, Highlight, Text, Number, Mosaic, Blur, Spotlight, Eraser,
};

inline constexpr std::array drawing_tools{
    Tool::Rectangle, Tool::Ellipse, Tool::Arrow, Tool::Line, Tool::Pen, Tool::Highlight,
    Tool::Text, Tool::Number, Tool::Mosaic, Tool::Blur, Tool::Spotlight, Tool::Eraser,
};

struct Mark {
    Tool tool{Tool::Rectangle};
    Point from{};
    Point to{};
    std::vector<Point> path;
    std::wstring text;
    uint32_t color{0xfffa414a};
    float size{3};
    int number{1};
    bool capsule{};

    Rect bounds() const;
    Mark moved(Point delta) const;
    bool has_shape() const;
};

using Marks = std::vector<std::shared_ptr<const Mark>>;

class Document {
public:
    const Marks& marks() const { return history_[cursor_]; }
    bool can_undo() const { return cursor_ != 0; }
    bool can_redo() const { return cursor_ + 1 < history_.size(); }
    void undo();
    void redo();
    void push(Mark mark);
    void push_batch(std::vector<Mark> marks);
    void replace(size_t index, Mark mark);
    void remove(size_t index);
    void clear();
    void erase(const std::vector<Point>& sweep, float radius);
    std::optional<size_t> hit(Point p, int tolerance) const;
    int next_number() const;

private:
    void commit(Marks state);
    std::vector<Marks> history_{1};
    size_t cursor_{};
};

} // namespace wsnip
