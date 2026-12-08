#include "win/shelf.hpp"

#include "win/screen.hpp"
#include "win/selection_view.hpp"

#include <shellapi.h>
#include <tuple>
#include <windowsx.h>

namespace wsnip::win {
namespace {
constexpr auto shelf_class = L"WSnip.Shelf";
constexpr int shelf_width = 704;
constexpr int shelf_height = 150;
constexpr size_t visible_slots = 24;

COLORREF rgb(D2D1_COLOR_F color) {
    return RGB(static_cast<BYTE>(color.r * 255), static_cast<BYTE>(color.g * 255), static_cast<BYTE>(color.b * 255));
}

std::filesystem::path item_store(CaptureHistory& history) {
    const auto& folder = history.directory();
    return folder.empty() ? std::filesystem::path{} : folder.parent_path() / L"shelf.bin";
}

uint64_t item_time(const CaptureEntry& item) {
    return (static_cast<uint64_t>(item.time.dwHighDateTime) << 32) | item.time.dwLowDateTime;
}

bool image_path(const ShelfAttachment& item) {
    if (item.kind != AttachmentKind::File) return false;
    auto extension = std::filesystem::path(item.value).extension().native();
    for (auto& ch : extension) if (ch >= L'A' && ch <= L'Z') ch += L'a' - L'A';
    constexpr std::array formats{L".png", L".jpg", L".jpeg", L".bmp", L".gif", L".tiff", L".tif", L".webp", L".heic", L".avif"};
    return std::ranges::any_of(formats, [&](auto format) { return extension == format; });
}

std::wstring card_title(const ShelfAttachment& item) {
    if (item.kind == AttachmentKind::File) {
        auto name = std::filesystem::path(item.value).filename().native();
        return name.empty() ? item.value : name;
    }
    const std::wstring_view text = item.value;
    const auto start = text.find_first_not_of(L" \t\r\n");
    if (start == std::wstring_view::npos) return {};
    const auto count = text.find_first_of(L"\r\n", start) - start;
    auto length = std::min<size_t>(60, count);
    if (length && start + length < text.size() && text[start + length - 1] >= 0xd800 && text[start + length - 1] <= 0xdbff) --length;
    return std::wstring(text.substr(start, length));
}
} // namespace

Shelf::Shelf(HWND host, CaptureHistory& history, const Preferences& prefs, Pin pin)
    : host_(host), history_(history), prefs_(prefs), attachments_(item_store(history)), pin_(std::move(pin)) {}

Shelf::~Shelf() {
    closing_ = true;
    if (window_) DestroyWindow(window_);
    if (images_) ImageList_Destroy(images_);
    if (font_) DeleteObject(font_);
    if (panel_) DeleteObject(panel_);
}

int Shelf::units(int size) const { return dip(size, dpi_); }

bool Shelf::open() {
    const auto cursor = screen_cursor();
    const auto work = work_area(cursor);
    dpi_ = monitor_dpi(cursor);
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.lpfnWndProc = dispatch;
    cls.lpszClassName = shelf_class;
    RegisterClassExW(&cls);
    const int width = std::min(units(shelf_width), work.width());
    const int height = std::min(units(shelf_height), work.height());
    const auto title = prefs_.label(L"WSnip 暂存架", L"WSnip Capture shelf");
    window_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_CONTROLPARENT, shelf_class, title, WS_POPUP | WS_BORDER,
                              work.left + (work.width() - width) / 2, work.top, width, height, host_, nullptr, cls.hInstance, this);
    if (!window_ || !controls()) return false;
    set_excluded_from_capture(window_);
    appearance();
    fonts();
    layout();
    attachments_.load();
    refresh();
    ShowWindow(window_, SW_SHOW);
    SetForegroundWindow(window_);
    SetFocus(list_);
    return true;
}

