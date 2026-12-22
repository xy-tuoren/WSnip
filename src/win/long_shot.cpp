#include "win/long_shot.hpp"
#include "win/messages.hpp"

#include <dwmapi.h>

namespace wsnip::win {
namespace {
constexpr auto window_class = L"WSnip.LongShot";
constexpr int button_base = 400;
constexpr UINT_PTR wheel_timer = 1, aligned_timer = 2;
constexpr int focus_hotkey = 1;
constexpr ULONG_PTR automatic_wheel_tag = 0x57536e70; // WSnip, on both 32- and 64-bit input paths.

// Scrolling can be inverted by a particular control or by a mouse utility. Recheck on each run.
struct WheelDirection { HWND window{}; DWORD process{}; bool reversed{}; };
std::array<WheelDirection, 2> remembered_wheel{};

COLORREF rgb(D2D1_COLOR_F value) {
    return RGB(static_cast<int>(value.r * 255 + 0.5f), static_cast<int>(value.g * 255 + 0.5f),
               static_cast<int>(value.b * 255 + 0.5f));
}

void fill_color(HDC dc, RECT area, D2D1_COLOR_F value) {
    const auto brush = CreateSolidBrush(rgb(value));
    if (!brush) return;
    FillRect(dc, &area, brush);
    DeleteObject(brush);
}

class PaintScope {
public:
    explicit PaintScope(HWND window) : window_(window), dc_(BeginPaint(window_, &paint_)) {}
    ~PaintScope() { EndPaint(window_, &paint_); }
    HDC dc() const { return dc_; }
    RECT dirty() const { return paint_.rcPaint; }
private:
    HWND window_;
    PAINTSTRUCT paint_{};
    HDC dc_{};
};

std::wstring dimensions(Point size) {
    return std::to_wstring(size.x) + L" × " + std::to_wstring(size.y) + L" px";
}

bool can_park_cursor(HWND source, Point target) {
    const POINT screen{target.x, target.y};
    RECT clip{};
    return GetAncestor(WindowFromPoint(screen), GA_ROOT) == source &&
           (!GetClipCursor(&clip) || PtInRect(&clip, screen));
}
} // namespace

thread_local LongShot* LongShot::wheel_owner_ = nullptr;

LongShot::LongShot(HWND host, Rect region, const Preferences& prefs)
    : host_(host), region_(region), prefs_(prefs) {}

LongShot::~LongShot() {
    stop_auto();
    stop_wheel_watch();
    sampler_.stop();
    if (hotkey_registered_ && controls_.hwnd) UnregisterHotKey(controls_.hwnd, focus_hotkey);
    for (const auto* panel : {&controls_, &preview_panel_, &frame_})
        if (panel->hwnd) DestroyWindow(panel->hwnd);
    if (font_) DeleteObject(font_);
    if (panel_brush_) DeleteObject(panel_brush_);
}

bool LongShot::create_panel(Panel& panel, Rect bounds, const wchar_t* title) {
    const bool controls = panel.kind == Part::Controls;
    DWORD style = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST;
    if (controls) style |= WS_EX_CONTROLPARENT;
    if (panel.kind == Part::Frame) style |= WS_EX_TRANSPARENT;
    panel.hwnd = CreateWindowExW(style, window_class, title, WS_POPUP | (controls ? WS_CLIPCHILDREN : 0),
        bounds.left, bounds.top, bounds.width(), bounds.height(), nullptr, nullptr, GetModuleHandleW(nullptr), &panel);
    if (!panel.hwnd) return false;
    set_excluded_from_capture(panel.hwnd);
    if (panel.kind != Part::Frame) {
        apply_window_chrome(panel.hwnd, prefs_.appearance, prefs_.surface_style, SurfaceRole::FloatingPanel);
    }
    return true;
}

bool LongShot::open() {
    const auto center = handle_point(region_, Handle::None);
    source_window_ = GetAncestor(WindowFromPoint({center.x, center.y}), GA_ROOT);
    dpi_ = monitor_dpi(center);
    work_ = work_area(center);
    layout_ = layout_long_shot(region_, work_, dpi_, false);
    if (layout_.controls.empty() || !graphics_.open()) return false;
    palette_ = Palette::load(prefs_.appearance);
    theme_ = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    panel_brush_ = CreateSolidBrush(to_colorref(theme_.bar_bg));
    if (!panel_brush_) return false;

    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = dispatch;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.lpszClassName = window_class;
    if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    const int edge = dip(2, dpi_);
    const auto outer = region_.inflated(edge);
    if (!create_panel(frame_, outer, L"WSnip") ||
        !create_panel(controls_, layout_.controls, prefs_.label(L"长截图操作栏", L"Scrolling capture controls"))) return false;
    if (!create_panel(preview_panel_, layout_.preview.empty() ? Rect{work_.left, work_.top, work_.left + 1, work_.top + 1} : layout_.preview,
                      prefs_.label(L"长图预览", L"Scrolling capture preview"))) return false;

    if (!shape_frame({})) return false;
    const auto frame_style = GetWindowLongPtrW(frame_.hwnd, GWL_EXSTYLE);
    if (!SetWindowLongPtrW(frame_.hwnd, GWL_EXSTYLE, frame_style | WS_EX_LAYERED) ||
        !SetLayeredWindowAttributes(frame_.hwnd, 0, 255, LWA_ALPHA)) return false;
    set_excluded_from_capture(frame_.hwnd);

    font_ = CreateFontW(-dip(12, dpi_), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    const auto font = font_ ? reinterpret_cast<WPARAM>(font_) : reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT));
    prepare_hint();
    const auto label = layout_.status;
    status_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
        label.left, label.top, label.width(), label.height(), controls_.hwnd, nullptr, cls.hInstance, nullptr);
    if (!status_) return false;
    SendMessageW(status_, WM_SETFONT, font, FALSE);
    for (int i = 0; i < scroll_button_count; ++i) {
        const auto position = layout_.buttons[static_cast<size_t>(i)];
        buttons_[i] = CreateWindowExW(0, L"BUTTON", caption(static_cast<Action>(i)),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            position.left, position.top, position.width(), position.height(), controls_.hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(button_base + i)), cls.hInstance, nullptr);
        if (!buttons_[i]) return false;
        SendMessageW(buttons_[i], WM_SETFONT, font, FALSE);
    }
    hotkey_registered_ = RegisterHotKey(controls_.hwnd, focus_hotkey, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'L') != FALSE;
    EnableWindow(buttons_[static_cast<size_t>(Action::Auto)], FALSE);
    EnableWindow(buttons_[static_cast<size_t>(Action::Undo)], FALSE);
    update_labels();
    for (const auto* panel : {&frame_, &controls_, &preview_panel_}) {
        if (panel == &preview_panel_ && layout_.preview.empty()) continue;
        SetWindowPos(panel->hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    const auto budget = preview_budget();
    sampler_.start(controls_.hwnd, source_window_, region_, budget.x, budget.y);
    if (source_window_) start_wheel_watch();
    return true;
}

bool LongShot::route(MSG& msg) {
    if (ended_ || (msg.hwnd != controls_.hwnd && !IsChild(controls_.hwnd, msg.hwnd))) return false;
    if ((msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN) && msg.wParam == 'T') {
        act(Action::Ocr);
        return true;
    }
    if (msg.message == WM_KEYDOWN && msg.wParam == 'Y' && GetKeyState(VK_CONTROL) >= 0) {
        act(Action::Translate);
        return true;
    }
    if (msg.message == WM_KEYDOWN) {
        if (msg.wParam == 'E' && GetKeyState(VK_CONTROL) >= 0) { act(Action::Annotate); return true; }
        if (msg.wParam == VK_ESCAPE) { act(Action::Cancel); return true; }
        if (GetKeyState(VK_CONTROL) & 0x8000) {
            if (msg.wParam == 'Z') { act(Action::Undo); return true; }
            if (msg.wParam == VK_RETURN) { act(Action::Copy); return true; }
        }
    }
    return IsDialogMessageW(controls_.hwnd, &msg) != FALSE;
}

void LongShot::focus_controls() {
    if (ended_ || !controls_.hwnd) return;
    SetForegroundWindow(controls_.hwnd);
    if (GetForegroundWindow() == controls_.hwnd)
        SetFocus(buttons_[static_cast<size_t>(Action::Copy)]);
}

LRESULT CALLBACK LongShot::dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* panel = static_cast<Panel*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        panel->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(panel));
    }
    auto* panel = reinterpret_cast<Panel*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!panel) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == WM_NCDESTROY) {
        panel->hwnd = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    try { return panel->owner->message(*panel, msg, wp, lp); }
    catch (...) { panel->owner->finish({}); return msg == WM_NCCREATE ? FALSE : 0; }
}

