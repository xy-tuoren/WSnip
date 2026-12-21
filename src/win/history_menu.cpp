#include "win/history_menu.hpp"

#include "win/selection_view.hpp"

#include <cwchar>

namespace wsnip::win {

HistoryMenu::HistoryMenu(HMENU parent, CaptureHistory& history, const Preferences& prefs, int dpi)
    : history_(history), prefs_(prefs), dpi_(dpi) {
    submenu_ = CreatePopupMenu();
    if (!submenu_) return;
    AppendMenuW(submenu_, MF_STRING | MF_GRAYED, 0, prefs_.label(L"最近截图", L"Recent captures"));
    const auto count = history_.recent().size();
    std::wstring root_title = prefs_.label(L"最近截图", L"Recent captures");
    if (count > 0) {
        if (prefs_.chinese()) root_title += L"（" + std::to_wstring(count) + L"）";
        else root_title += L" (" + std::to_wstring(count) + L")";
    }
    if (!AppendMenuW(parent, MF_POPUP, reinterpret_cast<UINT_PTR>(submenu_), root_title.c_str())) {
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
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, prefs_.label(L"点击复制，Ctrl 贴图，Shift 预览", L"Select to copy, Ctrl to pin, Shift to preview"));
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    constexpr size_t menu_item_cap = 30;
    const size_t visible_count = std::min(entries_.size(), menu_item_cap);
    bitmaps_.assign(visible_count, nullptr);
    for (size_t i = 0; i < visible_count; ++i) {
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
        bitmaps_[i] = fit_thumbnail_bitmap(history_.thumbnail(item), {dip(54, dpi_), dip(31, dpi_)});
        if (bitmaps_[i]) {
            MENUITEMINFOW info{};
            info.cbSize = sizeof(info);
            info.fMask = MIIM_BITMAP;
            info.hbmpItem = bitmaps_[i];
            SetMenuItemInfoW(menu, id, FALSE, &info);
        }
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    if (!entries_.empty()) AppendMenuW(menu, MF_STRING, preview, prefs_.label(L"大图预览…", L"Preview captures…"));
    AppendMenuW(menu, MF_STRING, open_folder, prefs_.label(L"打开截图目录…", L"Open capture folder…"));
    AppendMenuW(menu, entries_.empty() ? MF_STRING | MF_GRAYED : MF_STRING, clear_history,
                prefs_.label(L"清空记录", L"Clear history"));
    const UINT capture_flags = !prefs_.capture_history_limit ? MF_GRAYED : prefs_.capture_history ? MF_CHECKED : 0;
    AppendMenuW(menu, MF_STRING | capture_flags, toggle_history,
                prefs_.label(L"自动保留截图", L"Keep recent captures"));
}

const CaptureEntry* HistoryMenu::selected(UINT command) const {
    if (command < first_item || command - first_item >= std::min(entries_.size(), bitmaps_.size())) return nullptr;
    return &entries_[command - first_item];
}

} // namespace wsnip::win
