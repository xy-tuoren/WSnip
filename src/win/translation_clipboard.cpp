#include "win/translation_clipboard.hpp"

#include <algorithm>
#include <array>

namespace wsnip::win {

std::mutex& translation_clipboard_mutex() {
    static std::mutex mutex;
    return mutex;
}

bool TextClipboardSnapshot::capture(size_t remaining) {
    const std::array formats{UINT{CF_UNICODETEXT}, UINT{CF_TEXT}, UINT{CF_OEMTEXT}, UINT{CF_LOCALE},
        RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing"), RegisterClipboardFormatW(L"CanIncludeInClipboardHistory"),
        RegisterClipboardFormatW(L"CanUploadToCloudClipboard"), RegisterClipboardFormatW(L"HTML Format"), RegisterClipboardFormatW(L"Rich Text Format")};
    std::vector<UINT> present;
    for (UINT previous = 0;;) {
        SetLastError(ERROR_SUCCESS);
        const auto format = EnumClipboardFormats(previous);
        if (!format) {
            if (GetLastError() != ERROR_SUCCESS) return false;
            break;
        }
        if (std::ranges::find(formats, format) == formats.end()) return false;
        present.push_back(format);
        previous = format;
    }
    decltype(formats_) copy;
    copy.reserve(present.size());
    for (const auto format : present) {
        const auto source = GetClipboardData(format);
        const auto size = GlobalSize(source);
        if (!size || size > remaining) return false;
        const auto* bytes = GlobalLock(source);
        if (!bytes) return false;
        auto memory = clipboard_memory(bytes, size);
        GlobalUnlock(source);
        if (!memory) return false;
        copy.emplace_back(format, std::move(memory));
        remaining -= size;
    }
    formats_ = std::move(copy);
    return true;
}

bool TextClipboardSnapshot::restore() {
    if (!EmptyClipboard()) return false;
    bool complete = true;
    for (auto& [format, memory] : formats_) {
        if (!publish_clipboard_format(format, memory)) complete = false;
    }
    return complete;
}

} // namespace wsnip::win
