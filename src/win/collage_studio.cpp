#include "win/collage_studio.hpp"
#include "win/image_clipboard.hpp"
#include "win/messages.hpp"

#include "win/screen.hpp"
#include "win/shelf_items.hpp"
#include "win/selection_view.hpp"

#include <commdlg.h>
#include <dwmapi.h>
#include <windowsx.h>
#include <utility>

namespace wsnip::win {
namespace {
constexpr auto studio_class = L"WSnip.Collage";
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

CollageStudio::CollageStudio(HWND host, Preferences& preferences, CaptureClipboard& clipboard,
                             std::vector<CollageSource> sources, Pin pin)
    : host_(host), preferences_(preferences), clipboard_(clipboard), pin_(std::move(pin)), sources_(std::move(sources)) {
    decoration_.chinese = preferences_.chinese();
    custom_colors_.fill(RGB(255, 255, 255));
}

CollageStudio::~CollageStudio() {
    if (worker_.joinable()) {
        worker_.request_stop();
        worker_.join();
    }
    viewer_.close(false);
    annotator_.reset();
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
    dispatch_pending();
    focus();
    SetFocus(control(Sources));
    return true;
}

void CollageStudio::focus() {
    if (closing_) return;
    if (viewer_.window()) { SetForegroundWindow(viewer_.window()); return; }
    ShowWindow(window_, IsIconic(window_) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(window_);
}

bool CollageStudio::controls() {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    HWND group = window_;
    const auto build = [&](const wchar_t* type, const wchar_t* text, DWORD style, UINT id = 0) {
        return CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, group,
            id ? reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)) : nullptr, instance, nullptr);
    };
    canvas_ = build(L"BUTTON", preferences_.label(L"查看全尺寸拼图", L"View full-size collage"), WS_TABSTOP | BS_OWNERDRAW, Inspect);
    controls_[Inspect - Sources] = canvas_;
    if (!canvas_ || !SetWindowSubclass(canvas_, canvas_dispatch, 1, reinterpret_cast<DWORD_PTR>(this))) return false;
    controls_[Sources - Sources] = build(WC_LISTVIEWW, preferences_.label(L"拼图素材（按拼接顺序）", L"Collage sources in order"),
        WS_TABSTOP | WS_CLIPCHILDREN | LVS_ICON | LVS_AUTOARRANGE | LVS_ALIGNLEFT | LVS_SHOWSELALWAYS | LVS_SINGLESEL | LVS_SHAREIMAGELISTS, Sources);
    if (!control(Sources) || !setup_strip()) return false;
    ListView_SetExtendedListViewStyle(control(Sources), LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
    DragAcceptFiles(window_, TRUE);
    for (const auto target : {canvas_, control(Sources)}) {
        if (SetWindowSubclass(target, file_drop_target, 2, reinterpret_cast<DWORD_PTR>(window_))) DragAcceptFiles(target, TRUE);
    }
    const auto button = [&](Control id, Choice text, DWORD style = BS_PUSHBUTTON) {
        controls_[id - Sources] = build(L"BUTTON", preferences_.label(text.zh, text.en), WS_TABSTOP | style, id);
    };
    button(Add, {L"加图片…", L"Add images…"});
    button(Paste, {L"粘贴", L"Paste"});
    button(Remove, {L"移除", L"Remove"});
    button(Earlier, {L"前移", L"Earlier"});
    button(Later, {L"后移", L"Later"});
    inspector_ = CreateWindowExW(WS_EX_CONTROLPARENT, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_CLIPCHILDREN,
                                0, 0, 0, 0, window_, nullptr, instance, nullptr);
    if (!inspector_ || !SetWindowSubclass(inspector_, inspector_dispatch, 1, reinterpret_cast<DWORD_PTR>(this))) return false;
    group = inspector_;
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
        {L"极光", L"Aurora"}, {L"落日", L"Sunset"}, {L"薄荷", L"Mint"}, {L"破晓", L"Dawn"}, {L"暗曜", L"Obsidian"},
        {L"透明", L"Transparent"}, {L"自定义", L"Custom"}}, 0);
    button(CustomColor, {L"选色…", L"Color…"});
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
    headings_[2] = build(L"STATIC", preferences_.label(L"角标与水印", L"Badges and watermark"), SS_CENTERIMAGE);
    choice(Badge, {L"图片角标", L"Image badges"}, {{L"无", L"None"}, {L"步骤序号", L"Step numbers"}, {L"修改前／后", L"Before / after"}}, 0);
    choice(Watermark, {L"水印样式", L"Watermark"}, {{L"无", L"None"}, {L"右下角", L"Bottom right"}, {L"斜向平铺", L"Diagonal tiles"}}, 0);
    label(WatermarkText, {L"水印文字", L"Watermark text"});
    controls_[WatermarkText - Sources] = build(L"EDIT", L"WSnip", WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL, WatermarkText);
    SendMessageW(control(WatermarkText), EM_SETLIMITTEXT, 80, 0);
    headings_[3] = build(L"STATIC", preferences_.label(L"导出", L"Export"), SS_CENTERIMAGE);
    choice(Scale, {L"缩放倍数", L"Image scale"}, {{L"0.25×", L"0.25×"}, {L"0.5×", L"0.5×"}, {L"0.75×", L"0.75×"},
        {L"1×", L"1×"}, {L"1.5×", L"1.5×"}, {L"2×", L"2×"}}, 3);
    button(ResetStyle, {L"重置样式", L"Reset style"});
    group = window_;
    button(Copy, {L"复制", L"Copy"});
    button(PinResult, {L"贴图", L"Pin"});
    button(Save, {L"保存…", L"Save…"});
    button(Annotate, {L"标注拼图", L"Edit collage"});
    button(EditSource, {L"标注素材", L"Edit source"});
    button(ResetEdits, {L"清除标注", L"Clear edits"});
    status_ = build(L"STATIC", L"", SS_NOPREFIX | SS_CENTERIMAGE | SS_ENDELLIPSIS);
    return status_ && std::ranges::all_of(controls_, [](HWND control) { return control != nullptr; });
}

