#pragma once

#include "win/clipboard_memory.hpp"

#include <mutex>
#include <utility>
#include <vector>

namespace wsnip::win {

// Serialize temporary clipboard operations from the translation and replacement workers.
std::mutex& translation_clipboard_mutex();

class TextClipboardSnapshot {
public:
    // Both calls require an open clipboard. Capture fails if even one format cannot be preserved.
    bool capture(size_t byte_limit);
    bool restore();
private:
    std::vector<std::pair<UINT, ClipboardMemory>> formats_;
};

} // namespace wsnip::win