LRESULT LongShot::message(Panel& panel, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_NCHITTEST:
        if (panel.kind == Part::Frame) return HTTRANSPARENT;
        break;
    case WM_ERASEBKGND: return TRUE;
    case WM_PAINT: paint(panel); return 0;
    case appearance_changed: case WM_SYSCOLORCHANGE: case WM_THEMECHANGED: case WM_SETTINGCHANGE:
        if (panel.kind == Part::Controls) {
            palette_ = Palette::load(prefs_.appearance);
            theme_ = UiTheme::load(prefs_.appearance, prefs_.surface_style);
            if (const auto brush = CreateSolidBrush(to_colorref(theme_.bar_bg))) {
                if (panel_brush_) DeleteObject(panel_brush_);
                panel_brush_ = brush;
            }
            for (const auto window : {frame_.hwnd, controls_.hwnd, preview_panel_.hwnd})
                if (window) RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
        }
        break;
    case WM_CTLCOLORSTATIC: {
        const auto dc = reinterpret_cast<HDC>(wp);
        SetBkMode(dc, OPAQUE);
        SetBkColor(dc, to_colorref(theme_.bar_bg));
        SetTextColor(dc, to_colorref(theme_.ink_primary));
        return reinterpret_cast<LRESULT>(panel_brush_);
    }
    case WM_DRAWITEM:
        if (const auto* item = reinterpret_cast<const DRAWITEMSTRUCT*>(lp); item && item->CtlType == ODT_BUTTON) {
            paint_button(*item);
            return TRUE;
        }
        break;
    case WM_COMMAND:
        if (const int id = LOWORD(wp) - button_base; HIWORD(wp) == BN_CLICKED && id >= 0 && id < scroll_button_count)
            act(static_cast<Action>(id));
        return 0;
    case WM_INPUT:
        sampler_.observe_input(reinterpret_cast<HRAWINPUT>(lp));
        break; // DefWindowProc releases foreground raw input.
    case scroll_sample_ready: sample_update(); return 0;
    case WM_TIMER:
        if (wp == wheel_timer) auto_scroll();
        if (wp == aligned_timer) {
            KillTimer(panel.hwnd, aligned_timer);
            recently_aligned_ = false;
            update_labels();
        }
        return 0;
    case WM_HOTKEY: if (wp == focus_hotkey) focus_controls(); return 0;
    case WM_CLOSE: case WM_DISPLAYCHANGE: finish({}); return 0;
    }
    return DefWindowProcW(panel.hwnd, msg, wp, lp);
}