bool Shelf::controls() {
    list_ = CreateWindowExW(0, WC_LISTVIEWW, prefs_.label(L"暂存项目", L"Shelf items"),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_ICON | LVS_AUTOARRANGE | LVS_ALIGNLEFT | LVS_SINGLESEL |
        LVS_SHOWSELALWAYS | LVS_SHAREIMAGELISTS,
        0, 0, 0, 0, window_, nullptr, GetModuleHandleW(nullptr), nullptr);
    status_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_NOPREFIX | SS_CENTERIMAGE | SS_ENDELLIPSIS,
                             0, 0, 0, 0, window_, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!list_ || !status_) return false;
    DragAcceptFiles(window_, TRUE);
    if (SetWindowSubclass(list_, drop_target, 1, reinterpret_cast<DWORD_PTR>(window_))) DragAcceptFiles(list_, TRUE);
    ListView_SetExtendedListViewStyle(list_, LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
    for (const auto& [id, zh, en] : {std::tuple{Add, L"加入剪贴板", L"Add clipboard"},
            {Copy, L"复制", L"Copy"}, {PinImage, L"贴到桌面", L"Pin"}, {StayOpen, L"保持打开", L"Keep open"},
            {Close, L"关闭", L"Close"}}) {
        const auto style = id == StayOpen ? BS_AUTOCHECKBOX | BS_PUSHLIKE : BS_PUSHBUTTON;
        buttons_[id - Add] = CreateWindowExW(0, L"BUTTON", prefs_.label(zh, en), WS_CHILD | WS_VISIBLE | WS_TABSTOP | style,
            0, 0, 0, 0, window_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
        if (!buttons_[id - Add]) return false;
    }
    return true;
}

void Shelf::layout() {
    if (!list_) return;
    RECT client{};
    GetClientRect(window_, &client);
    const int edge = units(7), top = units(6), height = units(26);
    const auto place = [](HWND window, Rect bounds) {
        SetWindowPos(window, nullptr, bounds.left, bounds.top, std::max(1, bounds.width()), std::max(1, bounds.height()),
                     SWP_NOZORDER | SWP_NOACTIVATE);
    };
    int left = edge;
    const std::array widths{103, 48, 61, 76};
    for (size_t i = 0; i < widths.size(); ++i) {
        const auto next = left + units(widths[i]);
        place(buttons_[i], {left, top, next, top + height});
        left = next + units(4);
    }
    const int right = static_cast<int>(client.right) - edge;
    const int close_left = std::max(left, right - units(56));
    place(buttons_[Close - Add], {close_left, top, right, top + height});
    place(status_, {left + units(2), top, close_left - units(4), top + height});
    place(list_, {edge, top + height + units(4), right, static_cast<int>(client.bottom) - edge});
    ListView_SetIconSpacing(list_, units(112), units(94));
}

void Shelf::fonts() {
    const auto next = CreateFontW(-units(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                                  CLEARTYPE_QUALITY, 0, L"Segoe UI");
    if (!next) return;
    const auto set = [next](HWND hwnd) { SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(next), TRUE); };
    set(list_);
    set(status_);
    for (const auto button : buttons_) set(button);
    if (font_) DeleteObject(font_);
    font_ = next;
}

void Shelf::appearance() {
    palette_ = Palette::load(prefs_.appearance);
    const auto next = CreateSolidBrush(rgb(palette_.panel));
    if (next) {
        if (panel_) DeleteObject(panel_);
        panel_ = next;
    }
    ListView_SetBkColor(list_, rgb(palette_.panel));
    ListView_SetTextBkColor(list_, rgb(palette_.panel));
    ListView_SetTextColor(list_, rgb(palette_.ink));
    InvalidateRect(window_, nullptr, TRUE);
}

void Shelf::refresh() {
    entries_.clear();
    for (auto& item : history_.recent()) entries_.push_back(std::move(item));
    for (const auto& item : attachments_.attachments()) entries_.push_back(item);
    const auto timestamp = [](const Item& item) {
        if (const auto* capture = std::get_if<CaptureEntry>(&item)) return item_time(*capture);
        return std::get<ShelfAttachment>(item).time;
    };
    std::ranges::stable_sort(entries_, std::greater{}, timestamp);
    if (entries_.size() > visible_slots) entries_.resize(visible_slots);
    refreshing_ = true;
    SendMessageW(list_, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(list_);
    ListView_SetImageList(list_, nullptr, LVSIL_NORMAL);
    if (images_) ImageList_Destroy(images_);
    const Point size{units(106), units(62)};
    images_ = ImageList_Create(size.x, size.y, ILC_COLOR32, static_cast<int>(entries_.size()), 1);
    for (int i = 0; i < static_cast<int>(entries_.size()); ++i) {
        const auto& item = entries_[static_cast<size_t>(i)];
        int icon = I_IMAGENONE;
        std::wstring label;
        if (const auto* capture = std::get_if<CaptureEntry>(&item)) {
            label = std::to_wstring(capture->size.x) + L" × " + std::to_wstring(capture->size.y);
            if (images_) {
                if (const auto bitmap = fit_thumbnail_bitmap(history_.thumbnail(*capture), size)) {
                    icon = ImageList_Add(images_, bitmap, nullptr);
                    DeleteObject(bitmap);
                }
            }
        } else {
            const auto& attachment = std::get<ShelfAttachment>(item);
            label = card_title(attachment);
            if (images_) {
                SHFILEINFOW info{};
                const auto* kind = attachment.kind == AttachmentKind::Text ? L"Text.txt" : attachment.value.c_str();
                if (SHGetFileInfoW(kind, FILE_ATTRIBUTE_NORMAL, &info, sizeof(info),
                                   SHGFI_USEFILEATTRIBUTES | SHGFI_ICON | SHGFI_LARGEICON)) {
                    icon = ImageList_AddIcon(images_, info.hIcon);
                    DestroyIcon(info.hIcon);
                }
            }
        }
        LVITEMW row{};
        row.mask = LVIF_TEXT | LVIF_IMAGE;
        row.iItem = i;
        row.iImage = icon;
        row.pszText = const_cast<wchar_t*>(label.c_str());
        ListView_InsertItem(list_, &row);
    }
    if (images_) ListView_SetImageList(list_, images_, LVSIL_NORMAL);
    ListView_Arrange(list_, LVA_DEFAULT);
    if (!entries_.empty()) ListView_SetItemState(list_, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    SendMessageW(list_, WM_SETREDRAW, TRUE, 0);
    refreshing_ = false;
    InvalidateRect(list_, nullptr, TRUE);
    update_selection();
    if (entries_.empty()) status(L"拖入文件或加入剪贴板", L"Drop files or add from clipboard");
    else status(L"双击复制 · 右键操作", L"Double-click to copy");
}

void Shelf::status(const wchar_t* zh, const wchar_t* en) {
    SetWindowTextW(status_, prefs_.label(zh, en));
}

void Shelf::update_selection() {
    if (refreshing_) return;
    const auto* item = selected_item();
    EnableWindow(buttons_[Copy - Add], item != nullptr);
    EnableWindow(buttons_[PinImage - Add], item && (std::holds_alternative<CaptureEntry>(*item) || image_path(std::get<ShelfAttachment>(*item))));
}

const Shelf::Item* Shelf::selected_item() const {
    const auto index = ListView_GetNextItem(list_, -1, LVNI_SELECTED);
    return index < 0 || static_cast<size_t>(index) >= entries_.size() ? nullptr : &entries_[static_cast<size_t>(index)];
}

void Shelf::add_clipboard() {
    const auto files = clipboard_files(window_);
    auto image = files.empty() ? paste_image(window_) : Image{};
    if (!files.empty()) {
        if (attachments_.add_files(files)) refresh();
        else status(L"无法加入这些文件", L"Couldn't add these files");
    } else if (!image.empty()) {
        if (history_.record(std::move(image))) refresh();
        else status(L"无法加入这张图片", L"Couldn't add this image");
    } else if (attachments_.add_text(clipboard_text(window_))) refresh();
    else status(L"剪贴板中没有可加入的内容", L"No file, image, or text to add");
}

void Shelf::remove_selected() {
    const auto* selected = selected_item();
    if (!selected) return;
    const auto* capture = std::get_if<CaptureEntry>(selected);
    const bool removed = capture ? history_.remove(*capture) : attachments_.remove(std::get<ShelfAttachment>(*selected));
    if (removed) refresh();
    else status(L"无法移除这项内容", L"Couldn't remove this item");
}

void Shelf::begin_drag(int index) {
    if (index < 0 || static_cast<size_t>(index) >= entries_.size() || interacting_) return;
    const auto& item = entries_[static_cast<size_t>(index)];
    std::filesystem::path path;
    if (const auto* capture = std::get_if<CaptureEntry>(&item)) {
        const auto& root = history_.directory();
        if (!root.empty()) path = root / capture->name;
    } else {
        const auto& attachment = std::get<ShelfAttachment>(item);
        if (attachment.kind == AttachmentKind::File) path = attachment.value;
    }
    if (path.empty()) return;
    interacting_ = true;
    const auto status_code = drag_shelf_file(window_, path);
    interaction_ended();
    if (closing_) return;
    if (FAILED(status_code)) status(L"暂时无法拖出这个文件", L"Couldn't drag this file");
    else if (status_code == DRAGDROP_S_DROP && !stay_open_ && GetForegroundWindow() != window_) close();
}

void Shelf::command(Button button) {
    if (closing_) return;
    if (button == Close) { close(); return; }
    if (button == StayOpen) {
        stay_open_ = SendMessageW(buttons_[StayOpen - Add], BM_GETCHECK, 0, 0) == BST_CHECKED;
        return;
    }
    if (button == Add) { add_clipboard(); return; }
    const auto* selected = selected_item();
    if (!selected) return;
    const auto* capture = std::get_if<CaptureEntry>(selected);
    const auto* file = std::get_if<ShelfAttachment>(selected);
    if (button == Copy && file) {
        if (copy_attachment(window_, *file)) status(L"已复制", L"Copied");
        else status(L"无法复制这项内容", L"Couldn't copy this item");
        return;
    }
    auto image = capture ? history_.load(*capture) : image_path(*file) ? load_image(file->value) : Image{};
    if (image.empty()) status(L"无法读取图片", L"Couldn't read this image");
    else if (button == PinImage) {
        if (pin_) pin_(std::move(image));
    } else if (button == Copy) {
        if (copy_image(window_, image)) status(L"已复制原图", L"Copied original image");
        else status(L"无法写入剪贴板", L"Couldn't write to the clipboard");
    }
}

void Shelf::close() {
    if (closing_) return;
    closing_ = true;
    ShowWindow(window_, SW_HIDE);
    if (!interacting_) PostMessageW(host_, shelf_closed, 0, reinterpret_cast<LPARAM>(window_));
}

void Shelf::interaction_ended() {
    interacting_ = false;
    // Drag-and-drop and popup menus run nested message loops. Defer the
    // owning window's destruction until the nested call has returned.
    if (closing_) PostMessageW(host_, shelf_closed, 0, reinterpret_cast<LPARAM>(window_));
}

bool Shelf::route(MSG& msg) {
    if (closing_ || !window_ || (msg.hwnd != window_ && !IsChild(window_, msg.hwnd))) return false;
    if (msg.message == WM_KEYDOWN) {
        const bool control = GetKeyState(VK_CONTROL) < 0;
        if (msg.wParam == VK_ESCAPE) { close(); return true; }
        if (control && msg.wParam == 'C') { command(Copy); return true; }
        if (control && msg.wParam == 'V') { command(Add); return true; }
        if (msg.hwnd == list_ && msg.wParam == VK_DELETE) { remove_selected(); return true; }
        if (msg.hwnd == list_ && msg.wParam == VK_RETURN) { command(control ? PinImage : Copy); return true; }
    }
    return IsDialogMessageW(window_, &msg) != FALSE;
}

LRESULT CALLBACK Shelf::drop_target(HWND window, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR parent) {
    if (msg == WM_DROPFILES) return SendMessageW(reinterpret_cast<HWND>(parent), msg, wp, lp);
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(window, drop_target, id);
    return DefSubclassProc(window, msg, wp, lp);
}

LRESULT CALLBACK Shelf::dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* instance = static_cast<Shelf*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        instance->window_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(instance));
    }
    auto* shelf = reinterpret_cast<Shelf*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!shelf) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == WM_NCDESTROY) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        shelf->window_ = nullptr;
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    try { return shelf->message(msg, wp, lp); }
    catch (...) {
        if (shelf->status_) shelf->status(L"操作未完成", L"The action couldn't be completed");
        return 0;
    }
}

