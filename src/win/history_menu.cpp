#include "win/history_menu.hpp"

#include "core/recording.hpp"
#include "win/selection_view.hpp"

#include <cwchar>

namespace wsnip::win {
namespace {
HBITMAP menu_thumbnail(const Image& thumbnail, int dpi) {
    if (thumbnail.empty()) return nullptr;
    const Point slot{dip(54, dpi), dip(31, dpi)};
    const auto area = aspect_fit_rect({0, 0, slot.x, slot.y}, {thumbnail.width(), thumbnail.height()});
    const auto scaled = scale_recording_frame(thumbnail, {area.width(), area.height()});
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = slot.x;
    info.bmiHeader.biHeight = -slot.y;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* data{};
    const auto bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &data, nullptr, 0);
    if (!bitmap) return nullptr;
    auto* pixels = static_cast<uint32_t*>(data);
    std::fill_n(pixels, static_cast<size_t>(slot.x) * slot.y, 0u);
    for (int y = 0; y < scaled.height(); ++y) {
        std::copy_n(scaled.row(y), scaled.width(), pixels + (area.top + y) * slot.x + area.left);
    }
    return bitmap;
}
} // namespace

HistoryMenu::HistoryMenu(HMENU parent, CaptureHistory& history, const Preferences& prefs, int dpi)
    : history_(history), prefs_(prefs), dpi_(dpi) {
    submenu_ = CreatePopupMenu();
    if (!submenu_) return;
    AppendMenuW(submenu_, MF_STRING | MF_GRAYED, 0, prefs_.label(L"最近截图", L"Recent captures"));
    if (!AppendMenuW(parent, MF_POPUP, reinterpret_cast<UINT_PTR>(submenu_), prefs_.label(L"最近截图", L"Recent captures"))) {
        DestroyMenu(submenu_);
        submenu_ = nullptr;
    }
}

HistoryMenu::~HistoryMenu() {
    for (const auto bitmap : bitmaps_) if (bitmap) DeleteObject(bitmap);
}

void HistoryMenu::open(HMENU menu) {
    if (menu != submenu_ || filled_) return;
    filled_ = true;
    entries_ = history_.recent();
    DeleteMenu(menu, 0, MF_BYPOSITION);
    if (entries_.empty()) {
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, prefs_.label(L"暂无截图", L"No recent captures"));
    } else {
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, prefs_.label(L"点击复制，按住 Ctrl 贴图", L"Select to copy, hold Ctrl to pin"));
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    for (size_t i = 0; i < entries_.size(); ++i) {
        const auto& item = entries_[i];
        FILETIME local{};
        SYSTEMTIME date{};
        FileTimeToLocalFileTime(&item.time, &local);
        FileTimeToSystemTime(&local, &date);
        wchar_t title[80]{};
        swprintf_s(title, L"%02u/%02u %02u:%02u  ·  %d × %d", static_cast<unsigned>(date.wMonth),
                   static_cast<unsigned>(date.wDay), static_cast<unsigned>(date.wHour),
                   static_cast<unsigned>(date.wMinute), item.size.x, item.size.y);
        const auto id = first_item + static_cast<UINT>(i);
        if (!AppendMenuW(menu, MF_STRING, id, title)) continue;
        bitmaps_[i] = menu_thumbnail(history_.thumbnail(item), dpi_);
        if (bitmaps_[i]) {
            MENUITEMINFOW info{};
            info.cbSize = sizeof(info);
            info.fMask = MIIM_BITMAP;
            info.hbmpItem = bitmaps_[i];
            SetMenuItemInfoW(menu, id, FALSE, &info);
        }
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, open_folder, prefs_.label(L"打开截图目录…", L"Open capture folder…"));
    AppendMenuW(menu, entries_.empty() ? MF_STRING | MF_GRAYED : MF_STRING, clear_history,
                prefs_.label(L"清空记录", L"Clear history"));
    AppendMenuW(menu, prefs_.capture_history ? MF_STRING | MF_CHECKED : MF_STRING, toggle_history,
                prefs_.label(L"自动保留截图", L"Keep recent captures"));
}

const CaptureEntry* HistoryMenu::selected(UINT command) const {
    if (command < first_item || command - first_item >= entries_.size()) return nullptr;
    return &entries_[command - first_item];
}

} // namespace wsnip::win