void LongShot::paint(Panel& panel) {
    PaintScope painting(panel.hwnd);
    if (panel.kind == Part::Frame) {
        fill_color(painting.dc(), painting.dirty(), capture_failed_ ? palette_.muted : palette_.blue);
        if (!visible_hint_.empty()) paint_hint(painting.dc());
        return;
    }
    if (panel.kind == Part::Controls || !preview_surface_.open(graphics_, panel.hwnd, {}, false)) {
        fill_color(painting.dc(), painting.dirty(), theme_.bar_bg);
        return;
    }
    const float scale = dpi_ / 96.0f;
    auto& target = *preview_surface_.target.Get();
    if (!preview_surface_.bitmap && !preview_.image.empty()) preview_surface_.bitmap = make_bitmap(target, preview_.image);
    target.BeginDraw();
    target.Clear(theme_.bar_bg);
    Painter pen(target, graphics_);
    const Rect client{0, 0, layout_.preview.width(), layout_.preview.height()};
    pen.round_border(client.inflated(-1), 8 * scale, theme_.contrast ? palette_.edge : theme_.border_hairline);
    pen.text({dip(10, dpi_), dip(9, dpi_)}, prefs_.label(L"长图预览", L"Preview"), 12 * scale, theme_.ink_primary, true);
    pen.round(layout_.thumb, 6 * scale, theme_.contrast ? palette_.hover : (theme_.dark ? color(0xff0b0d12u) : color(0xffe4e9f2u)));
    if (preview_surface_.bitmap && !preview_.image.empty()) {
        const int x = layout_.thumb.left + (layout_.thumb.width() - preview_.image.width()) / 2;
        const int y = layout_.thumb.top;
        const Rect image = preview_.image.bounds().offset(x, y);
        const auto draw = box(image);
        target.DrawBitmap(preview_surface_.bitmap.Get(), &draw, 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        pen.border(preview_.viewport.offset(x, y), theme_.accent, std::max(1.0f, scale));
        if (manual_guide_ && preview_.shows_extended_edge) paint_pause_edge(pen, image);
    }
    if (preview_.output_size.x > 0) {
        pen.centered({0, layout_.thumb.bottom, client.right, client.bottom - dip(3, dpi_)}, dimensions(preview_.output_size),
                     11 * scale, theme_.ink_secondary, true);
    }
    if (FAILED(target.EndDraw())) preview_surface_.reset();
}

void LongShot::paint_button(const DRAWITEMSTRUCT& item) {
    auto area = item.rcItem;
    const auto button = static_cast<Action>(item.CtlID - button_base);
    const bool disabled = (item.itemState & ODS_DISABLED) != 0;
    const bool pressed = (item.itemState & ODS_SELECTED) != 0;
    const bool focused = (item.itemState & ODS_FOCUS) != 0;
    const bool primary = button == Action::Copy && !disabled;
    if (!theme_.contrast) {
        const float scale = dpi_ / 96.0f;
        if (auto* target = ui_painter_.begin(item.hDC, area)) {
            target->Clear(theme_.bar_bg);
            const Rect pill{1, 1, std::max(2, static_cast<int>(area.right - area.left) - 1),
                            std::max(2, static_cast<int>(area.bottom - area.top) - 1)};
            const float radius = 6.0f * scale;
            Painter pen(*target, graphics_);
            if (primary) {
                paint_primary_cta(pen, pill, radius, theme_, false, pressed, scale);
            } else {
                const auto bg = disabled ? theme_.bar_bg : pressed ? theme_.active_soft_fill : theme_.control_bg;
                pen.round(pill, radius, bg);
                pen.round_border(pill, radius, focused ? theme_.accent : theme_.border_hairline,
                                 std::max(1.0f, (focused ? 1.5f : 1.0f) * scale));
            }
            auto ink = primary ? theme_.on_accent : disabled ? theme_.ink_muted : theme_.ink_primary;
            if (disabled) ink.a = 0.48f;
            pen.centered(pill, caption(button), 11.5f * scale, ink, primary);
            ui_painter_.end();
            return;
        }
    }
    const bool system_selected = pressed && palette_.contrast;
    const auto bg = disabled ? palette_.panel : primary && !pressed ? palette_.blue_fill :
        system_selected ? palette_.blue : pressed ? palette_.selected : palette_.hover;
    const auto foreground = (primary && !pressed) || system_selected ? palette_.on_blue :
        disabled ? palette_.muted : palette_.ink;
    fill_color(item.hDC, area, bg);
    SetBkMode(item.hDC, TRANSPARENT);
    SetTextColor(item.hDC, rgb(foreground));
    const auto font = font_ ? SelectObject(item.hDC, font_) : nullptr;
    DrawTextW(item.hDC, caption(button), -1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    if (font && font != HGDI_ERROR) SelectObject(item.hDC, font);
    if (focused) { InflateRect(&area, -2, -2); DrawFocusRect(item.hDC, &area); }
}

const wchar_t* LongShot::caption(Action action) const {
    switch (action) {
    case Action::Auto: return auto_pilot_ ? prefs_.label(L"暂停滚动", L"Pause") : prefs_.label(L"自动滚动", L"Auto scroll");
    case Action::Axis: return axis_ == ScrollAxis::Vertical ? prefs_.label(L"纵向", L"Vertical") : prefs_.label(L"横向", L"Horizontal");
    case Action::Undo: return prefs_.label(L"撤回一段", L"Undo strip");
    case Action::Annotate: return prefs_.label(L"标注 · E", L"Annotate · E");
    case Action::Pin: return prefs_.label(L"贴图", L"Pin");
    case Action::Save: return prefs_.label(L"另存为", L"Save as");
    case Action::Ocr: return prefs_.label(L"识字", L"OCR");
    case Action::Translate: return prefs_.label(L"翻译", L"Translate");
    case Action::Cancel: return prefs_.label(L"取消", L"Cancel");
    case Action::Copy: return prefs_.label(L"完成", L"Copy");
    }
    return L"";
}

std::wstring LongShot::status() const {
    if (exporting_) return prefs_.label(L"正在生成长图…", L"Preparing image…");
    if (capture_failed_) return prefs_.label(L"暂时无法读取屏幕。", L"Couldn't read the screen.");
    if (step_ == ScrollStep::Limit) return prefs_.label(L"已达到长图上限，请完成截图。", L"Image limit reached. Finish the capture.");
    if (auto_waiting_) return prefs_.label(L"激活原窗口并将指针移入取景框，继续自动滚动。", L"Activate the original window and move the pointer inside the frame.");
    if (auto_pilot_ && auto_pilot_->finding_overlap())
        return prefs_.label(L"自动滚动正在找回重叠区域…", L"Finding the last aligned area…");
    if (preview_.gap_count > 1)
        return prefs_.label(L"中间缺 ", L"") + std::to_wstring(preview_.gap_count) +
               prefs_.label(L" 段。回滚补齐，或保留分隔线。", L" gaps in capture. Scroll back or keep the dividers.");
    if (preview_.gap_count == 1)
        return prefs_.label(L"中间缺一段。回滚补齐，或保留分隔线。", L"Gap in capture. Scroll back to fill it or keep the divider.");
    if (step_ == ScrollStep::LostOverlap) return pause_direction();
    if (recently_aligned_)
        return auto_pilot_ ? prefs_.label(L"已接上，继续自动滚动。", L"Aligned again. Auto-scroll resumed.") :
                             prefs_.label(L"已接上，可以继续滚动。", L"Aligned again. Continue scrolling.");
    if (reached_edge_ && !auto_pilot_ && axis_ == ScrollAxis::Horizontal)
        return *reached_edge_ == ScrollEdge::Start ? prefs_.label(L"已滚动到最左侧", L"Left edge") :
                                                    prefs_.label(L"已滚动到最右侧", L"Right edge");
    if (reached_edge_ && !auto_pilot_)
        return *reached_edge_ == ScrollEdge::Start ? prefs_.label(L"已滚动到顶部", L"Top of page") :
                                                    prefs_.label(L"已滚动到底部", L"End of page");
    if (auto_end_ == AutoScrollEnd::Edge) {
        if (axis_ == ScrollAxis::Horizontal)
            return target_edge_ == ScrollEdge::Start ? prefs_.label(L"已到最左侧，可以完成截图。", L"Left edge. Finish the capture.") :
                                                       prefs_.label(L"已到最右侧，可以完成截图。", L"Right edge. Finish the capture.");
        return target_edge_ == ScrollEdge::Start ? prefs_.label(L"已到页面顶部，可以完成截图。", L"Top of page. Finish the capture.") :
                                                   prefs_.label(L"已到页面末端，可以完成截图。", L"End of page. Finish the capture.");
    }
    if (auto_end_ == AutoScrollEnd::NoMovement) return prefs_.label(L"页面没有滚动，可手动滚动。", L"Page did not scroll. Try scrolling manually.");
    if (auto_end_ == AutoScrollEnd::InputUnavailable) return prefs_.label(L"自动滚动已停止，可手动滚动。", L"Auto-scroll stopped. Continue manually.");
    if (auto_pilot_) return prefs_.label(L"正在自动滚动…", L"Auto-scrolling…");
    return axis_ == ScrollAxis::Vertical ? prefs_.label(L"在取景框内上下滚动。", L"Scroll up or down inside the frame.") :
                                          prefs_.label(L"在取景框内左右滚动。", L"Scroll left or right inside the frame.");
}

void LongShot::update_labels() {
    sync_hint();
    const auto automatic = buttons_[static_cast<size_t>(Action::Auto)];
    const bool available = !exporting_ && !capture_failed_ && preview_.output_size.x > 0 &&
                           step_ != ScrollStep::Limit && (step_ != ScrollStep::LostOverlap || auto_pilot_);
    if (IsWindowEnabled(automatic) != static_cast<BOOL>(available)) EnableWindow(automatic, available);
    std::wstring text = status();
    if (preview_.output_size.x) {
        if (reached_edge_ && !recently_aligned_ && !auto_pilot_ && !exporting_ && !capture_failed_ && step_ != ScrollStep::LostOverlap &&
            step_ != ScrollStep::Limit) text += L" · " + dimensions(preview_.output_size);
        else if (layout_.preview.empty()) text += L"  " + dimensions(preview_.output_size);
    }
    if (text != displayed_status_) {
        displayed_status_ = std::move(text);
        SetWindowTextW(status_, displayed_status_.c_str());
        const auto area = native(layout_.status);
        InvalidateRect(controls_.hwnd, &area, FALSE);
    }
}

Point LongShot::preview_budget() const {
    if (axis_ == ScrollAxis::Vertical) return {layout_.thumb.width(), layout_.thumb.height()};
    return {layout_.thumb.height(), layout_.thumb.width()};
}

void LongShot::sample_update() {
    auto update = sampler_.take();
    if (!update || ended_) return;
    capture_failed_ = update->capture_failed;
    if (update->finished) {
        if (exporting_ && !update->export_image.empty())
            result_ = SelectionResult{*exporting_, std::move(update->export_image), region_, ocr_alternate_, {}, true};
        if (exporting_ && !result_) capture_failed_ = true;
        close();
        return;
    }
    if (manual_takeover_) stop_auto();
    if (update->step == ScrollStep::LostOverlap || update->position != viewport_position_ ||
        update->content_length != content_length_)
        auto_end_ = AutoScrollEnd::None;
    std::optional<ScrollEdge> growth;
    if (update->content_length > content_length_) growth = update->preview.last_extension;
    if (!auto_pilot_ && !capture_failed_ && update->content_length >= content_length_ &&
        (update->step == ScrollStep::Extended || update->step == ScrollStep::Revisited) &&
        update->position != viewport_position_)
        direction_.moved(GetTickCount64(), static_cast<int64_t>(update->position) - viewport_position_);
    if (update->reached_edge && !auto_pilot_) direction_.reached(GetTickCount64(), *update->reached_edge);
    viewport_length_ = update->viewport_length;
    if (auto_pilot_) auto_pilot_->set_viewport(viewport_length_);
    content_length_ = update->content_length;
    viewport_position_ = update->position;
    reached_edge_ = update->reached_edge;
    if (step_ == ScrollStep::LostOverlap && !capture_failed_ &&
        (update->step == ScrollStep::Revisited || update->step == ScrollStep::Extended))
        recently_aligned_ = SetTimer(controls_.hwnd, aligned_timer, 1500, nullptr) != 0;
    step_ = update->step;
    can_undo_ = update->can_undo;
    preview_ = std::move(update->preview);
    preview_surface_.bitmap.Reset();
    if (capture_failed_ || step_ == ScrollStep::Limit) stop_auto();
    else if (auto_pilot_ && !auto_waiting_) observe_auto(growth);
    EnableWindow(buttons_[static_cast<size_t>(Action::Undo)], can_undo_ && !exporting_);
    update_labels();
    InvalidateRect(preview_panel_.hwnd, nullptr, FALSE);
    InvalidateRect(frame_.hwnd, nullptr, FALSE);
}

void LongShot::act(Action action) {
    if (ended_ || (exporting_ && action != Action::Cancel)) return;
    switch (action) {
    case Action::Auto:
        if (auto_pilot_) stop_auto();
        else if (!capture_failed_ && step_ != ScrollStep::Limit && step_ != ScrollStep::LostOverlap) start_auto();
        update_labels();
        break;
    case Action::Axis: {
        stop_auto();
        auto_end_ = AutoScrollEnd::None;
        axis_ = axis_ == ScrollAxis::Vertical ? ScrollAxis::Horizontal : ScrollAxis::Vertical;
        layout_ = layout_long_shot(region_, work_, dpi_, axis_ == ScrollAxis::Horizontal);
        preview_ = {};
        direction_ = {};
        viewport_length_ = 0;
        viewport_position_ = 0;
        content_length_ = 0;
        reached_edge_.reset();
        recently_aligned_ = false;
        KillTimer(controls_.hwnd, aligned_timer);
        step_ = ScrollStep::Unchanged;
        can_undo_ = false;
        EnableWindow(buttons_[static_cast<size_t>(Action::Undo)], FALSE);
        SetWindowTextW(buttons_[static_cast<size_t>(Action::Axis)], caption(Action::Axis));
        preview_surface_.reset();
        if (layout_.preview.empty()) ShowWindow(preview_panel_.hwnd, SW_HIDE);
        else SetWindowPos(preview_panel_.hwnd, HWND_TOPMOST, layout_.preview.left, layout_.preview.top,
                          layout_.preview.width(), layout_.preview.height(), SWP_NOACTIVATE | SWP_SHOWWINDOW);
        update_labels();
        const auto budget = preview_budget();
        sampler_.change_axis(axis_, budget.x, budget.y);
        break;
    }
    case Action::Undo:
        if (can_undo_) {
            stop_auto();
            auto_end_ = AutoScrollEnd::None;
            sampler_.undo();
        }
        break;
    case Action::Annotate: finish(Output::PinAndEdit); break;
    case Action::Pin: finish(Output::Pin); break;
    case Action::Save: finish(Output::SaveAs); break;
    case Action::Ocr: finish(Output::Ocr); break;
    case Action::Translate: finish(Output::Translate); break;
    case Action::Cancel: finish({}); break;
    case Action::Copy: finish(Output::Copy); break;
    }
}

void LongShot::start_auto() {
    auto_end_ = AutoScrollEnd::None;
    auto_time_ = 0;
    last_auto_wheel_ = 0;
    last_tick_ = GetTickCount64();
    if (!IsWindow(source_window_)) { auto_end_ = AutoScrollEnd::InputUnavailable; return; }
    // A native button can activate its toolbar even when the toolbar uses WS_EX_NOACTIVATE.
    // Return focus only on this user action, while that toolbar is still the foreground window.
    if (GetForegroundWindow() == controls_.hwnd) {
        const auto center = handle_point(region_, Handle::None);
        if (GetAncestor(WindowFromPoint({center.x, center.y}), GA_ROOT) == source_window_)
            SetForegroundWindow(source_window_);
    }
    if (start_wheel_watch() && SetTimer(controls_.hwnd, wheel_timer, 32, nullptr)) {
        const bool horizontal = axis_ == ScrollAxis::Horizontal;
        const auto& hint = remembered_wheel[horizontal];
        DWORD process{};
        GetWindowThreadProcessId(source_window_, &process);
        const bool reversed = hint.window == source_window_ && hint.process == process && hint.reversed;
        park_auto_cursor();
        const int probe_count = parked_cursor_ ? parked_cursor_->targets.count : 1;
        target_edge_ = direction_.edge();
        auto_pilot_.emplace(viewport_length_, dpi_, viewport_position_, reversed, probe_count, target_edge_);
        auto_waiting_ = true;
    } else {
        stop_auto();
        auto_end_ = AutoScrollEnd::InputUnavailable;
    }
    SetWindowTextW(buttons_[static_cast<size_t>(Action::Auto)], caption(Action::Auto));
}

void LongShot::park_auto_cursor() {
    POINT original{};
    const auto button = buttons_[static_cast<size_t>(Action::Auto)];
    if (!GetCursorPos(&original) || WindowFromPoint(original) != button ||
        GetAncestor(GetForegroundWindow(), GA_ROOT) != source_window_) return;
    Rect client{};
    RECT raw{};
    if (GetClientRect(source_window_, &raw)) {
        SetLastError(ERROR_SUCCESS);
        if (MapWindowPoints(source_window_, HWND_DESKTOP, reinterpret_cast<POINT*>(&raw), 2) || !GetLastError())
            client = rect(raw);
    }
    const auto candidates = auto_scroll_targets(region_, client, dpi_);
    AutoScrollTargets reachable;
    for (int i = 0; i < candidates.count; ++i) {
        if (can_park_cursor(source_window_, candidates.points[i]))
            reachable.points[reachable.count++] = candidates.points[i];
    }
    if (!reachable.count) {
        const auto center = handle_point(region_, Handle::None);
        if (!can_park_cursor(source_window_, center)) return;
        reachable.points[reachable.count++] = center;
    }
    const auto target = reachable.points.front();
    parked_cursor_ = ParkedCursor{point(original), target, reachable};
    if (!SetCursorPos(target.x, target.y)) parked_cursor_.reset();
}

void LongShot::advance_auto_cursor(int probe) {
    if (!parked_cursor_ || probe == parked_cursor_->probe) return;
    const auto target = parked_cursor_->targets.points[probe];
    const auto previous = parked_cursor_->landing;
    parked_cursor_->probe = probe;
    if (!can_park_cursor(source_window_, target)) return;
    if (screen_cursor() != previous) { parked_cursor_.reset(); return; }
    // Set the expected point before the low-level hook can receive WM_MOUSEMOVE.
    parked_cursor_->landing = target;
    if (!SetCursorPos(target.x, target.y) && parked_cursor_) parked_cursor_->landing = previous;
}

void LongShot::restore_auto_cursor() {
    if (!parked_cursor_) return;
    const auto original = parked_cursor_->original, landing = parked_cursor_->landing;
    parked_cursor_.reset();
    const auto foreground = GetAncestor(GetForegroundWindow(), GA_ROOT);
    POINT current{};
    if (!manual_takeover_ && (foreground == source_window_ || foreground == controls_.hwnd) &&
        GetCursorPos(&current) && point(current) == landing &&
        WindowFromPoint({original.x, original.y}) == buttons_[static_cast<size_t>(Action::Auto)])
        SetCursorPos(original.x, original.y);
}

bool LongShot::start_wheel_watch() {
    if (wheel_owner_) return wheel_owner_ == this;
    wheel_hook_ = SetWindowsHookExW(WH_MOUSE_LL, watch_wheel, GetModuleHandleW(nullptr), 0);
    if (wheel_hook_) wheel_owner_ = this;
    return wheel_hook_ != nullptr;
}

void LongShot::stop_wheel_watch() {
    if (wheel_owner_ == this) wheel_owner_ = nullptr;
    if (wheel_hook_) { UnhookWindowsHookEx(wheel_hook_); wheel_hook_ = nullptr; }
}

LRESULT CALLBACK LongShot::watch_wheel(int code, WPARAM event, LPARAM data) {
    auto* owner = wheel_owner_;
    if (code == HC_ACTION && owner && event == WM_MOUSEMOVE && owner->parked_cursor_ &&
        point(reinterpret_cast<const MSLLHOOKSTRUCT*>(data)->pt) != owner->parked_cursor_->landing)
        owner->parked_cursor_.reset();
    if (code == HC_ACTION && owner && (event == WM_MOUSEWHEEL || event == WM_MOUSEHWHEEL)) {
        const auto& mouse = *reinterpret_cast<const MSLLHOOKSTRUCT*>(data);
        const bool horizontal = event == WM_MOUSEHWHEEL;
        const int delta = GET_WHEEL_DELTA_WPARAM(mouse.mouseData);
        if (mouse.dwExtraInfo == automatic_wheel_tag && owner->auto_pilot_ &&
            horizontal == (owner->axis_ == ScrollAxis::Horizontal))
            owner->auto_pilot_->observed_wheel(horizontal ? delta : -delta);
        if (delta && mouse.dwExtraInfo != automatic_wheel_tag && owner->source_window_) {
            const auto target = WindowFromPoint(mouse.pt);
            if (GetAncestor(target, GA_ROOT) == owner->source_window_ || GetAncestor(target, GA_ROOTOWNER) == owner->source_window_) {
                // Stop before the next timer tick. The original event still goes to the source.
                const auto now = GetTickCount64();
                owner->take_over(now);
                if (horizontal == (owner->axis_ == ScrollAxis::Horizontal)) {
                    const bool unmodified = GetAsyncKeyState(VK_CONTROL) >= 0 && GetAsyncKeyState(VK_SHIFT) >= 0 &&
                                            GetAsyncKeyState(VK_MENU) >= 0;
                    const int forward = horizontal ? delta : -delta;
                    if (unmodified) owner->direction_.wheel(now, forward);
                    owner->sampler_.observe_wheel(-forward, unmodified);
                }
            }
        }
    }
    return CallNextHookEx(nullptr, code, event, data);
}

void LongShot::take_over(uint64_t now) {
    if (!auto_pilot_ || manual_takeover_) return;
    direction_.stopped(now, auto_pilot_->reversed());
    manual_takeover_ = true;
}

void LongShot::observe_auto(std::optional<ScrollEdge> growth) {
    // Record the actual delivery time. The preceding timer tick can
    // predate this preview by an entire wheel interval.
    const auto now = GetTickCount64();
    auto_time_ += now - last_tick_;
    last_tick_ = now;
    auto_pilot_->observe(auto_time_, viewport_position_, step_ == ScrollStep::LostOverlap, growth);
    // A keyboard command or an in-page control may never send a wheel.
    if (const auto movement = auto_pilot_->yield_movement()) {
        take_over(now);
        direction_.moved(now, movement);
        stop_auto();
    }
}

void LongShot::stop_auto() {
    if (auto_pilot_ && !manual_takeover_)
        direction_.stopped(GetTickCount64(), auto_pilot_->reversed());
    sampler_.automatic(false);
    restore_auto_cursor();
    manual_takeover_ = false;
    if (auto_pilot_) {
        if (auto_pilot_->direction_confirmed()) {
            DWORD process{};
            if (GetWindowThreadProcessId(source_window_, &process))
                remembered_wheel[axis_ == ScrollAxis::Horizontal] = {source_window_, process, auto_pilot_->reversed()};
        }
        KillTimer(controls_.hwnd, wheel_timer);
        auto_pilot_.reset();
        SetWindowTextW(buttons_[static_cast<size_t>(Action::Auto)], caption(Action::Auto));
    }
    auto_waiting_ = false;
}

void LongShot::auto_scroll() {
    if (!auto_pilot_) return;
    if (!IsWindow(source_window_)) { stop_auto(); auto_end_ = AutoScrollEnd::InputUnavailable; update_labels(); return; }
    const auto cursor = screen_cursor();
    // A program may reposition the pointer without producing a low-level mouse event.
    if (parked_cursor_ && cursor != parked_cursor_->landing) parked_cursor_.reset();
    const auto over = GetAncestor(WindowFromPoint({cursor.x, cursor.y}), GA_ROOT);
    const bool ready = region_.contains(cursor) && over == source_window_ &&
                       GetAncestor(GetForegroundWindow(), GA_ROOT) == source_window_ &&
                       !(GetAsyncKeyState(VK_CONTROL) & 0x8000) && !(GetAsyncKeyState(VK_SHIFT) & 0x8000) &&
                       !(GetAsyncKeyState(VK_MENU) & 0x8000) && !(GetAsyncKeyState(VK_LBUTTON) & 0x8000) &&
                       !(GetAsyncKeyState(VK_RBUTTON) & 0x8000);
    if (manual_takeover_) { stop_auto(); update_labels(); return; }
    const auto now = GetTickCount64();
    const auto elapsed = now - last_tick_;
    last_tick_ = now;
    sampler_.automatic(ready);
    if (!ready) {
        if (!auto_waiting_) { auto_waiting_ = true; update_labels(); }
        return;
    }
    if (auto_waiting_) {
        auto_waiting_ = false;
        observe_auto();
        update_labels();
        if (!auto_pilot_) return;
    } else auto_time_ += elapsed;
    const int delta = auto_pilot_->next(auto_time_, !last_auto_wheel_ || sampler_.sampled_after(last_auto_wheel_));
    if (auto_pilot_->end() != AutoScrollEnd::None) {
        auto_end_ = auto_pilot_->end();
        if (auto_end_ == AutoScrollEnd::Edge && auto_pilot_->forward_edge() == target_edge_)
            sampler_.confirm_auto_edge(target_edge_, viewport_position_);
        stop_auto();
        update_labels();
        return;
    }
    if (!delta) {
        advance_auto_cursor(auto_pilot_->probe_index());
        return;
    }
    INPUT input{};
    input.type = INPUT_MOUSE;
    const bool vertical = axis_ == ScrollAxis::Vertical;
    input.mi.dwFlags = vertical ? MOUSEEVENTF_WHEEL : MOUSEEVENTF_HWHEEL;
    input.mi.dwExtraInfo = automatic_wheel_tag;
    input.mi.mouseData = static_cast<DWORD>(vertical ? -delta : delta);
    auto_pilot_->expect_wheel(delta);
    if (SendInput(1, &input, sizeof(input)) == 1) {
        last_auto_wheel_ = GetTickCount64();
    } else {
        stop_auto();
        auto_end_ = AutoScrollEnd::InputUnavailable;
        update_labels();
    }
}

void LongShot::hide_panels() {
    for (const auto* panel : {&controls_, &preview_panel_, &frame_})
        if (panel->hwnd) ShowWindow(panel->hwnd, SW_HIDE);
}

void LongShot::finish(std::optional<Output> output) {
    if (ended_) return;
    stop_auto();
    stop_wheel_watch();
    if (output) {
        exporting_ = output;
        ocr_alternate_ = output == Output::Ocr && GetKeyState(VK_MENU) < 0;
        for (size_t i = 0; i < buttons_.size(); ++i)
            if (i != static_cast<size_t>(Action::Cancel)) EnableWindow(buttons_[i], FALSE);
        update_labels();
        sampler_.finish();
    } else close();
}

void LongShot::close() {
    if (ended_) return;
    ended_ = true;
    stop_auto();
    stop_wheel_watch();
    hide_panels();
    PostMessageW(host_, long_shot_done, 0, reinterpret_cast<LPARAM>(controls_.hwnd));
}

} // namespace wsnip::win
