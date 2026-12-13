#pragma once

#include <windows.h>

#include <cstring>
#include <memory>
#include <type_traits>

namespace wsnip::win {

struct OpenedClipboard {
    explicit OpenedClipboard(HWND window) : open(OpenClipboard(window) != FALSE) {}
    ~OpenedClipboard() { if (open) CloseClipboard(); }
    OpenedClipboard(const OpenedClipboard&) = delete;
    OpenedClipboard& operator=(const OpenedClipboard&) = delete;
    const bool open;
};

struct FreeClipboardMemory {
    void operator()(HGLOBAL handle) const noexcept { GlobalFree(handle); }
};
using ClipboardMemory = std::unique_ptr<std::remove_pointer_t<HGLOBAL>, FreeClipboardMemory>;

inline ClipboardMemory clipboard_memory(const void* bytes, size_t size) {
    ClipboardMemory memory(GlobalAlloc(GMEM_MOVEABLE, size));
    if (!memory) return {};
    auto* buffer = GlobalLock(memory.get());
    if (!buffer) return {};
    std::memcpy(buffer, bytes, size);
    GlobalUnlock(memory.get());
    return memory;
}

inline bool publish_clipboard_format(UINT format, ClipboardMemory& memory) {
    if (!memory || !SetClipboardData(format, memory.get())) return false;
    memory.release();
    return true;
}

} // namespace wsnip::win
