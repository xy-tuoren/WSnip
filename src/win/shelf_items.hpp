#pragma once

#include "win/image_io.hpp"

#include <shellapi.h>

namespace wsnip::win {

enum class AttachmentKind : uint32_t { File = 1, Text = 2, Recording = 3, Capture = 4 };

struct ShelfAttachment {
    AttachmentKind kind{};
    std::wstring value;
    uint64_t time{};
};

std::filesystem::path shelf_items_path(const std::filesystem::path& history_directory);

class ShelfItems {
public:
    static constexpr size_t capacity = 24;
    static constexpr size_t capture_capacity = 24;
    static constexpr size_t recording_capacity = 4;
    static constexpr uintmax_t recording_bytes = 512ull * 1024 * 1024;

    explicit ShelfItems(std::filesystem::path file) : file_(std::move(file)) {}
    void load();
    const std::vector<ShelfAttachment>& attachments() const { return items_; }
    bool add_files(std::span<const std::filesystem::path> paths);
    bool add_text(std::wstring text);
    bool add_capture(const Image& image, std::filesystem::path* saved = nullptr);
    bool add_recording_copy(const std::filesystem::path& source, bool gif, std::filesystem::path* saved = nullptr);
    bool remove(const ShelfAttachment& item);

private:
    bool publish(std::vector<ShelfAttachment> next);
    std::filesystem::path file_;
    std::vector<ShelfAttachment> items_;
};

std::vector<std::filesystem::path> dropped_files(HDROP drop, size_t maximum = ShelfItems::capacity);
std::vector<std::filesystem::path> clipboard_files(HWND owner, size_t maximum = ShelfItems::capacity);
std::wstring clipboard_text(HWND owner);
bool copy_text(HWND owner, std::wstring_view text);
bool copy_attachment(HWND owner, const ShelfAttachment& item);
HRESULT drag_shelf_file(HWND owner, const std::filesystem::path& file);

} // namespace wsnip::win
