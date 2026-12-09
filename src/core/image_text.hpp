#pragma once

#include "core/ocr.hpp"

#include <optional>
#include <span>
#include <string_view>

namespace wsnip {

class ImageText {
public:
    struct Word {
        Rect bounds;
        size_t begin;
        size_t end;
    };

    void load(const std::vector<OcrLine>& lines);
    size_t size() const { return words_.size(); }
    std::optional<size_t> hit(Point pixel, bool nearest = false) const;
    bool select(size_t anchor, size_t caret);
    bool extend(size_t caret) { return anchor_ && select(*anchor_, caret); }
    bool clear();
    std::optional<size_t> caret() const { return caret_; }
    std::span<const Word> words() const { return words_; }
    std::span<const Word> selected() const;
    std::wstring_view text() const;

private:
    std::vector<Word> words_;
    std::wstring transcript_;
    std::optional<size_t> anchor_;
    std::optional<size_t> caret_;
};

Point image_text_pixel(Point cursor, Rect placement, Point image_size);
Rect image_text_placement(Rect pixels, Point image_size, Rect placement);

} // namespace wsnip
