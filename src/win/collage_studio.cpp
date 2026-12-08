#include "win/collage_studio.hpp"

#include "win/screen.hpp"
#include "win/selection_view.hpp"

#include <dwmapi.h>
#include <utility>

namespace wsnip::win {
namespace {
constexpr auto studio_class = L"WSnip.Collage";
constexpr UINT work_ready = WM_APP + 43;
constexpr std::array export_scales{0.25, 0.5, 0.75, 1.0, 1.5, 2.0};
constexpr int minimum_width = 690;
constexpr int minimum_height = 550;

struct Choice { const wchar_t* zh; const wchar_t* en; };

COLORREF rgb(D2D1_COLOR_F color) {
    return RGB(static_cast<BYTE>(color.r * 255), static_cast<BYTE>(color.g * 255), static_cast<BYTE>(color.b * 255));
}

void place(HWND window, int x, int y, int width, int height) {
    SetWindowPos(window, nullptr, x, y, std::max(1, width), std::max(1, height), SWP_NOZORDER | SWP_NOACTIVATE);
}
} // namespace

CollageStudio::CollageStudio(HWND host, const Preferences& preferences, std::vector<CollageSource> sources, Pin pin)
    : host_(host), preferences_(preferences), pin_(std::move(pin)), sources_(std::move(sources)) {}

CollageStudio::~CollageStudio() {
    if (worker_.joinable()) {
        worker_.request_stop();
        worker_.join();
    }
    if (window_) DestroyWindow(window_);
    if (thumbnails_) ImageList_Destroy(thumbnails_);
    if (font_) DeleteObject(font_);
    if (heading_font_) DeleteObject(heading_font_);
    if (panel_) DeleteObject(panel_);
}

int CollageStudio::units(int value) const { return dip(value, dpi_); }

bool CollageStudio::open() {
    if (sources_.empty() || sources_.size() > max_collage_items || !graphics_.open()) return false;
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.lpfnWndProc = dispatch;
    cls.lpszClassName = studio_class;
    if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    const auto cursor = screen_cursor();
    const auto work_area_bounds = work_area(cursor);
    dpi_ = monitor_dpi(cursor);
    const int width = std::min(units(960), work_area_bounds.width());
    const int height = std::min(units(640), work_area_bounds.height());
    window_ = CreateWindowExW(WS_EX_CONTROLPARENT, studio_class, preferences_.label(L"WSnip 拼图", L"WSnip Collage"),
                              WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                              work_area_bounds.left + (work_area_bounds.width() - width) / 2,
                              work_area_bounds.top + (work_area_bounds.height() - height) / 2,
                              width, height, host_, nullptr, cls.hInstance, this);
    if (!window_ || !controls()) return false;
    fonts();
    appearance();
    layout();
    update_controls();
    status(L"正在读取图片…", L"Loading images…");
    focus();
    SetFocus(control(Sources));
    start_work(Work::Prepare);
    return true;
}

void CollageStudio::focus() {
    if (closing_) return;
    ShowWindow(window_, IsIconic(window_) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(window_);
}

bool CollageStudio::controls() {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    const auto build = [&](const wchar_t* type, const wchar_t* text, DWORD style, UINT id = 0) {
        return CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, window_,
            id ? reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)) : nullptr, instance, nullptr);
    };
    canvas_ = build(L"STATIC", preferences_.label(L"拼图预览", L"Collage preview"), SS_LEFT);
    if (!canvas_ || !SetWindowSubclass(canvas_, canvas_dispatch, 1, reinterpret_cast<DWORD_PTR>(this))) return false;
    controls_[Sources - Sources] = build(WC_LISTVIEWW, preferences_.label(L"拼图素材（按拼接顺序）", L"Collage sources in order"),
        WS_TABSTOP | LVS_ICON | LVS_AUTOARRANGE | LVS_ALIGNLEFT | LVS_SHOWSELALWAYS | LVS_SINGLESEL | LVS_SHAREIMAGELISTS, Sources);
    if (!control(Sources)) return false;
    ListView_SetExtendedListViewStyle(control(Sources), LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
    const auto button = [&](Control id, Choice text, DWORD style = BS_PUSHBUTTON) {
        controls_[id - Sources] = build(L"BUTTON", preferences_.label(text.zh, text.en), WS_TABSTOP | style, id);
    };
    button(Earlier, {L"前移", L"Move earlier"});
    button(Later, {L"后移", L"Move later"});
    const auto label = [&](Control id, Choice title) {
        labels_[id - Sources] = build(L"STATIC", preferences_.label(title.zh, title.en), SS_NOPREFIX | SS_CENTERIMAGE);
    };
    const auto choice = [&](Control id, Choice title, std::initializer_list<Choice> items, int selected) {
        label(id, title);
        const auto menu = build(WC_COMBOBOXW, L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, id);
        controls_[id - Sources] = menu;
        for (const auto& item : items)
            SendMessageW(menu, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(preferences_.label(item.zh, item.en)));
        SendMessageW(menu, CB_SETCURSEL, selected, 0);
    };
    headings_[0] = build(L"STATIC", preferences_.label(L"布局", L"Layout"), SS_CENTERIMAGE);
    choice(Layout, {L"排列", L"Arrangement"}, {{L"横向并排", L"Horizontal"}, {L"纵向长拼", L"Vertical"}, {L"网格拼图", L"Grid"}}, 0);
    choice(Columns, {L"网格列数", L"Grid columns"}, {{L"2", L"2"}, {L"3", L"3"}, {L"4", L"4"}}, 0);
    choice(Alignment, {L"对齐", L"Alignment"}, {{L"统一尺寸 / 填充", L"Uniform / fill"}, {L"原比例居中", L"Fit centered"},
        {L"原比例靠上 / 左", L"Fit top / left"}}, 0);
    choice(Aspect, {L"画布比例", L"Canvas ratio"}, {{L"自适应", L"Automatic"}, {L"16:9", L"16:9"}, {L"4:3", L"4:3"},
        {L"1:1", L"1:1"}, {L"9:16", L"9:16"}}, 0);
    headings_[1] = build(L"STATIC", preferences_.label(L"样式", L"Style"), SS_CENTERIMAGE);
    choice(Background, {L"画布底色", L"Background"}, {{L"柔灰", L"Soft gray"}, {L"纯白", L"White"}, {L"深炭", L"Charcoal"},
        {L"渐变", L"Gradient"}, {L"透明", L"Transparent"}}, 0);
    const auto number = [&](Control id, Choice title, int initial) {
        label(id, title);
        const auto field = build(L"EDIT", std::to_wstring(initial).c_str(), WS_TABSTOP | WS_BORDER | ES_NUMBER | ES_AUTOHSCROLL, id);
        controls_[id - Sources] = field;
        SendMessageW(field, EM_SETLIMITTEXT, 3, 0);
    };
    number(Gap, {L"间距（px）", L"Gap (px)"}, options_.gap);
    number(Margin, {L"边距（px）", L"Margin (px)"}, options_.margin);
    number(Radius, {L"圆角（px）", L"Corners (px)"}, options_.radius);
    button(Shadow, {L"图片阴影", L"Image shadows"}, BS_AUTOCHECKBOX);
    SendMessageW(control(Shadow), BM_SETCHECK, BST_CHECKED, 0);
    headings_[2] = build(L"STATIC", preferences_.label(L"导出", L"Export"), SS_CENTERIMAGE);
    choice(Scale, {L"缩放倍数", L"Image scale"}, {{L"0.25×", L"0.25×"}, {L"0.5×", L"0.5×"}, {L"0.75×", L"0.75×"},
        {L"1×", L"1×"}, {L"1.5×", L"1.5×"}, {L"2×", L"2×"}}, 3);
    button(Copy, {L"复制", L"Copy"});
    button(PinResult, {L"贴图", L"Pin"});
    button(Save, {L"保存…", L"Save…"});
    status_ = build(L"STATIC", L"", SS_NOPREFIX | SS_CENTERIMAGE | SS_ENDELLIPSIS);
    return status_ && std::ranges::all_of(controls_, [](HWND control) { return control != nullptr; });
}

