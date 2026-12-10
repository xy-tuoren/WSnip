#pragma once

#include <windows.h>

#include <memory>
#include <mutex>
#include <type_traits>
#include <utility>
#include <vector>

namespace wsnip::win {

// Serialize temporary clipboard operations from the translation and replacement workers.
std::mutex& translation_clipboard_mutex();

struct OpenedClipboard {
    explicit OpenedClipboard(HWND window) : open(OpenClipboard(window) != FALSE) {}
    ~OpenedClipboard() { if (open) CloseClipboard(); }
    OpenedClipboard(const OpenedClipboard&) = delete;
    OpenedClipboard& operator=(const OpenedClipboard&) = delete;
    const bool open;
};

using ClipboardMemory = std::unique_ptr<std::remove_pointer_t<HGLOBAL>, decltype(&GlobalFree)>;
ClipboardMemory clipboard_memory(const void* bytes, size_t size);
bool publish_clipboard_format(UINT format, ClipboardMemory& memory);

class TextClipboardSnapshot {
public:
    // Both calls require an open clipboard. Capture fails if even one format cannot be preserved.
    bool capture(size_t byte_limit);
    bool restore();
private:
    std::vector<std::pair<UINT, ClipboardMemory>> formats_;
};

} // namespace wsnip::win
