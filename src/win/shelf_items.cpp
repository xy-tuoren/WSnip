#include "win/shelf_items.hpp"
#include "win/clipboard_memory.hpp"
#include "win/file_clipboard.hpp"

#include <shlobj.h>
#include <shobjidl.h>
#include <fstream>
#include <cwchar>
#include <cwctype>
#include <cstring>

namespace wsnip::win {
namespace {
constexpr uint32_t magic = 0x31485357u; // WSH1
constexpr uint32_t max_path = 32'767;
constexpr uint32_t max_text = 16'384;
using Path = std::filesystem::path;

Path recording_directory(const Path& index) {
    return index.parent_path() / L"Shelf Recordings";
}

Path capture_directory(const Path& index) {
    return index.parent_path() / L"Shelf Captures";
}

bool capture_name(const Path& path) {
    const auto extension = path.extension().native();
    const auto stem = path.stem().native();
    if (extension != L".png") return false;
    if (stem.size() != 50 || !stem.starts_with(L"WSnip-Shelf-") || stem[12] != L'{' || stem.back() != L'}') return false;
    GUID id{};
    return SUCCEEDED(IIDFromString(stem.c_str() + 12, &id));
}

bool reap_captures(const Path& index, const std::vector<ShelfAttachment>& live) noexcept {
    try {
        if (index.empty()) return false;
        const auto root = capture_directory(index);
        const auto attributes = GetFileAttributesW(root.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
        if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
        std::error_code error;
        bool clean = true;
        for (auto it = std::filesystem::directory_iterator(root, error); !error && it != std::filesystem::directory_iterator{};
             it.increment(error)) {
            const auto& path = it->path();
            if (!capture_name(path)) continue;
            const bool referenced = std::ranges::any_of(live, [&](const auto& entry) {
                return entry.kind == AttachmentKind::Capture && CompareStringOrdinal(path.c_str(), -1, entry.value.c_str(), -1, TRUE) == CSTR_EQUAL;
            });
            if (!referenced && !DeleteFileW(path.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) clean = false;
        }
        return !error && clean;
    } catch (...) { return false; }
}

bool recording_name(const Path& path) {
    const auto extension = path.extension().native();
    const auto stem = path.stem().native();
    if (extension != L".gif" && extension != L".mp4") return false;
    if (stem.size() != 60 || !stem.starts_with(L"WSnip-") || stem[21] != L'-' || stem[22] != L'{' || stem.back() != L'}') return false;
    GUID id{};
    return SUCCEEDED(IIDFromString(stem.c_str() + 22, &id));
}

uintmax_t recording_size(const Path& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) ||
        (data.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) return 0;
    return (static_cast<uintmax_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
}

// Only WSnip's generated recording names inside its own directory are mutable.
bool reap_recordings(const Path& index, const std::vector<ShelfAttachment>& live) noexcept {
    try {
        if (index.empty()) return false;
        const auto root = recording_directory(index);
        const auto attributes = GetFileAttributesW(root.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
        if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
        std::error_code error;
        bool clean = true;
        for (auto it = std::filesystem::directory_iterator(root, error); !error && it != std::filesystem::directory_iterator{};
             it.increment(error)) {
            const auto& path = it->path();
            if (!recording_name(path)) continue;
            const bool referenced = std::ranges::any_of(live, [&](const auto& entry) {
                return entry.kind == AttachmentKind::Recording && CompareStringOrdinal(path.c_str(), -1, entry.value.c_str(), -1, TRUE) == CSTR_EQUAL;
            });
            if (!referenced && !DeleteFileW(path.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) clean = false;
        }
        return !error && clean;
    } catch (...) { return false; }
}

uint64_t now() {
    FILETIME time{};
    GetSystemTimePreciseAsFileTime(&time);
    return (static_cast<uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
}

bool same(const ShelfAttachment& a, const ShelfAttachment& b) {
    if (a.kind != b.kind) return false;
    if (a.kind == AttachmentKind::Text) return a.value == b.value;
    return CompareStringOrdinal(a.value.c_str(), -1, b.value.c_str(), -1, TRUE) == CSTR_EQUAL;
}

void prepend(std::vector<ShelfAttachment>& items, ShelfAttachment item) {
    std::erase_if(items, [&](const auto& previous) { return same(previous, item); });
    items.insert(items.begin(), std::move(item));
    if (items.size() > ShelfItems::capacity) items.pop_back();
}

bool copy_bytes(HWND owner, UINT format, std::span<const std::byte> bytes) {
    auto memory = clipboard_memory(bytes.data(), bytes.size());
    if (!memory) return false;
    const OpenedClipboard clipboard(owner, OpenedClipboard::Access::Write);
    return clipboard.open && EmptyClipboard() && publish_clipboard_format(format, memory);
}

} // namespace

std::filesystem::path shelf_items_path(const std::filesystem::path& history_directory) {
    return history_directory.empty() ? std::filesystem::path{} : history_directory.parent_path() / L"shelf.bin";
}

void ShelfItems::load() {
    items_.clear();
    if (file_.empty()) return;
    auto stale = file_;
    stale += L".pending";
    DeleteFileW(stale.c_str());
    std::ifstream file(file_, std::ios::binary);
    if (!file && GetFileAttributesW(file_.c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND) {
        reap_recordings(file_, items_);
        reap_captures(file_, items_);
        return;
    }
    std::array<uint32_t, 2> header{};
    if (!file.read(reinterpret_cast<char*>(header.data()), sizeof(header)) || header[0] != magic || header[1] > capacity) return;
    std::vector<ShelfAttachment> loaded;
    loaded.reserve(header[1]);
    for (uint32_t i = 0; i < header[1]; ++i) {
        uint64_t time{};
        std::array<uint32_t, 2> record{};
        if (!file.read(reinterpret_cast<char*>(&time), sizeof(time)) ||
            !file.read(reinterpret_cast<char*>(record.data()), sizeof(record))) return;
        const auto kind = static_cast<AttachmentKind>(record[0]);
        const auto length = record[1];
        if ((kind != AttachmentKind::File && kind != AttachmentKind::Text && kind != AttachmentKind::Recording &&
             kind != AttachmentKind::Capture) || !length ||
            length > (kind == AttachmentKind::Text ? max_text : max_path)) return;
        std::wstring value(length, L'\0');
        if (!file.read(reinterpret_cast<char*>(value.data()), static_cast<std::streamsize>(length * sizeof(wchar_t))) ||
            value.find(L'\0') != std::wstring::npos ||
            (kind != AttachmentKind::Text && !Path(value).is_absolute())) return;
        if (kind == AttachmentKind::Recording) {
            const Path path(value);
            if (path.parent_path() != recording_directory(file_) || !recording_name(path)) return;
            if (!recording_size(path)) continue;
        } else if (kind == AttachmentKind::Capture) {
            const Path path(value);
            if (path.parent_path() != capture_directory(file_) || !capture_name(path)) return;
            if (!recording_size(path)) continue;
        }
        loaded.push_back({kind, std::move(value), time});
    }
    items_ = std::move(loaded);
    reap_recordings(file_, items_);
    reap_captures(file_, items_);
}

bool ShelfItems::publish(std::vector<ShelfAttachment> next) {
    if (file_.empty()) return false;
    std::error_code error;
    std::filesystem::create_directories(file_.parent_path(), error);
    if (error) return false;
    if (next.empty()) {
        std::filesystem::remove(file_, error);
        if (error) return false;
    } else {
        auto staging = file_;
        staging += L".pending";
        std::ofstream out(staging, std::ios::binary | std::ios::trunc);
        const std::array header{magic, static_cast<uint32_t>(next.size())};
        out.write(reinterpret_cast<const char*>(header.data()), sizeof(header));
        for (const auto& entry : next) {
            const std::array record{static_cast<uint32_t>(entry.kind), static_cast<uint32_t>(entry.value.size())};
            out.write(reinterpret_cast<const char*>(&entry.time), sizeof(entry.time));
            out.write(reinterpret_cast<const char*>(record.data()), sizeof(record));
            out.write(reinterpret_cast<const char*>(entry.value.data()), static_cast<std::streamsize>(entry.value.size() * sizeof(wchar_t)));
        }
        out.close();
        if (!out || !MoveFileExW(staging.c_str(), file_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(staging.c_str());
            return false;
        }
    }
    items_ = std::move(next);
    reap_recordings(file_, items_);
    reap_captures(file_, items_);
    return true;
}

bool ShelfItems::add_files(std::span<const std::filesystem::path> paths) {
    auto next = items_;
    bool added = false;
    // Reverse insertion keeps files from the same drop in their source order.
    const auto start = std::min(paths.size(), capacity);
    const auto time = now();
    for (size_t i = start; i > 0; --i) {
        const auto path = paths[i - 1].lexically_normal();
        const auto& value = path.native();
        if (!path.is_absolute() || value.size() > max_path || value.find(L'\0') != std::wstring::npos) continue;
        const auto existing = std::ranges::find_if(next, [&](const auto& entry) {
            return entry.kind == AttachmentKind::Recording && CompareStringOrdinal(entry.value.c_str(), -1, value.c_str(), -1, TRUE) == CSTR_EQUAL;
        });
        prepend(next, {existing == next.end() ? AttachmentKind::File : AttachmentKind::Recording, value, time});
        added = true;
    }
    return added && publish(std::move(next));
}

bool ShelfItems::add_text(std::wstring text) {
    if (text.size() > max_text || text.find(L'\0') != std::wstring::npos ||
        std::ranges::all_of(text, [](wchar_t c) { return std::iswspace(c) != 0; })) return false;
    auto next = items_;
    prepend(next, {AttachmentKind::Text, std::move(text), now()});
    return publish(std::move(next));
}

bool ShelfItems::add_capture(const Image& image, Path* saved) {
    if (image.empty() || file_.empty() || !reap_captures(file_, items_)) return false;
    const auto root = capture_directory(file_);
    std::error_code error;
    std::filesystem::create_directories(root, error);
    if (error) return false;

    GUID id{};
    wchar_t key[39]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, key, static_cast<int>(std::size(key)))) return false;
    const auto archived = root / (std::wstring(L"WSnip-Shelf-") + key + L".png");
    if (!save_image(image, ImageFormat::PNG, archived, ExistingImage::Replace)) return false;

    auto next = items_;
    prepend(next, {AttachmentKind::Capture, archived.native(), now()});
    size_t count = 1;
    for (auto it = next.begin() + 1; it != next.end();) {
        if (it->kind != AttachmentKind::Capture) { ++it; continue; }
        if (count >= capture_capacity) it = next.erase(it);
        else { ++count; ++it; }
    }
    if (!publish(std::move(next))) {
        DeleteFileW(archived.c_str());
        return false;
    }
    if (saved) *saved = archived;
    return true;
}

bool ShelfItems::add_recording_copy(const Path& source, bool gif, Path* saved) {
    const auto bytes = recording_size(source);
    if (file_.empty() || !bytes || bytes > recording_bytes || !reap_recordings(file_, items_)) return false;
    const auto root = recording_directory(file_);
    std::error_code error;
    std::filesystem::create_directories(root, error);
    if (error) return false;

    GUID id{};
    wchar_t key[39]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, key, static_cast<int>(std::size(key)))) return false;
    auto name = recording_file_name(gif);
    name.insert(name.size() - 4, std::wstring(L"-") + key);
    const auto archived = root / name;
    auto next = items_;
    prepend(next, {AttachmentKind::Recording, archived.native(), now()});
    size_t count = 1;
    auto total = bytes;
    for (auto it = next.begin() + 1; it != next.end();) {
        if (it->kind != AttachmentKind::Recording) { ++it; continue; }
        const auto size = recording_size(it->value);
        if (!size || size > recording_bytes - total || count == recording_capacity) {
            it = next.erase(it);
        } else {
            total += size;
            ++count;
            ++it;
        }
    }
    // Same-volume copies need only another directory entry. The OLE object
    // continues to own the original pathname independently of the shelf.
    if (!CreateHardLinkW(archived.c_str(), source.c_str(), nullptr) && !CopyFileW(source.c_str(), archived.c_str(), TRUE)) {
        if (GetLastError() != ERROR_FILE_EXISTS) DeleteFileW(archived.c_str());
        return false;
    }
    struct Rollback {
        const Path& path;
        bool kept{};
        ~Rollback() { if (!kept) DeleteFileW(path.c_str()); }
    } copy{archived};
    copy.kept = recording_size(archived) == bytes && publish(std::move(next));
    if (copy.kept && saved) *saved = archived;
    return copy.kept;
}

bool ShelfItems::remove(const ShelfAttachment& item) {
    auto next = items_;
    return std::erase_if(next, [&](const auto& previous) { return same(previous, item); }) != 0 && publish(std::move(next));
}

std::vector<std::filesystem::path> dropped_files(HDROP drop, size_t maximum) {
    const auto count = std::min<size_t>(DragQueryFileW(drop, 0xffffffffu, nullptr, 0), maximum);
    std::vector<std::filesystem::path> paths;
    paths.reserve(count);
    for (UINT i = 0; i < count; ++i) {
        const auto size = DragQueryFileW(drop, i, nullptr, 0);
        if (!size || size > max_path) continue;
        std::wstring value(size + 1, L'\0');
        if (DragQueryFileW(drop, i, value.data(), size + 1) != size) continue;
        value.resize(size);
        paths.emplace_back(std::move(value));
    }
    return paths;
}

std::vector<std::filesystem::path> clipboard_files(HWND owner, size_t maximum) {
    const OpenedClipboard clipboard(owner, OpenedClipboard::Access::Read);
    if (!clipboard.open) return {};
    const auto drop = static_cast<HDROP>(GetClipboardData(CF_HDROP));
    return drop ? dropped_files(drop, maximum) : std::vector<std::filesystem::path>{};
}

std::wstring clipboard_text(HWND owner) {
    const OpenedClipboard clipboard(owner, OpenedClipboard::Access::Read);
    if (!clipboard.open) return {};
    const auto handle = GetClipboardData(CF_UNICODETEXT);
    if (!handle) return {};
    const auto text = static_cast<const wchar_t*>(GlobalLock(handle));
    if (!text) return {};
    struct Lock { HGLOBAL handle; ~Lock() { GlobalUnlock(handle); } } lock{handle};
    const auto units = std::min<size_t>(GlobalSize(handle) / sizeof(wchar_t), max_text + 1);
    const auto end = std::wmemchr(text, L'\0', units);
    return end ? std::wstring(text, end) : std::wstring{};
}

bool copy_text(HWND owner, std::wstring_view text) {
    const std::wstring terminated{text};
    return copy_bytes(owner, CF_UNICODETEXT, std::as_bytes(std::span(terminated.c_str(), terminated.size() + 1)));
}

bool copy_attachment(HWND owner, const ShelfAttachment& item) {
    const size_t units = item.value.size() + 1;
    if (item.kind == AttachmentKind::Text) {
        return copy_bytes(owner, CF_UNICODETEXT, std::as_bytes(std::span(item.value.c_str(), units)));
    }
    if (GetFileAttributesW(item.value.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    std::vector<std::byte> block(sizeof(DROPFILES) + (units + 1) * sizeof(wchar_t));
    DROPFILES files{};
    files.pFiles = sizeof(DROPFILES);
    files.fWide = TRUE;
    std::memcpy(block.data(), &files, sizeof(files));
    std::memcpy(block.data() + sizeof(files), item.value.c_str(), units * sizeof(wchar_t));
    return copy_bytes(owner, CF_HDROP, block);
}

HRESULT drag_shelf_file(HWND owner, const std::filesystem::path& file) {
    PIDLIST_ABSOLUTE list{};
    auto status = SHParseDisplayName(file.c_str(), nullptr, &list, 0, nullptr);
    if (FAILED(status)) return status;
    std::unique_ptr<std::remove_pointer_t<PIDLIST_ABSOLUTE>, decltype(&CoTaskMemFree)> storage(list, CoTaskMemFree);
    ComPtr<IShellFolder> parent;
    PCUITEMID_CHILD child{};
    if (FAILED(status = SHBindToParent(list, IID_PPV_ARGS(&parent), &child))) return status;
    ComPtr<IDataObject> data;
    if (FAILED(status = parent->GetUIObjectOf(owner, 1, &child, IID_IDataObject, nullptr,
                                             reinterpret_cast<void**>(data.GetAddressOf())))) return status;
    return drag_copy(*data.Get());
}

} // namespace wsnip::win