void CollageStudio::layout() {
    if (!status_) return;
    RECT area{};
    GetClientRect(window_, &area);
    const int width = area.right, height = area.bottom;
    if (annotator_) {
        place(annotator_->window(), 0, 0, width, height);
        return;
    }
    const int edge = units(12), gap = units(8);
    const int sidebar_width = std::min(units(270), std::max(units(190), width / 2));
    const int side_x = width - sidebar_width - edge;
    const int left_width = side_x - gap - edge;
    const int strip_height = units(86) + GetSystemMetricsForDpi(SM_CYHSCROLL, dpi_);
    const int strip_top = std::max(edge + units(100), height - units(75) - strip_height);
    place(canvas_, edge, edge, left_width, strip_top - gap - edge);
    const int button_gap = units(4);
    const int single_button = std::max(1, (left_width - 4 * button_gap) / 5);
    const int add_button = std::min(single_button + units(16), std::max(single_button, left_width - 4 * units(52)));
    const int other_button = (left_width - add_button - 4 * button_gap) / 4;
    place(control(Add), edge, strip_top, add_button, units(26));
    for (const auto id : {Paste, Remove, Earlier, Later}) {
        const int x = edge + add_button + button_gap + (id - Paste) * (other_button + button_gap);
        place(control(id), x, strip_top, other_button, units(26));
    }
    place(control(Sources), edge, strip_top + units(30), left_width, strip_height);
    ListView_SetIconSpacing(control(Sources), units(112), units(80));
    const int edit_width = units(89);
    const int after_annotate = edge + left_width - edit_width - gap;
    const int after_source = after_annotate - edit_width - gap;
    place(control(Annotate), edge + left_width - edit_width, height - units(42), edit_width, units(28));
    place(control(EditSource), after_annotate - edit_width, height - units(42), edit_width, units(28));
    place(control(ResetEdits), after_source - edit_width, height - units(42), edit_width, units(28));
    const int status_right = annotated_ || discarded_annotation_ ? after_source - edit_width - gap : after_source;
    place(status_, edge, height - units(40), std::max(0, status_right - edge), units(26));

    place(inspector_, side_x, edge, sidebar_width, height - units(60));
    layout_inspector();
    const int button_width = (sidebar_width - 2 * gap) / 3;
    for (const auto id : {Copy, PinResult, Save}) {
        const int x = side_x + (id - Copy) * (button_width + gap);
        place(control(id), x, height - units(42), button_width, units(28));
    }
}