LRESULT Shelf::message(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CLOSE: close(); return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE && !stay_open_ && !interacting_) close();
        return 0;
    case WM_SIZE: layout(); return 0;
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wp);
        const auto target = rect(*reinterpret_cast<const RECT*>(lp));
        SetWindowPos(window_, nullptr, target.left, target.top, target.width(), target.height(), SWP_NOZORDER | SWP_NOACTIVATE);
        fonts();
        refresh();
        return 0;
    }
    case WM_THEMECHANGED: case WM_SETTINGCHANGE: if (list_) appearance(); break;
    case WM_COMMAND:
        if (HIWORD(wp) == BN_CLICKED && LOWORD(wp) >= Add && LOWORD(wp) <= Close) command(static_cast<Button>(LOWORD(wp)));
        return 0;
    case WM_DROPFILES: {
        struct Drop { HDROP handle; ~Drop() { DragFinish(handle); } } drop{reinterpret_cast<HDROP>(wp)};
        if (interacting_ || closing_) return 0;
        if (attachments_.add_files(dropped_files(drop.handle))) refresh();
        else status(L"无法加入这些文件", L"Couldn't add these files");
        return 0;
    }
    case WM_CONTEXTMENU:
        if (reinterpret_cast<HWND>(wp) == list_) context_menu(lp);
        return 0;
    case WM_NOTIFY: {
        const auto* header = reinterpret_cast<const NMHDR*>(lp);
        if (header->hwndFrom == list_) {
            if (header->code == LVN_ITEMCHANGED) update_selection();
            if (header->code == NM_DBLCLK && reinterpret_cast<const NMITEMACTIVATE*>(lp)->iItem >= 0) command(Copy);
            if (header->code == LVN_BEGINDRAG) begin_drag(reinterpret_cast<const NMLISTVIEW*>(lp)->iItem);
        }
        return 0;
    }
    case WM_ERASEBKGND:
        if (panel_) {
            RECT area{};
            GetClientRect(window_, &area);
            FillRect(reinterpret_cast<HDC>(wp), &area, panel_);
            return 1;
        }
        break;
    case WM_CTLCOLORSTATIC:
        if (panel_) {
            const auto dc = reinterpret_cast<HDC>(wp);
            SetTextColor(dc, rgb(palette_.muted));
            SetBkColor(dc, rgb(palette_.panel));
            return reinterpret_cast<LRESULT>(panel_);
        }
        break;
    }
    return DefWindowProcW(window_, msg, wp, lp);
}