void CollageStudio::layout() {
    if (!status_) return;
    RECT area{};
    GetClientRect(window_, &area);
    const int width = area.right, height = area.bottom;
    const int edge = units(12), gap = units(8);
    const int sidebar_width = std::min(units(270), std::max(units(190), width / 2));
    const int side_x = width - sidebar_width - edge;
    const int left_width = side_x - gap - edge;
    const int strip_top = std::max(edge + units(100), height - units(166));
    place(canvas_, edge, edge, left_width, strip_top - gap - edge);
    place(control(Earlier), edge, strip_top, units(114), units(26));
    place(control(Later), edge + units(122), strip_top, units(114), units(26));
    place(control(Sources), edge, strip_top + units(30), left_width, units(91));
    ListView_SetIconSpacing(control(Sources), units(112), units(80));
    place(status_, edge, height - units(40), left_width, units(26));

    const bool compact = height < units(485);
    const int row_height = units(compact ? 22 : 26), row_stride = units(compact ? 25 : 31);
    const int label_width = units(98);
    const int field_x = side_x + label_width + gap;
    const int field_width = sidebar_width - label_width - gap;
    int y = edge;
    const auto heading = [&](size_t index) {
        place(headings_[index], side_x, y, sidebar_width, row_height);
        y += row_height;
    };
    const auto row = [&](Control id, bool menu) {
        place(labels_[id - Sources], side_x, y, label_width, row_height);
        place(control(id), field_x, y + units(menu ? 1 : 2), field_width, menu ? units(190) : row_height - units(4));
        y += row_stride;
    };
    heading(0);
    for (const auto id : {Layout, Columns, Alignment, Aspect}) row(id, true);
    y += gap;
    heading(1);
    row(Background, true);
    for (const auto id : {Gap, Margin, Radius}) row(id, false);
    place(control(Shadow), side_x, y, sidebar_width, row_height);
    y += row_stride + gap;
    heading(2);
    row(Scale, true);
    const int button_width = (sidebar_width - 2 * gap) / 3;
    for (const auto id : {Copy, PinResult, Save}) {
        const int x = side_x + (id - Copy) * (button_width + gap);
        place(control(id), x, height - units(42), button_width, units(28));
    }
}

