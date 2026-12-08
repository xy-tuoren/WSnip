#pragma once

#include "core/recording.hpp"

#include <ostream>

namespace wsnip {

// Streaming GIF89a. The writer holds the last image and one pending image for
// duration and rectangle calculation. The supplied stream stays with the caller.
class GifWriter {
public:
    GifWriter(std::ostream& output, Point size);
    bool valid() const { return valid_ && !finished_; }
    bool add(Image frame, int64_t timestamp);
    bool finish(int64_t timestamp);

private:
    bool write_pending(int64_t until);
    void write_frame(Rect dirty, int ticks);
    std::ostream& output_;
    Point size_;
    Image last_;
    Image pending_;
    int64_t start_tick_{};
    bool valid_{};
    bool finished_{};
};

} // namespace wsnip
