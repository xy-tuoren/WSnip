#include "win/shelf.hpp"

#include "win/screen.hpp"
#include "win/selection_view.hpp"

#include <tuple>

namespace wsnip::win {
namespace {
constexpr auto shelf_class = L"WSnip.Shelf";
constexpr int shelf_width = 704;
constexpr int shelf_height = 150;

COLORREF rgb(D2D1_COLOR_F color) {
    return RGB(static_cast<BYTE>(color.r * 255), static_cast<BYTE>(color.g * 255), static_cast<BYTE>(color.b * 255));
}
} // namespace

Shelf::Shelf(HWND host, CaptureHistory& history, const Preferences& prefs, Pin pin)
    : host_(host), history_(history), prefs_(prefs), pin_(std::move(pin)) {}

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
    refresh();
    ShowWindow(window_, SW_SHOW);
    SetForegroundWindow(window_);
    SetFocus(list_);
    return true;
}

bool Shelf::controls() {
    list_ = CreateWindowExW(0, WC_LISTVIEWW, prefs_.label(L"最近截图", L"Recent captures"),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_ICON | LVS_AUTOARRANGE | LVS_ALIGNLEFT | LVS_SINGLESEL |
        LVS_SHOWSELALWAYS | LVS_SHAREIMAGELISTS,
        0, 0, 0, 0, window_, nullptr, GetModuleHandleW(nullptr), nullptr);
    status_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_NOPREFIX | SS_CENTERIMAGE | SS_ENDELLIPSIS,
                             0, 0, 0, 0, window_, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!list_ || !status_) return false;
    ListView_SetExtendedListViewStyle(list_, LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
    for (const auto& [id, zh, en] : {std::tuple{Add, L"粘贴图片", L"Paste image"},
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
    const std::array widths{94, 48, 61, 76};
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
    entries_ = history_.recent();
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
        if (images_) {
            const auto thumb = history_.thumbnail(item);
            if (const auto bitmap = fit_thumbnail_bitmap(thumb, size)) {
                icon = ImageList_Add(images_, bitmap, nullptr);
                DeleteObject(bitmap);
            }
        }
        const auto label = std::to_wstring(item.size.x) + L" × " + std::to_wstring(item.size.y);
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
    if (entries_.empty()) status(L"暂无截图", L"No recent captures");
    else status(L"双击缩略图复制原图", L"Double-click to copy the original");
}

void Shelf::status(const wchar_t* zh, const wchar_t* en) {
    SetWindowTextW(status_, prefs_.label(zh, en));
}

void Shelf::update_selection() {
    if (refreshing_) return;
    const bool selected = ListView_GetSelectedCount(list_) != 0;
    for (auto button : {Copy, PinImage}) EnableWindow(buttons_[button - Add], selected);
}

void Shelf::command(Button button) {
    if (button == Close) { close(); return; }
    if (button == StayOpen) {
        stay_open_ = SendMessageW(buttons_[StayOpen - Add], BM_GETCHECK, 0, 0) == BST_CHECKED;
        return;
    }
    if (button == Add) {
        auto image = paste_image(window_);
        if (image.empty()) status(L"剪贴板中没有图片", L"The clipboard has no image");
        else if (!history_.record(std::move(image))) status(L"无法加入这张图片", L"Couldn't add this image");
        else refresh();
        return;
    }
    const auto selected = ListView_GetNextItem(list_, -1, LVNI_SELECTED);
    if (selected < 0 || static_cast<size_t>(selected) >= entries_.size()) return;
    auto image = history_.load(entries_[static_cast<size_t>(selected)]);
    if (image.empty()) status(L"无法读取这张截图", L"Couldn't read this capture");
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
    PostMessageW(host_, shelf_closed, 0, reinterpret_cast<LPARAM>(window_));
}

bool Shelf::route(MSG& msg) {
    if (closing_ || !window_ || (msg.hwnd != window_ && !IsChild(window_, msg.hwnd))) return false;
    if (msg.message == WM_KEYDOWN) {
        const bool control = GetKeyState(VK_CONTROL) < 0;
        if (msg.wParam == VK_ESCAPE) { close(); return true; }
        if (control && msg.wParam == 'C') { command(Copy); return true; }
        if (control && msg.wParam == 'V') { command(Add); return true; }
        if (msg.hwnd == list_ && msg.wParam == VK_RETURN) { command(control ? PinImage : Copy); return true; }
    }
    return IsDialogMessageW(window_, &msg) != FALSE;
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
        if (LOWORD(wp) == WA_INACTIVE && !stay_open_) close();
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
    case WM_NOTIFY: {
        const auto* header = reinterpret_cast<const NMHDR*>(lp);
        if (header->hwndFrom == list_) {
            if (header->code == LVN_ITEMCHANGED) update_selection();
            if (header->code == NM_DBLCLK && reinterpret_cast<const NMITEMACTIVATE*>(lp)->iItem >= 0) command(Copy);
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

} // namespace wsnip::win