void CollageStudio::layout_inspector() {
    if (!inspector_ || !status_) return;
    RECT area{};
    GetClientRect(inspector_, &area);
    const int row_height = units(26), row_stride = units(31), gap = units(8);
    const int full_height = 4 * row_height + 14 * row_stride + 3 * gap;
    const int height = std::max(1, static_cast<int>(area.bottom));
    inspector_offset_ = std::clamp(inspector_offset_, 0, std::max(0, full_height - height));
    SCROLLINFO scroll{sizeof(SCROLLINFO), SIF_RANGE | SIF_PAGE | SIF_POS, 0, full_height - 1, static_cast<UINT>(height), inspector_offset_, 0};
    SetScrollInfo(inspector_, SB_VERT, &scroll, TRUE);
    GetClientRect(inspector_, &area);
    const int sidebar_width = static_cast<int>(area.right) - units(5);
    const int label_width = units(106);
    const int field_x = label_width + gap;
    const int field_width = sidebar_width - field_x;
    int y = -inspector_offset_;
    const auto heading = [&](size_t index) {
        place(headings_[index], 0, y, sidebar_width, row_height);
        y += row_height;
    };
    const auto row = [&](Control id, bool menu, int reserved = 0) {
        place(labels_[id - Sources], 0, y, label_width, row_height);
        place(control(id), field_x, y + units(menu ? 1 : 2), field_width - reserved, menu ? units(225) : row_height - units(4));
        y += row_stride;
    };
    heading(0);
    for (const auto id : {Layout, Columns, Alignment, Aspect}) row(id, true);
    y += gap;
    heading(1);
    place(control(CustomColor), sidebar_width - units(56), y, units(56), row_height);
    row(Background, true, units(60));
    for (const auto id : {Gap, Margin, Radius}) row(id, false);
    place(control(Shadow), 0, y, sidebar_width, row_height);
    y += row_stride + gap;
    heading(2);
    row(Badge, true);
    row(Watermark, true);
    row(WatermarkText, false);
    y += gap;
    heading(3);
    row(Scale, true);
    place(control(ResetStyle), 0, y, sidebar_width, row_height);
}

void CollageStudio::scroll_inspector(int position) {
    if (!inspector_ || position == inspector_offset_) return;
    inspector_offset_ = position;
    layout_inspector();
    RedrawWindow(inspector_, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN);
}