void Shelf::context_menu(LPARAM position) {
    if (interacting_ || closing_ || !selected_item()) return;
    POINT cursor{GET_X_LPARAM(position), GET_Y_LPARAM(position)};
    if (cursor.x == -1 && cursor.y == -1) {
        const int index = ListView_GetNextItem(list_, -1, LVNI_SELECTED);
        RECT area{};
        if (!ListView_GetItemRect(list_, index, &area, LVIR_BOUNDS)) return;
        cursor = {area.left, area.bottom};
        ClientToScreen(list_, &cursor);
    }
    const auto menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, 1, prefs_.label(L"复制", L"Copy"));
    if (IsWindowEnabled(buttons_[PinImage - Add])) AppendMenuW(menu, MF_STRING, 2, prefs_.label(L"贴到桌面", L"Pin"));
    AppendMenuW(menu, MF_STRING, 3, prefs_.label(L"从暂存架移除", L"Remove from shelf"));
    interacting_ = true;
    const auto choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, cursor.x, cursor.y, 0, window_, nullptr);
    DestroyMenu(menu);
    interaction_ended();
    if (closing_) return;
    if (choice == 1) command(Copy);
    else if (choice == 2) command(PinImage);
    else if (choice == 3) remove_selected();
}

} // namespace wsnip::win
