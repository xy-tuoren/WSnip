#pragma once

#include <windows.h>

#include <cstring>
#include <memory>
#include <type_traits>

namespace wsnip::win {

// An explicit copy may wait briefly for a reader, but must not replace a
// newer copy that finished while our first attempt was blocked.
struct ClipboardRetry {
    bool pause() const {
        if (GetTickCount64() >= deadline) return false;
        Sleep(4);
        return true;
    }
    static bool unchanged(DWORD revision) {
        return revision && revision == GetClipboardSequenceNumber();
    }
    const ULONGLONG deadline = GetTickCount64() + 50;
};

struct OpenedClipboard {
    enum class Access { Once, Read, Write };

    explicit OpenedClipboard(HWND window, Access access = Access::Once) : open(acquire(window, access)) {}
    ~OpenedClipboard() { if (open) CloseClipboard(); }
    OpenedClipboard(const OpenedClipboard&) = delete;
    OpenedClipboard& operator=(const OpenedClipboard&) = delete;
    const bool open;

private:
    static bool acquire(HWND window, Access access) {
        // Clipboard listeners sometimes read a new offer immediately.
        // Retry only the open, never EmptyClipboard or the publication.
        const auto revision = access == Access::Write ? GetClipboardSequenceNumber() : 0;
        if (OpenClipboard(window)) return true;
        if (access == Access::Once) return false;
        const ClipboardRetry retry;
        while (retry.pause()) {
            if (!OpenClipboard(window)) continue;
            if (access == Access::Read || ClipboardRetry::unchanged(revision)) return true;
            CloseClipboard();
            return false;
        }
        return false;
    }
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