void CollageStudio::reveal_inspector_focus() {
    const auto focused = GetFocus();
    if (!inspector_ || !focused || !IsChild(inspector_, focused)) return;
    RECT bounds{}, viewport{};
    GetWindowRect(focused, &bounds);
    GetWindowRect(inspector_, &viewport);
    if (bounds.top < viewport.top) scroll_inspector(inspector_offset_ + bounds.top - viewport.top);
    else if (bounds.bottom > viewport.bottom) scroll_inspector(inspector_offset_ + bounds.bottom - viewport.bottom);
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
        set(card_edit_, normal);
        set(card_remove_, normal);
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
    apply_window_chrome(window_, preferences_.appearance, preferences_.surface_style, SurfaceRole::Window);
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
    if (GetFocus() == canvas_ && !(SendMessageW(canvas_, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS))
        painter.border(area.inflated(-units(3)), palette_.ink, static_cast<float>(units(2)));
    if (FAILED(target.EndDraw())) surface_.reset();
}

void CollageStudio::update_controls() {
    if (!status_ || synchronizing_) return;
    const auto selected = ListView_GetNextItem(control(Sources), -1, LVNI_SELECTED);
    const bool editing = annotator_ || applying_or_opening_editor();
    const bool editable = !editing;
    const bool can_add = can_add_sources();
    EnableWindow(control(Sources), editable);
    for (UINT id = Layout; id < Scale; ++id) EnableWindow(control(static_cast<Control>(id)), editable);
    EnableWindow(control(Add), can_add);
    EnableWindow(control(Paste), can_add);
    EnableWindow(control(Remove), editable && selected >= 0);
    EnableWindow(control(Earlier), editable && selected > 0);
    EnableWindow(control(Later), editable && selected >= 0 && selected + 1 < static_cast<int>(prepared_.size()));
    EnableWindow(control(Columns), editable && options_.layout == CollageLayout::Grid);
    EnableWindow(control(Shadow), editable && options_.background != CollageBackground::Transparent);
    EnableWindow(control(WatermarkText), editable && decoration_.watermark != CollageWatermark::None);
    EnableWindow(control(Scale), !editing);
    EnableWindow(control(ResetStyle), editable);
    const bool ready = !editing && !output_plan_.tiles.empty() && sources_.empty() && !dialog_open_ && (work_ == Work::Idle || work_ == Work::Preview);
    for (auto id : {Copy, PinResult, Save, Annotate}) EnableWindow(control(id), ready);
    EnableWindow(canvas_, ready || work_ == Work::Inspect);
    EnableWindow(control(EditSource), ready && editable && selected >= 0);
    EnableWindow(card_edit_, ready && card_index_ >= 0);
    EnableWindow(control(ResetEdits), ready && (annotated_ || discarded_annotation_));
    ShowWindow(control(EditSource), !annotator_ ? SW_SHOWNA : SW_HIDE);
    SetWindowTextW(control(ResetEdits), annotated_ ? preferences_.label(L"清除标注", L"Clear edits") :
                                                  preferences_.label(L"恢复标注", L"Restore edits"));
    ShowWindow(control(ResetEdits), !annotator_ && (annotated_ || discarded_annotation_) ? SW_SHOWNA : SW_HIDE);
}

void CollageStudio::add_files(std::span<const std::filesystem::path> paths) {
    if (paths.empty()) return;
    std::vector<CollageSource> sources;
    for (const auto& path : paths) sources.push_back({path.filename().wstring(), path, {}});
    append_sources(std::move(sources));
}

void CollageStudio::choose_files() {
    if (!can_add_sources()) return;
    dialog_open_ = true;
    update_controls();
    HRESULT result{};
    std::vector<std::filesystem::path> files;
    try {
        files = choose_collage_files(window_, preferences_.label(L"选择拼图素材", L"Choose collage sources"), preferences_.chinese(), result);
    } catch (...) { result = E_FAIL; }
    dialog_open_ = false;
    if (closing_) {
        if (work_ == Work::Idle) PostMessageW(host_, collage_closed, 0, reinterpret_cast<LPARAM>(window_));
        return;
    }
    if (result == HRESULT_FROM_WIN32(ERROR_BUFFER_OVERFLOW)) status(L"最多可加入 24 张图片", L"Add up to 24 images");
    else if (FAILED(result) && result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
        status(L"无法打开选择图片对话框", L"Couldn't open the image picker");
    else add_files(files);
    update_controls();
    dispatch_pending();
}

void CollageStudio::paste_sources() {
    if (!can_add_sources()) return;
    const auto files = clipboard_files(window_, max_collage_items + 1);
    if (!files.empty()) { add_files(files); return; }
    auto image = clipboard_.paste(window_);
    if (!image) { status(L"剪贴板中没有图片", L"There is no image on the clipboard"); return; }
    append_sources({CollageSource{preferences_.label(L"剪贴板图片", L"Clipboard image"), {}, std::move(image)}});
}

void CollageStudio::read_options(Control changed) {
    if (synchronizing_) return;
    const auto prior_options = options_;
    const auto prior_decoration = decoration_;
    const auto prior_scale = export_scale_;
    const auto choice = [this](Control id, int fallback = 0) {
        const auto value = SendMessageW(control(id), CB_GETCURSEL, 0, 0);
        return value >= 0 ? static_cast<int>(value) : fallback;
    };
    const auto number = [&](Control id, int limit, int previous) {
        BOOL translated{};
        const auto value = GetDlgItemInt(inspector_, id, &translated, FALSE);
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
    decoration_.badge = static_cast<CollageBadge>(choice(Badge));
    decoration_.watermark = static_cast<CollageWatermark>(choice(Watermark));
    if (changed == WatermarkText) {
        std::array<wchar_t, 81> text{};
        auto length = GetWindowTextW(control(WatermarkText), text.data(), static_cast<int>(text.size()));
        if (length > 0 && text[length - 1] >= 0xd800 && text[length - 1] <= 0xdbff) --length;
        decoration_.text.assign(text.data(), static_cast<size_t>(length));
    }
    export_scale_ = export_scales[static_cast<size_t>(choice(Scale, 3))];
    if (options_ != prior_options || decoration_ != prior_decoration) stash_annotation();
    else if (export_scale_ == prior_scale) return;
    update_plan();
    dispatch_pending();
}

void CollageStudio::reset_style() {
    if (closing_ || annotator_) return;
    const auto prior_options = options_;
    const auto prior_decoration = decoration_;
    options_ = CollageOptions{};
    decoration_ = CollageText{};
    decoration_.chinese = preferences_.chinese();
    export_scale_ = 1.0;
    synchronizing_ = true;
    SendMessageW(control(Layout), CB_SETCURSEL, static_cast<WPARAM>(options_.layout), 0);
    SendMessageW(control(Columns), CB_SETCURSEL, static_cast<WPARAM>(std::clamp(options_.columns - 2, 0, 2)), 0);
    SendMessageW(control(Alignment), CB_SETCURSEL, static_cast<WPARAM>(options_.alignment), 0);
    SendMessageW(control(Aspect), CB_SETCURSEL, static_cast<WPARAM>(options_.aspect), 0);
    SendMessageW(control(Background), CB_SETCURSEL, static_cast<WPARAM>(options_.background), 0);
    SetDlgItemInt(inspector_, Gap, options_.gap, FALSE);
    SetDlgItemInt(inspector_, Margin, options_.margin, FALSE);
    SetDlgItemInt(inspector_, Radius, options_.radius, FALSE);
    SendMessageW(control(Shadow), BM_SETCHECK, options_.shadow ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(control(Badge), CB_SETCURSEL, static_cast<WPARAM>(decoration_.badge), 0);
    SendMessageW(control(Watermark), CB_SETCURSEL, static_cast<WPARAM>(decoration_.watermark), 0);
    SetWindowTextW(control(WatermarkText), L"WSnip");
    SendMessageW(control(Scale), CB_SETCURSEL, 3, 0);
    synchronizing_ = false;
    if (options_ != prior_options || decoration_ != prior_decoration) stash_annotation();
    update_plan();
    dispatch_pending();
    status(L"已重置拼图样式", L"Collage style reset");
}

void CollageStudio::choose_custom_color() {
    if (dialog_open_) return;
    const auto current = options_.custom_background;
    CHOOSECOLORW color_picker{};
    color_picker.lStructSize = sizeof(color_picker);
    color_picker.hwndOwner = window_;
    color_picker.rgbResult = RGB((current >> 16) & 255, (current >> 8) & 255, current & 255);
    color_picker.lpCustColors = custom_colors_.data();
    color_picker.Flags = CC_RGBINIT | CC_FULLOPEN;
    dialog_open_ = true;
    update_controls();
    const bool accepted = ChooseColorW(&color_picker) != FALSE;
    dialog_open_ = false;
    if (closing_) {
        if (work_ == Work::Idle) PostMessageW(host_, collage_closed, 0, reinterpret_cast<LPARAM>(window_));
        return;
    }
    if (accepted) {
        const auto updated = 0xff000000u | (static_cast<uint32_t>(GetRValue(color_picker.rgbResult)) << 16) |
            (static_cast<uint32_t>(GetGValue(color_picker.rgbResult)) << 8) | GetBValue(color_picker.rgbResult);
        if (options_.background != CollageBackground::Custom) {
            options_.custom_background = updated;
            SendMessageW(control(Background), CB_SETCURSEL, static_cast<WPARAM>(CollageBackground::Custom), 0);
            read_options(Background);
        } else if (updated != options_.custom_background) {
            stash_annotation();
            options_.custom_background = updated;
            update_plan();
        }
    }
    update_controls();
    dispatch_pending();
}

void CollageStudio::status(const wchar_t* zh, const wchar_t* en) {
    if (status_) SetWindowTextW(status_, preferences_.label(zh, en));
}

void CollageStudio::show_dimensions() {
    if (output_plan_.tiles.empty()) return;
    std::wstring text = std::to_wstring(output_plan_.size.x) + L" × " + std::to_wstring(output_plan_.size.y) + L" px";
    if (output_plan_.scale < export_scale_ - 0.0001)
        text += preferences_.label(L" · 已限制导出尺寸", L" · Size capped");
    if (annotated_ && !unreadable_) text += preferences_.label(L" · 已标注", L" · Annotated");
    if (unreadable_) text += preferences_.label(L" · 有图片未能读取", L" · Some images couldn't be read");
    SetWindowTextW(status_, text.c_str());
}

void CollageStudio::update_plan() {
    if (prepared_.empty()) {
        annotated_.reset();
        clear_annotation_backup();
    }
    if (annotated_) {
        const auto region = annotated_->canvas.region;
        output_plan_ = plan_edited_collage({region.width(), region.height()}, annotated_->scale, export_scale_);
    } else {
        std::vector<Point> sizes;
        sizes.reserve(prepared_.size());
        for (const auto& input : prepared_) sizes.push_back(input->size);
        output_plan_ = plan_collage(sizes, options_, export_scale_);
    }
    ++revision_;
    layout();
    if (output_plan_.tiles.empty()) {
        preview_pending_ = false;
        preview_ = {};
        surface_.bitmap.Reset();
        InvalidateRect(canvas_, nullptr, FALSE);
        if (work_ == Work::Idle || work_ == Work::Preview) status(L"添加或粘贴图片开始拼图", L"Add or paste an image to start");
        update_controls();
        return;
    }
    preview_pending_ = true;
    if (work_ == Work::Idle || work_ == Work::Preview) show_dimensions();
    update_controls();
}

bool CollageStudio::route(MSG& message) {
    if (viewer_.window()) return viewer_.route(message);
    if (!window_ || closing_ || annotator_ || (message.hwnd != window_ && !IsChild(window_, message.hwnd))) return false;
    if (message.hwnd == control(Sources) && gesture_.source < 0) {
        if (message.wParam == VK_APPS && (message.message == WM_KEYDOWN || message.message == WM_KEYUP)) {
            if (message.message == WM_KEYUP) source_menu({-1, -1});
            return true;
        }
        if (message.wParam == VK_F10 && (message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN) && GetKeyState(VK_SHIFT) < 0) {
            if (!(message.lParam & (1LL << 30))) source_menu({-1, -1});
            return true;
        }
    }
    if (message.message == WM_KEYDOWN) {
        if (gesture_.source >= 0) {
            if (message.wParam == VK_ESCAPE) cancel_source_gesture();
            return true;
        }
        if (message.wParam == VK_ESCAPE && SendMessageW(GetFocus(), CB_GETDROPPEDSTATE, 0, 0) <= 0) { close(); return true; }
        if (GetKeyState(VK_CONTROL) < 0 && message.wParam == 'S') { request_export(Work::Save); return true; }
        if (GetKeyState(VK_CONTROL) < 0 && message.wParam == 'E') { request_export(Work::Annotate); return true; }
        if (GetKeyState(VK_CONTROL) < 0 && message.wParam == 'C' && message.hwnd != control(Gap) &&
            message.hwnd != control(Margin) && message.hwnd != control(Radius) && message.hwnd != control(WatermarkText)) {
            request_export(Work::Copy);
            return true;
        }
        if (GetKeyState(VK_CONTROL) < 0 && message.wParam == 'V' && message.hwnd != control(Gap) &&
            message.hwnd != control(Margin) && message.hwnd != control(Radius) && message.hwnd != control(WatermarkText)) { paste_sources(); return true; }
        if ((message.wParam == VK_SPACE || message.wParam == VK_RETURN) && message.hwnd == canvas_) { inspect(false); return true; }
        if (message.wParam == VK_RETURN && message.hwnd == control(Sources)) { edit_source(); return true; }
        if (message.wParam == VK_SPACE && message.hwnd == control(Sources)) { inspect(true); return true; }
        if (message.wParam == VK_DELETE && message.hwnd == control(Sources)) { remove_source(); return true; }
    }
    if (message.message == WM_MOUSEWHEEL && inspector_) {
        RECT area{};
        GetWindowRect(inspector_, &area);
        const POINT where{GET_X_LPARAM(message.lParam), GET_Y_LPARAM(message.lParam)};
        if (PtInRect(&area, where) && SendMessageW(GetFocus(), CB_GETDROPPEDSTATE, 0, 0) <= 0) {
            wheel_delta_ += GET_WHEEL_DELTA_WPARAM(message.wParam);
            const int steps = wheel_delta_ / WHEEL_DELTA;
            wheel_delta_ %= WHEEL_DELTA;
            scroll_inspector(inspector_offset_ - steps * units(54));
            return true;
        }
    }
    const bool tab = message.message == WM_KEYDOWN && message.wParam == VK_TAB;
    const bool routed = IsDialogMessageW(window_, &message) != FALSE;
    if (routed && tab) reveal_inspector_focus();
    return routed;
}

LRESULT CollageStudio::message(UINT message, WPARAM wp, LPARAM lp) {
    switch (message) {
    case WM_CLOSE: close(); return 0;
    case WM_TIMER:
        if (wp == edit_backup_timer) {
            const bool focused = GetFocus() == control(ResetEdits);
            clear_annotation_backup();
            if (focused && !annotator_) SetFocus(control(Annotate));
            layout();
            update_controls();
        }
        return 0;
    case work_ready: if (wp == work_id_) settle_work(); return 0;
    case collage_view_requested: queue_inspection(); return 0;
    case collage_view_closed:
        inspect_pending_ = false;
        if (work_ == Work::Inspect) worker_.request_stop();
        show_dimensions();
        dispatch_pending();
        return 0;
    case overlay_done:
        if (annotator_ && annotator_->window() == reinterpret_cast<HWND>(lp)) settle_annotation();
        return 0;
    case WM_SIZE: layout(); return 0;
    case WM_CONTEXTMENU:
        if (reinterpret_cast<HWND>(wp) == control(Sources)) source_menu({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        return 0;
    case WM_DROPFILES: {
        struct Drop { HDROP handle; ~Drop() { DragFinish(handle); } } drop{reinterpret_cast<HDROP>(wp)};
        if (can_add_sources()) add_files(dropped_files(drop.handle, max_collage_items + 1));
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto* limits = reinterpret_cast<MINMAXINFO*>(lp);
        RECT current{};
        GetWindowRect(window_, &current);
        const auto work = work_area(handle_point(rect(current), Handle::None));
        limits->ptMinTrackSize = {std::min(units(minimum_width), work.width()), std::min(units(minimum_height), work.height())};
        return 0;
    }
    case WM_DPICHANGED: {
        inspector_offset_ = MulDiv(inspector_offset_, HIWORD(wp), dpi_);
        dpi_ = HIWORD(wp);
        const auto suggested = rect(*reinterpret_cast<const RECT*>(lp));
        place(window_, suggested.left, suggested.top, suggested.width(), suggested.height());
        fonts();
        layout();
        if (control(Sources)) populate_sources(ListView_GetNextItem(control(Sources), -1, LVNI_SELECTED));
        return 0;
    }
    case appearance_changed: case WM_SYSCOLORCHANGE: case WM_THEMECHANGED: case WM_SETTINGCHANGE:
        if (status_) appearance();
        if (annotator_ && annotator_->window()) SendMessageW(annotator_->window(), appearance_changed, 0, 0);
        break;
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
        if (notification && notification->hwndFrom == control(Sources)) {
            if (notification->code == LVN_ITEMCHANGED) update_controls();
        }
        return 0;
    }
    case WM_COMMAND: {
        const auto id = static_cast<Control>(LOWORD(wp));
        const unsigned code = HIWORD(wp);
        if (!status_ || synchronizing_ || closing_ || annotator_ || !lp) return 0;
        if (id >= Gap && id <= Radius) {
            if (code == EN_CHANGE) read_options(id);
            if (code == EN_KILLFOCUS) {
                synchronizing_ = true;
                SetDlgItemInt(inspector_, id, id == Gap ? options_.gap : id == Margin ? options_.margin : options_.radius, FALSE);
                synchronizing_ = false;
            }
        } else if ((code == CBN_SELCHANGE && ((id >= Layout && id <= Background) || id == Badge || id == Watermark || id == Scale)) ||
                   (code == EN_CHANGE && id == WatermarkText)) read_options(id);
        else if (code == BN_CLICKED) {
            switch (id) {
            case Add: choose_files(); break;
            case Paste: paste_sources(); break;
            case Remove: remove_source(); break;
            case Earlier: case Later: {
                const int from = ListView_GetNextItem(control(Sources), -1, LVNI_SELECTED);
                move_source(from, from + (id == Earlier ? -1 : 1));
                break;
            }
            case Shadow: read_options(id); break;
            case CustomColor: choose_custom_color(); break;
            case ResetStyle: reset_style(); break;
            case Copy: request_export(Work::Copy); break;
            case PinResult: request_export(Work::Pin); break;
            case Save: request_export(Work::Save); break;
            case Annotate: request_export(Work::Annotate); break;
            case Inspect: inspect(false); break;
            case EditSource: edit_source(); break;
            case ResetEdits: reset_annotation(); break;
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

LRESULT CALLBACK CollageStudio::inspector_dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR custom) {
    auto& studio = *reinterpret_cast<CollageStudio*>(custom);
    if (message == WM_COMMAND || message == WM_CTLCOLORSTATIC)
        return SendMessageW(studio.window_, message, wp, lp);
    if (message == WM_ERASEBKGND) {
        RECT area{};
        GetClientRect(window, &area);
        FillRect(reinterpret_cast<HDC>(wp), &area, studio.panel_ ? studio.panel_ : GetSysColorBrush(COLOR_WINDOW));
        return 1;
    }
    if (message == WM_VSCROLL && !lp) {
        SCROLLINFO info{sizeof(SCROLLINFO), SIF_ALL, 0, 0, 0, 0, 0};
        if (!GetScrollInfo(window, SB_VERT, &info)) return 0;
        int position = info.nPos;
        switch (LOWORD(wp)) {
        case SB_TOP: position = 0; break;
        case SB_BOTTOM: position = info.nMax; break;
        case SB_LINEUP: position -= studio.units(24); break;
        case SB_LINEDOWN: position += studio.units(24); break;
        case SB_PAGEUP: position -= static_cast<int>(info.nPage); break;
        case SB_PAGEDOWN: position += static_cast<int>(info.nPage); break;
        case SB_THUMBPOSITION: case SB_THUMBTRACK: position = info.nTrackPos; break;
        default: return 0;
        }
        studio.scroll_inspector(position);
        return 0;
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, inspector_dispatch, id);
    return DefSubclassProc(window, message, wp, lp);
}

LRESULT CALLBACK CollageStudio::file_drop_target(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR parent) {
    if (message == WM_DROPFILES) return SendMessageW(reinterpret_cast<HWND>(parent), message, wp, lp);
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, file_drop_target, id);
    return DefSubclassProc(window, message, wp, lp);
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
    if (message == WM_SIZE || message == WM_SETFOCUS || message == WM_KILLFOCUS || message == WM_UPDATEUISTATE)
        InvalidateRect(window, nullptr, FALSE);
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, canvas_dispatch, id);
    return DefSubclassProc(window, message, wp, lp);
}

} // namespace wsnip::win