void CollageStudio::fonts() {
    const auto create = [&](int size, int weight) {
        return CreateFontW(-units(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                           CLEARTYPE_QUALITY, 0, L"Segoe UI");
    };
    const auto normal = create(14, FW_NORMAL);
    const auto bold = create(15, FW_SEMIBOLD);
    const auto set = [](HWND hwnd, HFONT font) {
        if (hwnd && font) SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
    };
    if (normal) {
        for (const auto hwnd : controls_) set(hwnd, normal);
        for (const auto hwnd : labels_) set(hwnd, normal);
        set(status_, normal);
        if (font_) DeleteObject(font_);
        font_ = normal;
    }
    if (bold) {
        for (const auto hwnd : headings_) set(hwnd, bold);
        if (heading_font_) DeleteObject(heading_font_);
        heading_font_ = bold;
    }
}

void CollageStudio::appearance() {
    palette_ = Palette::load(preferences_.appearance);
    if (const auto brush = CreateSolidBrush(rgb(palette_.panel))) {
        if (panel_) DeleteObject(panel_);
        panel_ = brush;
    }
    const BOOL dark_title = !high_contrast() && (preferences_.appearance == Appearance::Dark ||
        (preferences_.appearance == Appearance::System && system_dark()));
    DwmSetWindowAttribute(window_, 20, &dark_title, sizeof(dark_title));
    ListView_SetBkColor(control(Sources), rgb(palette_.panel));
    ListView_SetTextBkColor(control(Sources), rgb(palette_.panel));
    ListView_SetTextColor(control(Sources), rgb(palette_.ink));
    RedrawWindow(window_, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN);
}

void CollageStudio::paint_canvas() {
    if (!surface_.open(graphics_, canvas_, preview_, false)) return;
    if (!preview_.empty() && !surface_.bitmap) surface_.bitmap = make_bitmap(*surface_.target.Get(), preview_);
    auto& target = *surface_.target.Get();
    const auto size = target.GetPixelSize();
    const Rect area{0, 0, static_cast<int>(size.width), static_cast<int>(size.height)};
    target.BeginDraw();
    target.Clear(palette_.hover);
    Painter painter(target, graphics_);
    const Rect inset{units(14), units(14), area.right - units(14), area.bottom - units(14)};
    if (surface_.bitmap && !inset.empty()) {
        const auto content = aspect_fit_rect(inset, {preview_.width(), preview_.height()});
        if (options_.background == CollageBackground::Transparent) {
            const int tile = std::max(1, units(10));
            painter.fill(content, palette_.panel);
            for (int y = content.top; y < content.bottom; y += tile) {
                const int offset = ((y - content.top) / tile % 2) * tile;
                for (int x = content.left + offset; x < content.right; x += tile * 2)
                    painter.fill({x, y, std::min(x + tile, content.right), std::min(y + tile, content.bottom)}, palette_.edge);
            }
        }
        target.DrawBitmap(surface_.bitmap.Get(), box(content));
        painter.border(content, palette_.edge);
    } else if (!inset.empty()) {
        const auto text = work_ == Work::Prepare || work_ == Work::Preview
            ? preferences_.label(L"正在生成预览…", L"Preparing preview…")
            : preferences_.label(L"没有可预览的拼图", L"No collage preview");
        painter.centered(inset, text, static_cast<float>(units(14)), palette_.muted);
    }
    if (FAILED(target.EndDraw())) surface_.reset();
}

void CollageStudio::populate_sources(int selected) {
    const auto list = control(Sources);
    synchronizing_ = true;
    SendMessageW(list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(list);
    ListView_SetImageList(list, nullptr, LVSIL_NORMAL);
    if (thumbnails_) ImageList_Destroy(thumbnails_);
    const Point size{units(104), units(55)};
    thumbnails_ = ImageList_Create(size.x, size.y, ILC_COLOR32, static_cast<int>(order_.size()), 1);
    for (int i = 0; i < static_cast<int>(order_.size()); ++i) {
        const auto& input = prepared_[order_[static_cast<size_t>(i)]];
        const auto name = std::to_wstring(i + 1) + L". " + input.source.name;
        LVITEMW row{};
        row.mask = LVIF_TEXT | LVIF_IMAGE;
        row.iItem = i;
        row.iImage = I_IMAGENONE;
        row.pszText = const_cast<wchar_t*>(name.c_str());
        if (thumbnails_) {
            if (const auto thumbnail = fit_thumbnail_bitmap(input.preview, size)) {
                row.iImage = ImageList_Add(thumbnails_, thumbnail, nullptr);
                DeleteObject(thumbnail);
            }
        }
        ListView_InsertItem(list, &row);
    }
    if (thumbnails_) ListView_SetImageList(list, thumbnails_, LVSIL_NORMAL);
    ListView_Arrange(list, LVA_DEFAULT);
    if (selected >= 0 && selected < static_cast<int>(order_.size())) {
        ListView_SetItemState(list, selected, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(list, selected, FALSE);
    }
    SendMessageW(list, WM_SETREDRAW, TRUE, 0);
    synchronizing_ = false;
    InvalidateRect(list, nullptr, TRUE);
    update_controls();
}

void CollageStudio::update_controls() {
    if (!status_ || synchronizing_) return;
    const auto selected = ListView_GetNextItem(control(Sources), -1, LVNI_SELECTED);
    EnableWindow(control(Earlier), selected > 0);
    EnableWindow(control(Later), selected >= 0 && selected + 1 < static_cast<int>(order_.size()));
    EnableWindow(control(Columns), options_.layout == CollageLayout::Grid);
    EnableWindow(control(Shadow), options_.background != CollageBackground::Transparent);
    const bool ready = !output_plan_.tiles.empty() && !dialog_open_ && (work_ == Work::Idle || work_ == Work::Preview);
    for (auto id : {Copy, PinResult, Save}) EnableWindow(control(id), ready);
}

void CollageStudio::move_source(int delta) {
    const auto selected = ListView_GetNextItem(control(Sources), -1, LVNI_SELECTED);
    const auto target = selected + delta;
    if (selected < 0 || target < 0 || target >= static_cast<int>(order_.size())) return;
    std::swap(order_[static_cast<size_t>(selected)], order_[static_cast<size_t>(target)]);
    populate_sources(target);
    update_plan();
    start_preview();
}

void CollageStudio::read_options(Control changed) {
    if (synchronizing_) return;
    const auto choice = [this](Control id, int fallback = 0) {
        const auto value = SendMessageW(control(id), CB_GETCURSEL, 0, 0);
        return value >= 0 ? static_cast<int>(value) : fallback;
    };
    const auto number = [&](Control id, int limit, int previous) {
        BOOL translated{};
        const auto value = GetDlgItemInt(window_, id, &translated, FALSE);
        return translated ? static_cast<int>(std::min(value, static_cast<UINT>(limit))) : previous;
    };
    options_.layout = static_cast<CollageLayout>(choice(Layout));
    options_.columns = 2 + choice(Columns);
    options_.alignment = static_cast<CollageAlignment>(choice(Alignment));
    options_.aspect = static_cast<CollageAspect>(choice(Aspect));
    options_.background = static_cast<CollageBackground>(choice(Background));
    if (changed == Gap) options_.gap = number(Gap, 120, options_.gap);
    if (changed == Margin) options_.margin = number(Margin, 160, options_.margin);
    if (changed == Radius) options_.radius = number(Radius, 64, options_.radius);
    options_.shadow = SendMessageW(control(Shadow), BM_GETCHECK, 0, 0) == BST_CHECKED;
    export_scale_ = export_scales[static_cast<size_t>(choice(Scale, 3))];
    update_plan();
    start_preview();
}

void CollageStudio::status(const wchar_t* zh, const wchar_t* en) {
    if (status_) SetWindowTextW(status_, preferences_.label(zh, en));
}

void CollageStudio::show_dimensions() {
    if (output_plan_.tiles.empty()) return;
    std::wstring text = std::to_wstring(output_plan_.size.x) + L" × " + std::to_wstring(output_plan_.size.y) + L" px";
    if (output_plan_.scale < export_scale_ - 0.0001)
        text += preferences_.label(L" · 已限制导出尺寸", L" · Size capped");
    if (unreadable_) text += preferences_.label(L" · 有图片未能读取", L" · Some images couldn't be read");
    SetWindowTextW(status_, text.c_str());
}

void CollageStudio::update_plan() {
    std::vector<Point> sizes;
    sizes.reserve(order_.size());
    for (const auto index : order_) sizes.push_back(prepared_[index].size);
    output_plan_ = plan_collage(sizes, options_, export_scale_);
    if (output_plan_.tiles.empty()) { update_controls(); return; }
    ++revision_;
    preview_pending_ = true;
    if (work_ == Work::Idle || work_ == Work::Preview) show_dimensions();
    update_controls();
}

void CollageStudio::start_preview() {
    if (work_ != Work::Idle || !preview_pending_ || closing_ || dialog_open_) return;
    preview_pending_ = false;
    start_work(Work::Preview, fit_collage(output_plan_, {1440, 1080}));
}

void CollageStudio::request_export(Work work) {
    if (closing_ || dialog_open_ || (work_ != Work::Idle && work_ != Work::Preview) || output_plan_.tiles.empty()) return;
    auto format = options_.background == CollageBackground::Transparent ? ImageFormat::PNG : preferences_.format;
    std::filesystem::path path;
    if (work == Work::Save) {
        dialog_open_ = true;
        update_controls();
        HRESULT result{};
        const auto name = L"WSnip-Collage-" + std::to_wstring(output_plan_.size.x) + L"x" + std::to_wstring(output_plan_.size.y);
        path = choose_image_destination(window_, preferences_.folder, format,
            preferences_.label(L"保存拼图", L"Save collage"), name.c_str(), result);
        dialog_open_ = false;
        if (closing_) {
            if (work_ == Work::Idle) PostMessageW(host_, collage_closed, 0, reinterpret_cast<LPARAM>(window_));
            return;
        }
        if (path.empty()) {
            if (result != HRESULT_FROM_WIN32(ERROR_CANCELLED)) status(L"无法打开保存对话框", L"Couldn't open the save dialog");
            update_controls();
            start_preview();
            return;
        }
    }
    if (work_ == Work::Preview) {
        worker_.request_stop();
        worker_.join();
        // The queued completion is harmless only while no other job owns the result.
        MSG done{};
        PeekMessageW(&done, window_, work_ready, work_ready, PM_REMOVE);
        work_ = Work::Idle;
        preview_pending_ = true;
        rendered_ = {};
    }
    status(L"正在生成高清拼图…", L"Rendering full-resolution collage…");
    start_work(work, output_plan_, std::move(path), format);
}

void CollageStudio::start_work(Work work, CollagePlan plan, std::filesystem::path path, ImageFormat format) {
    work_ = work;
    work_revision_ = revision_;
    worker_failed_ = false;
    saved_ = false;
    rendered_ = {};
    update_controls();
    try {
        worker_ = std::jthread([this, destination = window_, work, plan = std::move(plan), path = std::move(path), format,
                                order = order_, options = options_](std::stop_token stop) mutable {
            struct Apartment {
                HRESULT result{CoInitializeEx(nullptr, COINIT_MULTITHREADED)};
                ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
            } apartment;
            try {
                const auto wic = SUCCEEDED(apartment.result) ? imaging_factory() : ComPtr<IWICImagingFactory>{};
                if (!wic) worker_failed_ = true;
                else if (work == Work::Prepare) {
                    for (auto& source : sources_) {
                        if (stop.stop_requested()) break;
                        auto item = prepare_collage_source(*wic.Get(), std::move(source), stop);
                        if (!item.preview.empty()) prepared_.push_back(std::move(item));
                        else ++unreadable_;
                    }
                    sources_.clear();
                } else {
                    auto image = render_collage(plan, options, [&](size_t index, Rect crop, Point size) {
                        return collage_source_pixels(*wic.Get(), prepared_[order[index]], crop, size, work == Work::Preview, stop);
                    }, stop);
                    if (!stop.stop_requested()) {
                        if (work == Work::Save) saved_ = save_image(image, format, path);
                        else rendered_ = std::move(image);
                    }
                }
            } catch (...) { worker_failed_ = true; }
            PostMessageW(destination, work_ready, 0, 0);
        });
    } catch (...) {
        work_ = Work::Idle;
        update_controls();
        status(L"无法启动拼图处理", L"Couldn't start the collage job");
    }
}

void CollageStudio::settle_work() {
    if (!worker_.joinable()) return;
    worker_.join();
    const auto complete = std::exchange(work_, Work::Idle);
    if (closing_) {
        if (!dialog_open_) PostMessageW(host_, collage_closed, 0, reinterpret_cast<LPARAM>(window_));
        return;
    }
    if (worker_failed_) status(L"拼图处理失败", L"Couldn't process the collage");
    else if (complete == Work::Prepare) {
        for (size_t i = 0; i < prepared_.size(); ++i) order_.push_back(i);
        populate_sources(0);
        if (!order_.empty()) update_plan();
        else status(L"没有可读取的图片", L"Couldn't read any of these images");
    } else if (complete == Work::Preview && work_revision_ == revision_) {
        if (rendered_.empty()) status(L"无法生成预览", L"Couldn't render preview");
        else {
            preview_ = std::move(rendered_);
            surface_.bitmap.Reset();
        }
    } else if (complete == Work::Save) {
        if (saved_) status(L"已保存拼图", L"Collage saved");
        else status(L"无法读取素材或保存拼图", L"Couldn't read a source or save the collage");
    } else if (complete == Work::Copy || complete == Work::Pin) {
        if (rendered_.empty()) status(L"无法读取素材或生成拼图", L"Couldn't read a source or render the collage");
        else if (complete == Work::Pin && pin_) {
            pin_(std::move(rendered_));
            status(L"已贴到桌面", L"Collage pinned");
        } else if (copy_image(window_, rendered_)) status(L"已复制拼图", L"Collage copied");
        else status(L"无法写入剪贴板", L"Couldn't write to the clipboard");
    }
    rendered_ = {};
    InvalidateRect(canvas_, nullptr, FALSE);
    update_controls();
    start_preview();
}

void CollageStudio::close() {
    if (closing_) return;
    closing_ = true;
    ShowWindow(window_, SW_HIDE);
    if (worker_.joinable()) worker_.request_stop();
    else if (!dialog_open_) PostMessageW(host_, collage_closed, 0, reinterpret_cast<LPARAM>(window_));
}

bool CollageStudio::route(MSG& message) {
    if (!window_ || closing_ || (message.hwnd != window_ && !IsChild(window_, message.hwnd))) return false;
    if (message.message == WM_KEYDOWN) {
        if (message.wParam == VK_ESCAPE && SendMessageW(GetFocus(), CB_GETDROPPEDSTATE, 0, 0) <= 0) { close(); return true; }
        if (GetKeyState(VK_CONTROL) < 0 && message.wParam == 'S') { request_export(Work::Save); return true; }
    }
    return IsDialogMessageW(window_, &message) != FALSE;
}

LRESULT CollageStudio::message(UINT message, WPARAM wp, LPARAM lp) {
    switch (message) {
    case WM_CLOSE: close(); return 0;
    case work_ready: settle_work(); return 0;
    case WM_SIZE: layout(); return 0;
    case WM_GETMINMAXINFO: {
        auto* limits = reinterpret_cast<MINMAXINFO*>(lp);
        RECT current{};
        GetWindowRect(window_, &current);
        const auto work = work_area(handle_point(rect(current), Handle::None));
        limits->ptMinTrackSize = {std::min(units(minimum_width), work.width()), std::min(units(minimum_height), work.height())};
        return 0;
    }
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wp);
        const auto suggested = rect(*reinterpret_cast<const RECT*>(lp));
        place(window_, suggested.left, suggested.top, suggested.width(), suggested.height());
        fonts();
        layout();
        populate_sources(ListView_GetNextItem(control(Sources), -1, LVNI_SELECTED));
        return 0;
    }
    case WM_THEMECHANGED: case WM_SETTINGCHANGE: if (status_) appearance(); break;
    case WM_ERASEBKGND: {
        RECT area{};
        GetClientRect(window_, &area);
        FillRect(reinterpret_cast<HDC>(wp), &area, panel_ ? panel_ : GetSysColorBrush(COLOR_WINDOW));
        return 1;
    }
    case WM_CTLCOLORSTATIC:
        if (panel_) {
            const auto dc = reinterpret_cast<HDC>(wp);
            SetTextColor(dc, rgb(palette_.ink));
            SetBkColor(dc, rgb(palette_.panel));
            return reinterpret_cast<LRESULT>(panel_);
        }
        break;
    case WM_NOTIFY: {
        const auto* notification = reinterpret_cast<const NMHDR*>(lp);
        if (notification && notification->hwndFrom == control(Sources) && notification->code == LVN_ITEMCHANGED) update_controls();
        return 0;
    }
    case WM_COMMAND: {
        const auto id = static_cast<Control>(LOWORD(wp));
        const unsigned code = HIWORD(wp);
        if (!status_ || synchronizing_ || closing_ || !lp) return 0;
        if (id >= Gap && id <= Radius) {
            if (code == EN_CHANGE) read_options(id);
            if (code == EN_KILLFOCUS) {
                synchronizing_ = true;
                SetDlgItemInt(window_, id, id == Gap ? options_.gap : id == Margin ? options_.margin : options_.radius, FALSE);
                synchronizing_ = false;
            }
        } else if (code == CBN_SELCHANGE && ((id >= Layout && id <= Background) || id == Scale)) read_options(id);
        else if (code == BN_CLICKED) {
            switch (id) {
            case Earlier: move_source(-1); break;
            case Later: move_source(1); break;
            case Shadow: read_options(id); break;
            case Copy: request_export(Work::Copy); break;
            case PinResult: request_export(Work::Pin); break;
            case Save: request_export(Work::Save); break;
            default: break;
            }
        }
        return 0;
    }
    }
    return DefWindowProcW(window_, message, wp, lp);
}

LRESULT CALLBACK CollageStudio::dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) {
        auto* self = static_cast<CollageStudio*>(reinterpret_cast<const CREATESTRUCTW*>(lp)->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<CollageStudio*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self) return DefWindowProcW(window, message, wp, lp);
    if (message == WM_NCDESTROY) {
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        self->window_ = nullptr;
        return DefWindowProcW(window, message, wp, lp);
    }
    try { return self->message(message, wp, lp); }
    catch (...) {
        self->status(L"拼图操作未完成", L"The collage action couldn't be completed");
        return 0;
    }
}

LRESULT CALLBACK CollageStudio::canvas_dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR custom) {
    auto& self = *reinterpret_cast<CollageStudio*>(custom);
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(window, &paint);
        if (dc) {
            FillRect(dc, &paint.rcPaint, self.panel_ ? self.panel_ : GetSysColorBrush(COLOR_WINDOW));
            try { self.paint_canvas(); } catch (...) { self.surface_.reset(); }
            EndPaint(window, &paint);
        }
        return 0;
    }
    if (message == WM_ERASEBKGND) return 1;
    if (message == WM_SIZE) InvalidateRect(window, nullptr, FALSE);
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, canvas_dispatch, id);
    return DefSubclassProc(window, message, wp, lp);
}

} // namespace wsnip::win
