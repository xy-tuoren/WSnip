#include "core/recording.hpp"
#include "win/history_preview.hpp"
#include "win/image_io.hpp"
#include "win/messages.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"
#include "win/shelf_items.hpp"
#include "win/ui_theme.hpp"

#include <commctrl.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <utility>
#include <windowsx.h>

namespace wsnip::win {
namespace {
constexpr auto preview_class = L"WSnip.HistoryPreview";
constexpr UINT preview_ready = WM_APP + 45;
constexpr UINT text_ready = WM_APP + 1;
constexpr int button_base = 740;
constexpr Point preview_limit{1920, 1440};

bool has_transparency(const Image& img) {
    if (img.empty()) return false;
    const int step_y = std::max(1, img.height() / 32);
    const int step_x = std::max(1, img.width() / 32);
    for (int y = 0; y < img.height(); y += step_y) {
        const auto* row = img.row(y);
        for (int x = 0; x < img.width(); x += step_x) {
            if ((row[x] >> 24) < 250) return true;
        }
    }
    return false;
}

void paint_checkerboard(Painter& pen, Rect area, int cell, bool dark) {
    if (area.empty() || cell <= 0) return;
    const auto light_sq = dark ? color(0xff232833) : color(0xfff1f4f9);
    const auto dark_sq = dark ? color(0xff191d26) : color(0xffe1e6ef);
    pen.fill(area, light_sq);
    auto& target = pen.target();
    auto* brush = pen.brush(dark_sq);
    for (int y = area.top, row = 0; y < area.bottom; y += cell, ++row) {
        const int y2 = std::min(y + cell, area.bottom);
        for (int x = area.left + (row & 1) * cell; x < area.right; x += cell * 2) {
            const int x2 = std::min(x + cell, area.right);
            target.FillRectangle(D2D1::RectF(static_cast<float>(x), static_cast<float>(y),
                                             static_cast<float>(x2), static_cast<float>(y2)), brush);
        }
    }
}
} // namespace

HistoryPreview::HistoryPreview(HWND host, CaptureHistory& history, CaptureClipboard& clipboard, const Preferences& prefs,
                               Recognize recognize, PinImage pin, EditImage edit, StageImage stage)
    : host_(host), history_(history), clipboard_(clipboard), prefs_(prefs),
      recognize_(std::move(recognize)), pin_(std::move(pin)), edit_(std::move(edit)), stage_(std::move(stage)) {}

HistoryPreview::~HistoryPreview() {
    annotator_.reset();
    clear_text();
    if (worker_.joinable()) { worker_.request_stop(); worker_.join(); }
    clear_filmstrip_cache();
    round_stroke_.Reset();
    button_target_.Reset();
    if (window_) DestroyWindow(window_);
    if (font_) DeleteObject(font_);
}

bool HistoryPreview::present(std::vector<CaptureEntry> entries, size_t index) {
    if (closing_ || index >= entries.size()) return false;
    if (!window_) {
        if (!graphics_.open()) return false;
        WNDCLASSEXW cls{};
        cls.cbSize = sizeof(cls);
        cls.style = CS_DBLCLKS;
        cls.lpfnWndProc = dispatch;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.hIcon = LoadIconW(cls.hInstance, MAKEINTRESOURCEW(101));
        cls.hIconSm = cls.hIcon;
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.lpszClassName = preview_class;
        if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
        const auto launch = screen_cursor();
        dpi_ = monitor_dpi(launch);
        const auto desktop = work_area(launch);
        const int width = std::min(dip(840, dpi_), desktop.width());
        const int height = std::min(dip(600, dpi_), desktop.height());
        const auto center = handle_point(desktop, Handle::None);
        window_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_CONTROLPARENT, preview_class, L"WSnip",
            WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
            center.x - width / 2, center.y - height / 2, width, height, host_, nullptr, cls.hInstance, this);
        if (!window_) return false;
        status_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOPREFIX,
            0, 0, 0, 0, window_, nullptr, cls.hInstance, nullptr);
        const std::array<const wchar_t*, Count> labels{
            prefs_.label(L"上一张", L"Previous"),
            prefs_.label(L"下一张", L"Next"),
            prefs_.label(L"适屏", L"Fit"),
            prefs_.label(L"贴图", L"Pin"),
            prefs_.label(L"标注", L"Edit"),
            prefs_.label(L"保存", L"Save"),
            prefs_.label(L"识字", L"OCR"),
            prefs_.label(L"复制原图", L"Copy image"),
            prefs_.label(L"置顶", L"Top"),
            prefs_.label(L"关闭", L"Close"),
        };
        for (int i = 0; i < Count; ++i) {
            buttons_[i] = CreateWindowExW(0, L"BUTTON", labels[i], WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                0, 0, 0, 0, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(button_base + i)), cls.hInstance, nullptr);
            if (!buttons_[i] || !SetWindowSubclass(buttons_[i], button_proc, 1, reinterpret_cast<DWORD_PTR>(this))) return false;
        }
        if (!status_) return false;
        fonts();
        apply_window_chrome(window_, prefs_.appearance, prefs_.surface_style, SurfaceRole::Window);
        layout();
    }
    session_edits_.clear();
    clear_filmstrip_cache();
    entries_ = std::move(entries);
    select(index);
    layout();
    ShowWindow(window_, SW_SHOWNORMAL);
    SetForegroundWindow(window_);
    SetFocus(window_);
    return true;
}

void HistoryPreview::refresh_appearance() {
    if (!window_) return;
    apply_window_chrome(window_, prefs_.appearance, prefs_.surface_style, SurfaceRole::Window);
    RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_ERASE);
}

void HistoryPreview::fonts() {
    const auto font = CreateFontW(-dip(13, dpi_), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    if (!font) return;
    for (const auto button : buttons_) SendMessageW(button, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    SendMessageW(status_, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    if (font_) DeleteObject(font_);
    font_ = font;
}

void HistoryPreview::layout() {
    if (!status_) return;
    RECT client{};
    GetClientRect(window_, &client);
    const int width = client.right, height = client.bottom;
    if (annotator_ && annotator_->window()) {
        MoveWindow(annotator_->window(), 0, 0, width, height, TRUE);
        return;
    }
    const int edge = dip(12, dpi_), gap = dip(6, dpi_), h = dip(28, dpi_);
    const int footer = std::max(0, height - edge - h);
    // Keep the exact viewport geometry expected by live text fit mapping at default Fit scale.
    viewport_ = {edge, edge, width - edge, footer - dip(28, dpi_)};

    const bool show_pin = static_cast<bool>(pin_);
    const bool show_edit = true;
    const bool show_ocr = static_cast<bool>(recognize_);
    const bool narrow = width < dip(680, dpi_);

    std::vector<int> left_ids{Previous, Next};
    std::vector<int> right_ids;
    if (!narrow) right_ids.push_back(Zoom);
    if (show_pin && !narrow) right_ids.push_back(Pin);
    if (show_edit && !narrow) right_ids.push_back(Edit);
    if (!narrow) right_ids.push_back(Save);
    if (show_ocr) right_ids.push_back(Ocr);
    right_ids.push_back(Copy);
    if (!narrow) right_ids.push_back(Topmost);
    right_ids.push_back(Close);

    for (int i = 0; i < Count; ++i) {
        const bool vis = std::ranges::find(left_ids, i) != left_ids.end() ||
                         std::ranges::find(right_ids, i) != right_ids.end();
        ShowWindow(buttons_[i], vis ? SW_SHOWNA : SW_HIDE);
    }

    const auto btn_width = [&](int id) {
        if (id == Copy) return dip(96, dpi_);
        if (id == Previous) return dip(76, dpi_);
        if (id == Next) return dip(66, dpi_);
        if (id == Zoom) return dip(52, dpi_);
        if (id == Close) return dip(66, dpi_);
        if (id == Pin || id == Topmost) return dip(60, dpi_);
        return dip(62, dpi_);
    };

    int total_right = 0;
    for (size_t i = 0; i < right_ids.size(); ++i) {
        total_right += btn_width(right_ids[i]);
        if (i + 1 < right_ids.size()) total_right += gap;
    }
    int total_left = 0;
    for (size_t i = 0; i < left_ids.size(); ++i) {
        total_left += btn_width(left_ids[i]);
        if (i + 1 < left_ids.size()) total_left += gap;
    }
    const int available = std::max(1, width - 2 * edge);
    const float shrink = (total_left + total_right + gap * 2 > available)
        ? static_cast<float>(available - gap * 2) / static_cast<float>(std::max(1, total_left + total_right))
        : 1.0f;

    int x = edge;
    for (const int id : left_ids) {
        const int w = std::max(dip(36, dpi_), static_cast<int>(std::lround(btn_width(id) * shrink)));
        MoveWindow(buttons_[id], x, footer, w, h, TRUE);
        x += w + gap;
    }
    int rx = width - edge;
    for (auto it = right_ids.rbegin(); it != right_ids.rend(); ++it) {
        const int w = std::max(dip(36, dpi_), static_cast<int>(std::lround(btn_width(*it) * shrink)));
        rx -= w;
        MoveWindow(buttons_[*it], rx, footer, w, h, TRUE);
        rx -= gap;
    }

    MoveWindow(status_, edge, footer - dip(24, dpi_), std::max(0, width - 2 * edge), dip(20, dpi_), TRUE);
    layout_filmstrip(width, edge, footer);
    const bool show_strip = entries_.size() > 1 && !filmstrip_slots_.empty();
    ShowWindow(status_, show_strip ? SW_HIDE : SW_SHOWNA);
    InvalidateRect(window_, nullptr, FALSE);
}

void HistoryPreview::layout_filmstrip(int width, int edge, int footer) {
    filmstrip_slots_.clear();
    if (entries_.size() <= 1 || viewport_.empty()) return;
    const int strip_top = viewport_.bottom + dip(3, dpi_);
    const int strip_bottom = footer - dip(3, dpi_);
    const int strip_h = strip_bottom - strip_top;
    const int strip_w = width - 2 * edge;
    if (strip_h < dip(12, dpi_) || strip_w < dip(80, dpi_)) return;

    const int slot_w = dip(34, dpi_);
    const int gap = dip(5, dpi_);
    const int counter_reserve = dip(56, dpi_);
    const int usable_w = std::max(slot_w, strip_w - counter_reserve);
    const size_t fit_count = static_cast<size_t>(std::max(1, (usable_w + gap) / (slot_w + gap)));
    const size_t visible = std::min<size_t>({entries_.size(), fit_count, 16});
    size_t start = 0;
    if (entries_.size() > visible) {
        const size_t half = visible / 2;
        if (index_ > half) start = std::min(index_ - half, entries_.size() - visible);
    }
    const int total_w = static_cast<int>(visible) * slot_w + static_cast<int>(visible - 1) * gap;
    int x = edge + (strip_w - total_w) / 2;
    filmstrip_slots_.reserve(visible);
    for (size_t i = 0; i < visible; ++i) {
        filmstrip_slots_.push_back(FilmstripSlot{start + i, {x, strip_top, x + slot_w, strip_bottom}});
        x += slot_w + gap;
    }
}

std::optional<size_t> HistoryPreview::filmstrip_hit(Point pt) const {
    for (const auto& slot : filmstrip_slots_) {
        if (slot.bounds.contains(pt)) return slot.entry_index;
    }
    return std::nullopt;
}

void HistoryPreview::clear_filmstrip_cache() {
    thumb_bitmaps_.clear();
    hovered_thumb_.reset();
}

void HistoryPreview::paint_filmstrip(Painter& painter, const UiTheme& theme, float scale) {
    if (entries_.size() <= 1 || filmstrip_slots_.empty() || !surface_.target) return;
    auto* target = surface_.target.Get();
    const float cr = 4.0f * scale;
    const auto slot_bg = theme.contrast ? theme.card_bg
                       : (theme.dark ? color(0xff141821) : color(0xffcfd7e5));

    for (const auto& slot : filmstrip_slots_) {
        if (slot.entry_index >= entries_.size()) continue;
        const bool active = slot.entry_index == index_;
        const bool hovered = !active && hovered_thumb_ && *hovered_thumb_ == slot.entry_index;
        const auto& entry = entries_[slot.entry_index];

        painter.round(slot.bounds, cr, slot_bg);

        ComPtr<ID2D1Bitmap> bmp;
        if (const auto it = thumb_bitmaps_.find(entry.name); it != thumb_bitmaps_.end()) {
            bmp = it->second;
        } else {
            Image thumb;
            if (const auto edit_it = session_edits_.find(entry.name); edit_it != session_edits_.end() && edit_it->second.image) {
                const auto fit = aspect_fit_rect({0, 0, dip(96, dpi_), dip(64, dpi_)},
                                                 {edit_it->second.image->width(), edit_it->second.image->height()});
                thumb = scale_recording_frame(*edit_it->second.image, {std::max(1, fit.width()), std::max(1, fit.height())});
            } else {
                thumb = history_.thumbnail(entry);
            }
            if (!thumb.empty()) bmp = make_bitmap(*target, thumb);
            thumb_bitmaps_.emplace(entry.name, bmp);
        }

        if (bmp) {
            const Rect inner = slot.bounds.inflated(-std::max(1, dip(1, dpi_)));
            const auto sz = bmp->GetPixelSize();
            const Rect dest = aspect_fit_rect(inner, {static_cast<int>(sz.width), static_cast<int>(sz.height)});
            target->PushAxisAlignedClip(box(inner), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            target->DrawBitmap(bmp.Get(), box(dest), active ? 1.0f : (hovered ? 0.94f : 0.72f),
                               D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            target->PopAxisAlignedClip();
        }

        const auto stroke = active ? theme.accent
                          : hovered ? theme.border_strong
                          : theme.border_hairline;
        const float sw = active ? std::max(1.8f, 2.0f * scale)
                       : hovered ? std::max(1.2f, 1.3f * scale)
                       : std::max(1.0f, 1.0f * scale);
        painter.round_border(slot.bounds, cr, stroke, sw);
    }

    // Compact page indicator cleanly aligned to the right of the centered filmstrip.
    const auto counter = std::to_wstring(index_ + 1) + L" / " + std::to_wstring(entries_.size());
    const int label_x = filmstrip_slots_.back().bounds.right + dip(10, dpi_);
    const int label_right = viewport_.right;
    if (label_right - label_x >= dip(36, dpi_)) {
        const Rect badge{label_x, filmstrip_slots_.front().bounds.top,
                         std::min(label_right, label_x + dip(48, dpi_)), filmstrip_slots_.front().bounds.bottom};
        painter.centered(badge, counter, 10.5f * scale, theme.ink_muted, true);
    }
}

void HistoryPreview::paint_status_toast(Painter& painter, const UiTheme& theme, float scale) {
    if (entries_.size() <= 1 || !status_message_ || !status_message_[0] || viewport_.empty()) return;
    const std::wstring_view msg(status_message_);
    const auto text_sz = painter.measure(msg, 11.5f * scale, false);
    const int pad_x = dip(14, dpi_);
    const int toast_w = std::min(viewport_.width() - dip(24, dpi_), std::max(dip(80, dpi_), text_sz.x + pad_x * 2));
    const int toast_h = dip(26, dpi_);
    const int cx = viewport_.left + viewport_.width() / 2;
    const int bottom = viewport_.bottom - dip(10, dpi_);
    const Rect pill{cx - toast_w / 2, bottom - toast_h, cx - toast_w / 2 + toast_w, bottom};
    paint_porcelain_panel(painter, pill, toast_h * 0.5f, theme, scale, true);
    painter.centered(pill, msg, 11.5f * scale, theme.ink_primary, false);
}

void HistoryPreview::draw_button(const DRAWITEMSTRUCT& item) {
    if (!button_target_) {
        const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
        if (FAILED(graphics_.d2d->CreateDCRenderTarget(&props, &button_target_))) return;
    }
    if (!round_stroke_ && graphics_.d2d) {
        const auto stroke_props = D2D1::StrokeStyleProperties(
            D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
        graphics_.d2d->CreateStrokeStyle(&stroke_props, nullptr, 0, &round_stroke_);
    }
    if (FAILED(button_target_->BindDC(item.hDC, &item.rcItem))) return;

    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    const float scale = dpi_ / 96.0f;
    const Rect area{0, 0, item.rcItem.right - item.rcItem.left, item.rcItem.bottom - item.rcItem.top};
    const int id = static_cast<int>(item.CtlID) - button_base;
    const bool disabled = (item.itemState & ODS_DISABLED) != 0;
    const bool pressed = (item.itemState & ODS_SELECTED) != 0;
    const bool focused = (item.itemState & ODS_FOCUS) != 0;
    const bool hovered = !disabled && hovered_button_ == item.hwndItem;
    const bool primary = id == Copy && !disabled;
    const bool active_toggle = (id == Topmost && topmost_) || (id == Zoom && manual_zoom_);

    const auto glyph = [&]() -> UiGlyph {
        switch (id) {
        case Previous: return UiGlyph::StepBack;
        case Next: return UiGlyph::StepForward;
        case Pin: return UiGlyph::Pin;
        case Edit: return UiGlyph::Edit;
        case Save: return UiGlyph::Save;
        case Ocr: return UiGlyph::ScanText;
        case Copy: return UiGlyph::Copy;
        case Topmost: return topmost_ ? UiGlyph::PinFilled : UiGlyph::Pin;
        case Close: return UiGlyph::Close;
        default: return UiGlyph::None;
        }
    }();

    wchar_t caption[48]{};
    GetWindowTextW(item.hwndItem, caption, static_cast<int>(std::size(caption)));

    button_target_->BeginDraw();
    button_target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    button_target_->Clear(theme.canvas_bg);
    Painter pen(*button_target_.Get(), graphics_);
    const Rect pill = area.inflated(-1);
    const float radius = 6.5f * scale;

    if (primary) {
        paint_primary_cta(pen, pill, radius, theme, hovered, pressed, scale);
    } else if (active_toggle) {
        pen.round(pill, radius, theme.active_soft_fill);
        pen.round_border(pill, radius, theme.accent, std::max(1.0f, (focused ? 1.5f : 1.0f) * scale));
    } else if (theme.contrast || hovered || pressed || focused) {
        const auto bg = pressed ? theme.active_soft_fill
                      : hovered ? theme.control_hover
                      : theme.control_bg;
        pen.round(pill, radius, bg);
        const auto stroke = focused ? theme.accent : theme.border_hairline;
        pen.round_border(pill, radius, stroke, focused ? std::max(1.5f, 1.5f * scale) : std::max(1.0f, 1.0f * scale));
    }
    if (primary && focused) {
        pen.round_border(area.inflated(-1), radius, theme.contrast ? theme.ink_primary : theme.on_accent, std::max(1.5f, 1.5f * scale));
    }

    auto ink = disabled ? theme.ink_muted
             : primary ? theme.on_accent
             : active_toggle ? theme.accent
             : theme.ink_primary;
    if (disabled) ink.a = 0.45f;

    const float font_px = 11.5f * scale;
    const bool bold = primary || active_toggle;
    const bool show_glyph = glyph != UiGlyph::None && pill.width() >= dip(46, dpi_);
    if (show_glyph) {
        const float icon_sz = 12.0f * scale;
        const float icon_gap = 4.0f * scale;
        const auto text_sz = pen.measure(caption, font_px, bold);
        const float total_w = std::min(static_cast<float>(pill.width() - dip(6, dpi_)),
                                       icon_sz + icon_gap + static_cast<float>(text_sz.x));
        const float start_x = pill.left + (pill.width() - total_w) * 0.5f;
        const float cy = pill.top + pill.height() * 0.5f;
        const D2D1_RECT_F icon_box = D2D1::RectF(start_x, cy - icon_sz * 0.5f, start_x + icon_sz, cy + icon_sz * 0.5f);
        draw_ui_glyph(*button_target_.Get(), pen.brush(ink), round_stroke_.Get(), glyph, icon_box, ink, std::max(1.15f, 1.25f * scale));
        const Rect text_rect{static_cast<int>(std::lround(start_x + icon_sz + icon_gap)), pill.top,
                             std::max(pill.right - dip(2, dpi_), static_cast<int>(std::lround(start_x + total_w)) + dip(2, dpi_)),
                             pill.bottom};
        pen.centered(text_rect, caption, font_px, ink, bold);
    } else {
        pen.centered(pill, caption, font_px, ink, bold);
    }
    if (FAILED(button_target_->EndDraw())) button_target_.Reset();
}

void HistoryPreview::paint() {
    PAINTSTRUCT painting{};
    BeginPaint(window_, &painting);
    struct End { HWND window; PAINTSTRUCT& paint; ~End() { EndPaint(window, &paint); } } end{window_, painting};
    auto* prev_target = surface_.target.Get();
    if (!surface_.open(graphics_, window_, {}, false)) return;
    if (surface_.target.Get() != prev_target) thumb_bitmaps_.clear();
    if (!surface_.bitmap && preview_) surface_.bitmap = make_bitmap(*surface_.target.Get(), *preview_);
    auto* target = surface_.target.Get();
    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    const float scale = dpi_ / 96.0f;

    target->BeginDraw();
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    target->Clear(theme.canvas_bg);
    Painter painter(*target, graphics_);

    if (!viewport_.empty()) {
        // Darkroom studio stage matching MSnip's Pro Image Preview.
        const auto stage_bg = theme.contrast ? theme.canvas_bg
                            : (theme.dark ? color(0xff0b0d11) : color(0xffdde3ee));
        painter.round(viewport_, 8.0f * scale, stage_bg);
        painter.round_border(viewport_, 8.0f * scale, theme.border_hairline, std::max(1.0f, 1.0f * scale));
    }

    if (surface_.bitmap && !viewport_.empty()) {
        const auto image_area = placement();
        target->PushAxisAlignedClip(box(viewport_.inflated(-1)), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        if (!theme.contrast) {
            const int spread = std::max(1, dip(2, dpi_));
            const int drop = std::max(2, dip(3, dpi_));
            painter.round(image_area.inflated(spread).offset(0, drop), 2.0f * scale,
                          D2D1::ColorF(0.04f, 0.08f, 0.16f, theme.dark ? 0.42f : 0.17f));
        }
        if (checkerboard_override_.value_or(has_transparency(*preview_))) {
            paint_checkerboard(painter, image_area, std::max(6, dip(10, dpi_)), theme.dark);
        }
        painter.border(image_area.inflated(1), theme.border_strong, std::max(1.0f, 1.0f * scale));
        const auto interp = (manual_zoom_ && zoom_ >= 2.0f)
            ? D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR
            : D2D1_BITMAP_INTERPOLATION_MODE_LINEAR;
        target->DrawBitmap(surface_.bitmap.Get(), box(image_area), 1, interp);
        paint_image_text(painter, text_, {preview_->width(), preview_->height()}, image_area);
        target->PopAxisAlignedClip();

        // Translucent Zoom HUD pill when manually zoomed.
        if (manual_zoom_) {
            const int pct = static_cast<int>(std::lround(zoom_ * 100.0f));
            const std::wstring hud = std::to_wstring(pct) + L"%";
            const int hud_w = dip(58, dpi_), hud_h = dip(26, dpi_), pad = dip(10, dpi_);
            const Rect pill{viewport_.right - pad - hud_w, viewport_.top + pad, viewport_.right - pad, viewport_.top + pad + hud_h};
            paint_porcelain_panel(painter, pill, hud_h * 0.5f, theme, scale, true);
            painter.centered(pill, hud, 12.0f * scale, theme.ink_primary, true);
        }
    }

    paint_filmstrip(painter, theme, scale);
    paint_status_toast(painter, theme, scale);

    if (FAILED(target->EndDraw())) {
        thumb_bitmaps_.clear();
        surface_.reset();
    }
}

void HistoryPreview::select(size_t index) {
    if (annotator_) annotator_.reset();
    // Preserve any un-discarded in-place edits on the current entry before stepping to another page.
    if (index_ < entries_.size() && edited_image_) {
        session_edits_[entries_[index_].name] = SessionEdit{edited_image_, edited_canvas_};
    }
    index_ = index;
    hovered_thumb_.reset();
    clear_text();
    reset_zoom();
    edited_image_.reset();
    edited_canvas_.reset();
    preview_.reset();
    surface_.bitmap.Reset();
    if (window_) {
        RECT client{};
        GetClientRect(window_, &client);
        const int edge = dip(12, dpi_), h = dip(28, dpi_);
        const int footer = std::max(0, static_cast<int>(client.bottom) - edge - h);
        layout_filmstrip(static_cast<int>(client.right), edge, footer);
    }
    if (const auto it = session_edits_.find(entries_[index_].name); it != session_edits_.end() && it->second.image) {
        edited_canvas_ = it->second.canvas;
        update_preview_from_edited(it->second.image);
        status_message_ = prefs_.label(L"已恢复本页修改", L"Restored edits for this image");
        update();
        return;
    }
    const auto size = entries_[index_].size;
    const auto title = std::wstring(prefs_.label(L"最近截图", L"Recent captures")) + L"  ·  " + std::to_wstring(index_ + 1) + L" / " +
        std::to_wstring(entries_.size()) + L"  ·  " + std::to_wstring(size.x) + L" × " + std::to_wstring(size.y);
    SetWindowTextW(window_, title.c_str());
    request(Job::Preview);
}

void HistoryPreview::step(int direction) {
    const auto count = static_cast<int>(entries_.size());
    if (count > 1) select(static_cast<size_t>((static_cast<int>(index_) + direction + count) % count));
}

void HistoryPreview::reset_zoom() {
    manual_zoom_ = false;
    zoom_ = 1.0f;
    pan_ = {};
    panning_ = false;
    if (buttons_[Zoom]) SetWindowTextW(buttons_[Zoom], prefs_.label(L"适屏", L"Fit"));
}

float HistoryPreview::fit_scale() const {
    if (!preview_ || viewport_.empty()) return 1.0f;
    const float sx = static_cast<float>(viewport_.width()) / static_cast<float>(std::max(1, preview_->width()));
    const float sy = static_cast<float>(viewport_.height()) / static_cast<float>(std::max(1, preview_->height()));
    return std::min({1.0f, sx, sy});
}

void HistoryPreview::set_zoom(float factor, std::optional<Point> focus) {
    if (!preview_ || viewport_.empty()) return;
    const float clamped = std::clamp(factor, 0.2f, 8.0f);
    const Rect before = placement();
    const float old_scale = manual_zoom_ ? zoom_ : fit_scale();
    manual_zoom_ = true;
    zoom_ = clamped;
    if (focus && !before.empty() && old_scale > 0.0f) {
        const float rel_x = static_cast<float>(focus->x - (before.left + before.width() / 2)) / old_scale;
        const float rel_y = static_cast<float>(focus->y - (before.top + before.height() / 2)) / old_scale;
        const Point center{viewport_.left + viewport_.width() / 2, viewport_.top + viewport_.height() / 2};
        pan_.x = focus->x - center.x - static_cast<int>(std::lround(rel_x * zoom_));
        pan_.y = focus->y - center.y - static_cast<int>(std::lround(rel_y * zoom_));
    }
    const int pct = static_cast<int>(std::lround(zoom_ * 100.0f));
    const std::wstring label = std::to_wstring(pct) + L"%";
    if (buttons_[Zoom]) {
        SetWindowTextW(buttons_[Zoom], label.c_str());
        InvalidateRect(buttons_[Zoom], nullptr, FALSE);
    }
    InvalidateRect(window_, nullptr, FALSE);
}

void HistoryPreview::toggle_actual_size() {
    if (manual_zoom_) {
        reset_zoom();
        if (buttons_[Zoom]) InvalidateRect(buttons_[Zoom], nullptr, FALSE);
        InvalidateRect(window_, nullptr, FALSE);
    } else {
        set_zoom(1.0f);
    }
}

void HistoryPreview::toggle_topmost() {
    topmost_ = !topmost_;
    SetWindowPos(window_, topmost_ ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
    if (buttons_[Topmost]) InvalidateRect(buttons_[Topmost], nullptr, FALSE);
}

void HistoryPreview::apply_long_image_fit() {
    if (!preview_ || viewport_.empty() || manual_zoom_) return;
    // Tall scrolling captures (aspect > 2.1) open at readable width top-aligned instead of a tiny sliver.
    if (preview_->width() > 0 && static_cast<float>(preview_->height()) > static_cast<float>(preview_->width()) * 2.1f &&
        preview_->height() > viewport_.height()) {
        const float readable = std::min(1.0f, static_cast<float>(std::max(1, viewport_.width() - dip(24, dpi_))) /
                                              static_cast<float>(preview_->width()));
        if (readable > fit_scale() * 1.15f) {
            manual_zoom_ = true;
            zoom_ = readable;
            const int scaled_h = static_cast<int>(std::lround(preview_->height() * zoom_));
            pan_ = {0, std::max(0, (scaled_h - viewport_.height()) / 2)};
            if (buttons_[Zoom]) {
                const std::wstring label = std::to_wstring(static_cast<int>(std::lround(zoom_ * 100.0f))) + L"%";
                SetWindowTextW(buttons_[Zoom], label.c_str());
                InvalidateRect(buttons_[Zoom], nullptr, FALSE);
            }
        }
    }
}

void HistoryPreview::transform_preview(int quarter_turns, bool flip_h) {
    if (closing_ || annotator_ || !preview_ || index_ >= entries_.size()) return;
    auto base = edited_image_;
    if (!base) base = history_.snapshot(entries_[index_]);
    if (!base || base->empty()) base = preview_;
    if (!base || base->empty()) return;
    Image next = *base;
    for (int i = 0; i < (quarter_turns & 3); ++i) next = next.rotated_right();
    if (flip_h) next.flip_horizontal();
    if (next.empty()) return;
    edited_canvas_.reset();
    auto full = std::make_shared<const Image>(std::move(next));
    update_preview_from_edited(full);
    session_edits_[entries_[index_].name] = SessionEdit{edited_image_, std::nullopt};
    status_message_ = flip_h ? prefs_.label(L"已水平翻转", L"Flipped horizontally")
                             : quarter_turns == 3 ? prefs_.label(L"已逆时针旋转 90°", L"Rotated 90° CCW")
                                                  : prefs_.label(L"已顺时针旋转 90°", L"Rotated 90° CW");
    update();
}

void HistoryPreview::revert_edits() {
    if (closing_ || annotator_ || index_ >= entries_.size() || !edited_image_) return;
    session_edits_.erase(entries_[index_].name);
    edited_image_.reset();
    edited_canvas_.reset();
    status_message_ = prefs_.label(L"已恢复原图", L"Reverted to original");
    request(Job::Preview);
}

void HistoryPreview::begin_png_drag() {
    if (closing_ || annotator_ || !preview_ || index_ >= entries_.size()) return;
    std::filesystem::path file;
    if (!edited_image_ && !history_.directory().empty()) {
        file = history_.directory() / entries_[index_].name;
    } else if (edited_image_) {
        std::error_code ec;
        const auto dir = std::filesystem::temp_directory_path(ec);
        if (!ec) {
            file = dir / L"WSnip-preview-drag.png";
            if (!save_image(*edited_image_, ImageFormat::PNG, file, ExistingImage::Replace, save_dpi())) file.clear();
        }
    }
    if (!file.empty()) drag_shelf_file(window_, file);
}

void HistoryPreview::show_context_menu(POINT screen_pt) {
    if (closing_ || annotator_ || !preview_ || index_ >= entries_.size()) return;
    const auto menu = CreatePopupMenu();
    if (!menu) return;
    const std::filesystem::path file = history_.directory().empty() ? std::filesystem::path{} : (history_.directory() / entries_[index_].name);
    if (stage_) AppendMenuW(menu, MF_STRING, 9, prefs_.label(L"加入暂存架", L"Add to shelf"));
    if (!file.empty()) {
        AppendMenuW(menu, MF_STRING, 1, prefs_.label(L"在资源管理器中显示", L"Show in Explorer"));
        AppendMenuW(menu, MF_STRING, 2, prefs_.label(L"用系统查看器打开", L"Open in system viewer"));
    }
    if (stage_ || !file.empty()) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 3, prefs_.label(L"顺时针旋转\tR", L"Rotate right\tR"));
    AppendMenuW(menu, MF_STRING, 4, prefs_.label(L"逆时针旋转\tShift+R", L"Rotate left\tShift+R"));
    AppendMenuW(menu, MF_STRING, 5, prefs_.label(L"水平翻转\tH", L"Flip horizontally\tH"));
    if (edited_image_) AppendMenuW(menu, MF_STRING, 6, prefs_.label(L"恢复原图", L"Revert to original"));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    const bool checker = checkerboard_override_.value_or(has_transparency(*preview_));
    AppendMenuW(menu, MF_STRING | (checker ? MF_CHECKED : 0), 7, prefs_.label(L"透明棋盘格背景\tB", L"Checkerboard background\tB"));
    AppendMenuW(menu, MF_STRING | (manual_zoom_ ? 0 : MF_GRAYED), 8, prefs_.label(L"重置缩放\tCtrl+0", L"Reset zoom\tCtrl+0"));
    const auto choice = track_themed_popup_menu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                                screen_pt.x, screen_pt.y, window_, prefs_.appearance, prefs_.surface_style);
    DestroyMenu(menu);
    if (choice == 1 && !file.empty()) {
        const std::wstring params = L"/select,\"" + file.native() + L"\"";
        ShellExecuteW(nullptr, L"open", L"explorer.exe", params.c_str(), nullptr, SW_SHOWNORMAL);
    } else if (choice == 2 && !file.empty()) {
        ShellExecuteW(nullptr, L"open", file.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else if (choice == 3) transform_preview(1, false);
    else if (choice == 4) transform_preview(3, false);
    else if (choice == 5) transform_preview(0, true);
    else if (choice == 6) revert_edits();
    else if (choice == 7) {
        checkerboard_override_ = !checker;
        InvalidateRect(window_, nullptr, FALSE);
    } else if (choice == 8) {
        reset_zoom();
        InvalidateRect(window_, nullptr, FALSE);
    } else if (choice == 9 && stage_) {
        request(Job::Stage);
    }
}

void HistoryPreview::request(Job job) {
    if (closing_ || annotator_ || (job != Job::Preview && (!preview_ || running_ == job))) return;
    if (job == Job::Ocr) ocr_alternate_ = GetKeyState(VK_MENU) < 0;
    if (job != Job::Preview && edited_image_) {
        // Operate directly on the in-place edited image instead of discarding edits by re-reading disk.
        auto current = edited_image_;
        if (job == Job::Edit) {
            enter_inline_edit(current, edited_canvas_);
            return;
        }
        if (job == Job::Copy) {
            const bool ok = clipboard_.copy(host_, std::move(current));
            status_message_ = ok ? prefs_.label(L"已复制编辑后图片", L"Edited image copied")
                                 : prefs_.label(L"无法写入剪贴板。", L"Couldn't write to the clipboard.");
            if (ok && std::exchange(copy_and_close_, false)) { close(); return; }
            copy_and_close_ = false;
            update();
            return;
        }
        if (job == Job::Save) {
            std::filesystem::path saved;
            status_message_ = quick_save_image(*current, prefs_.format, prefs_.folder, prefs_.image_template, save_dpi(), &saved)
                ? prefs_.label(L"已保存到截图目录", L"Saved to screenshot folder")
                : prefs_.label(L"无法保存图片。", L"Couldn't save the image.");
            update();
            return;
        }
        if (job == Job::SaveAs) {
            std::filesystem::path saved;
            status_message_ = save_dialog(window_, *current, prefs_.folder, prefs_.format, prefs_.chinese(), prefs_.image_template, save_dpi(), &saved)
                ? prefs_.label(L"已另存图片", L"Image saved")
                : L"";
            update();
            return;
        }
        if (job == Job::Pin) {
            RECT bounds{};
            GetWindowRect(window_, &bounds);
            status_message_ = (pin_ && pin_(std::move(current), handle_point(rect(bounds), Handle::None)))
                ? prefs_.label(L"已贴到桌面", L"Pinned to desktop")
                : prefs_.label(L"无法贴图。", L"Couldn't pin the image.");
            update();
            return;
        }
        if (job == Job::Ocr) {
            RECT bounds{};
            GetWindowRect(window_, &bounds);
            if (recognize_ && recognize_(std::move(current), handle_point(rect(bounds), Handle::None), ocr_alternate_)) {
                close();
                return;
            }
            status_message_ = prefs_.label(L"无法打开识字窗口。", L"Couldn't open the OCR window.");
            update();
            return;
        }
        if (job == Job::Stage) {
            RECT bounds{};
            GetWindowRect(window_, &bounds);
            status_message_ = (stage_ && stage_(std::move(current), handle_point(rect(bounds), Handle::None)))
                ? prefs_.label(L"已加入暂存架", L"Added to shelf")
                : prefs_.label(L"无法加入暂存架。", L"Couldn't add to shelf.");
            update();
            return;
        }
    }
    ++request_id_;
    pending_ = job;
    status_message_ = job == Job::Copy ? prefs_.label(L"正在复制原图…", L"Copying original…")
                    : (job == Job::Save || job == Job::SaveAs) ? prefs_.label(L"正在保存图片…", L"Saving image…")
                    : job == Job::Stage ? prefs_.label(L"正在加入暂存架…", L"Adding to shelf…")
                    : prefs_.label(L"正在读取截图…", L"Loading capture…");
    if (worker_.joinable()) worker_.request_stop();
    else start_pending();
    update();
}

void HistoryPreview::start_pending() {
    if (closing_ || pending_ == Job::Idle) return;
    running_ = std::exchange(pending_, Job::Idle);
    running_id_ = request_id_;
    try {
        worker_ = std::jthread([this, window = window_, entry = entries_[index_], job = running_](std::stop_token stop) {
            const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            if (SUCCEEDED(com)) {
                try {
                    if (!stop.stop_requested()) {
                        auto image = history_.snapshot(entry, job == Job::Preview ? preview_limit : Point{});
                        if (!stop.stop_requested()) decoded_ = std::move(image);
                    }
                } catch (...) {}
                CoUninitialize();
            }
            PostMessageW(window, preview_ready, 0, 0);
        });
    } catch (...) {
        running_ = Job::Idle;
        status_message_ = prefs_.label(L"无法读取截图。", L"Couldn't load the capture.");
    }
}

void HistoryPreview::settle() {
    if (!worker_.joinable()) return;
    worker_.join();
    const auto job = std::exchange(running_, Job::Idle);
    auto image = std::exchange(decoded_, {});
    if (closing_) {
        PostMessageW(host_, history_preview_closed, 0, reinterpret_cast<LPARAM>(window_));
        return;
    }
    if (running_id_ == request_id_) {
        if (!image) status_message_ = prefs_.label(L"无法读取截图。", L"Couldn't load the capture.");
        else if (job == Job::Copy) {
            const bool ok = clipboard_.copy(host_, std::move(image));
            status_message_ = ok ? prefs_.label(L"已复制原图", L"Original image copied")
                                 : prefs_.label(L"无法写入剪贴板。", L"Couldn't write to the clipboard.");
            if (ok && std::exchange(copy_and_close_, false)) { close(); return; }
            copy_and_close_ = false;
        } else if (job == Job::Save) {
            std::filesystem::path saved;
            status_message_ = quick_save_image(*image, prefs_.format, prefs_.folder, prefs_.image_template, save_dpi(), &saved)
                ? prefs_.label(L"已保存到截图目录", L"Saved to screenshot folder")
                : prefs_.label(L"无法保存图片。", L"Couldn't save the image.");
        } else if (job == Job::SaveAs) {
            std::filesystem::path saved;
            status_message_ = save_dialog(window_, *image, prefs_.folder, prefs_.format, prefs_.chinese(), prefs_.image_template, save_dpi(), &saved)
                ? prefs_.label(L"已另存图片", L"Image saved")
                : L"";
        } else if (job == Job::Pin) {
            RECT bounds{};
            GetWindowRect(window_, &bounds);
            status_message_ = (pin_ && pin_(std::move(image), handle_point(rect(bounds), Handle::None)))
                ? prefs_.label(L"已贴到桌面", L"Pinned to desktop")
                : prefs_.label(L"无法贴图。", L"Couldn't pin the image.");
        } else if (job == Job::Edit) {
            if (!enter_inline_edit(std::move(image), edited_canvas_)) {
                status_message_ = prefs_.label(L"无法打开标注编辑。", L"Couldn't open annotation editor.");
            }
            return;
        } else if (job == Job::Ocr) {
            RECT bounds{};
            GetWindowRect(window_, &bounds);
            if (recognize_ && recognize_(std::move(image), handle_point(rect(bounds), Handle::None), ocr_alternate_)) {
                close();
                return;
            }
            status_message_ = prefs_.label(L"无法打开识字窗口。", L"Couldn't open the OCR window.");
        } else if (job == Job::Stage) {
            RECT bounds{};
            GetWindowRect(window_, &bounds);
            status_message_ = (stage_ && stage_(std::move(image), handle_point(rect(bounds), Handle::None)))
                ? prefs_.label(L"已加入暂存架", L"Added to shelf")
                : prefs_.label(L"无法加入暂存架。", L"Couldn't add to shelf.");
        } else {
            preview_ = std::move(image);
            status_message_ = L"";
            apply_long_image_fit();
            start_text_scan(false);
        }
    }
    start_pending();
    update();
}

void HistoryPreview::update_preview_from_edited(std::shared_ptr<const Image> full) {
    if (!full || full->empty()) return;
    const bool same_size = preview_ && edited_image_ &&
        edited_image_->width() == full->width() && edited_image_->height() == full->height();
    edited_image_ = full;
    if (index_ < entries_.size()) thumb_bitmaps_.erase(entries_[index_].name);
    if (full->width() > preview_limit.x || full->height() > preview_limit.y) {
        const auto fit = aspect_fit_rect({0, 0, preview_limit.x, preview_limit.y}, {full->width(), full->height()});
        preview_ = std::make_shared<const Image>(scale_recording_frame(*full, {fit.width(), fit.height()}));
    } else {
        preview_ = full;
    }
    surface_.bitmap.Reset();
    clear_text();
    if (!same_size) reset_zoom();
    const auto title = std::wstring(prefs_.label(L"最近截图", L"Recent captures")) + L"  ·  " + std::to_wstring(index_ + 1) + L" / " +
        std::to_wstring(entries_.size()) + L"  ·  " + std::to_wstring(full->width()) + L" × " + std::to_wstring(full->height());
    SetWindowTextW(window_, title.c_str());
    start_text_scan(false);
}

bool HistoryPreview::enter_inline_edit(std::shared_ptr<const Image> base, std::optional<AnnotationCanvas> existing) {
    if (closing_ || !window_ || annotator_ || !base || base->empty()) return false;
    clear_text();
    editor_prefs_ = std::make_unique<Preferences>(prefs_);
    AnnotationCanvas canvas = existing && existing->base && !existing->base->empty()
        ? std::move(*existing)
        : AnnotationCanvas{base, base->bounds(), {}, 0, {}, false};
    const auto region = canvas.region;
    const bool transformed = canvas.transformed;
    auto editor = std::make_unique<Overlay>(window_, *editor_prefs_, std::move(canvas));
    if (!editor->open(region, {window_, false, transformed})) {
        editor_prefs_.reset();
        return false;
    }
    annotator_ = std::move(editor);
    for (const auto btn : buttons_) ShowWindow(btn, SW_HIDE);
    ShowWindow(status_, SW_HIDE);
    return true;
}

void HistoryPreview::settle_inline_edit() {
    if (!annotator_) return;
    auto edit = annotator_->take_edit();
    annotator_.reset();
    editor_prefs_.reset();
    if (closing_) return;

    const auto restore_ui = [&] {
        layout();
        update();
        SetFocus(window_);
    };

    if (!edit) {
        restore_ui();
        return;
    }

    auto& canvas = edit->canvas;
    const FinishStyle style{canvas.radius, canvas.watermark};
    auto rendered = render_export(graphics_, *canvas.base, canvas.region, canvas.document, style);
    if (rendered.empty()) {
        status_message_ = prefs_.label(L"无法生成编辑结果。", L"Couldn't render edited image.");
        restore_ui();
        return;
    }

    if (edit->action == Output::Rotate || edit->action == Output::Flip) {
        if (edit->action == Output::Rotate) rendered = rendered.rotated_right();
        else rendered.flip_horizontal();
        if (!rendered.empty()) {
            auto next_base = std::make_shared<const Image>(std::move(rendered));
            AnnotationCanvas next_canvas{next_base, next_base->bounds(), {}, 0, {}, true};
            if (enter_inline_edit(next_base, std::move(next_canvas))) return;
        }
        restore_ui();
        return;
    }

    auto result_ptr = std::make_shared<const Image>(std::move(rendered));

    // Separate Copy from Apply (matching MSnip unified preview/editor): copying does not force commit.
    if (edit->action == Output::Copy) {
        const bool ok = clipboard_.copy(host_, std::move(result_ptr));
        status_message_ = ok ? prefs_.label(L"已复制编辑后图片", L"Edited image copied")
                             : prefs_.label(L"无法写入剪贴板。", L"Couldn't write to the clipboard.");
        if (ok && GetKeyState(VK_SHIFT) < 0) {
            close();
            return;
        }
        restore_ui();
        return;
    }

    // Apply edits in place inside the preview window (preserving viewport when size matches).
    edited_canvas_ = std::move(canvas);
    update_preview_from_edited(result_ptr);
    if (index_ < entries_.size()) session_edits_[entries_[index_].name] = SessionEdit{edited_image_, edited_canvas_};

    if (edit->action == Output::Pin) {
        RECT bounds{};
        GetWindowRect(window_, &bounds);
        status_message_ = (pin_ && pin_(std::move(result_ptr), handle_point(rect(bounds), Handle::None)))
            ? prefs_.label(L"已应用并贴到桌面", L"Applied and pinned to desktop")
            : prefs_.label(L"无法贴图。", L"Couldn't pin the image.");
    } else if (edit->action == Output::Save) {
        std::filesystem::path saved;
        status_message_ = quick_save_image(*result_ptr, prefs_.format, prefs_.folder, prefs_.image_template, save_dpi(), &saved)
            ? prefs_.label(L"已应用并保存到截图目录", L"Applied and saved to screenshot folder")
            : prefs_.label(L"无法保存图片。", L"Couldn't save the image.");
    } else if (edit->action == Output::SaveAs) {
        std::filesystem::path saved;
        status_message_ = save_dialog(window_, *result_ptr, prefs_.folder, prefs_.format, prefs_.chinese(), prefs_.image_template, save_dpi(), &saved)
            ? prefs_.label(L"已另存图片", L"Image saved")
            : L"";
    } else {
        status_message_ = prefs_.label(L"已应用标注修改（可继续复制或保存）", L"Edits applied (ready to copy or save)");
    }
    restore_ui();
}

void HistoryPreview::update() {
    SetWindowTextW(status_, status_message_ ? status_message_ : L"");
    EnableWindow(buttons_[Previous], entries_.size() > 1);
    EnableWindow(buttons_[Next], entries_.size() > 1);
    EnableWindow(buttons_[Zoom], preview_ != nullptr);
    EnableWindow(buttons_[Pin], preview_ && static_cast<bool>(pin_));
    EnableWindow(buttons_[Edit], preview_ != nullptr);
    EnableWindow(buttons_[Save], preview_ && running_ != Job::Save && running_ != Job::SaveAs);
    EnableWindow(buttons_[Copy], preview_ && running_ != Job::Copy);
    EnableWindow(buttons_[Ocr], preview_ && running_ != Job::Ocr && static_cast<bool>(recognize_));
    InvalidateRect(window_, nullptr, FALSE);
}

void HistoryPreview::close() {
    if (closing_) return;
    closing_ = true;
    session_edits_.clear();
    annotator_.reset();
    editor_prefs_.reset();
    edited_canvas_.reset();
    edited_image_.reset();
    ShowWindow(window_, SW_HIDE);
    clear_text();
    clear_filmstrip_cache();
    preview_.reset();
    surface_.reset();
    round_stroke_.Reset();
    button_target_.Reset();
    if (worker_.joinable()) worker_.request_stop();
    else PostMessageW(host_, history_preview_closed, 0, reinterpret_cast<LPARAM>(window_));
}

bool HistoryPreview::route(MSG& message) {
    if (closing_ || !window_ || (message.hwnd != window_ && !IsChild(window_, message.hwnd))) return false;
    if (annotator_) return annotator_->route(message);
    if ((message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN) && (message.wParam == 'T' || message.wParam == 'O')) {
        if (GetKeyState(VK_CONTROL) >= 0) { request(Job::Ocr); return true; }
    }
    if (message.message == WM_KEYDOWN) {
        const bool control = GetKeyState(VK_CONTROL) < 0;
        const bool shift = GetKeyState(VK_SHIFT) < 0;
        switch (message.wParam) {
        case VK_ESCAPE:
            if (text_.clear()) text_changed(true);
            else if (manual_zoom_) { reset_zoom(); InvalidateRect(window_, nullptr, FALSE); }
            else close();
            return true;
        case VK_SPACE: if (message.hwnd == window_) { close(); return true; } break;
        case VK_LEFT: case VK_RIGHT: {
            if (const auto caret = text_.caret(); caret && (shift || control)) {
                const auto next = message.wParam == VK_LEFT ? *caret - (*caret > 0) : std::min(*caret + 1, text_.size() - 1);
                if (shift) text_.extend(next);
                else text_.select(next, next);
                text_changed(true);
            } else step(message.wParam == VK_LEFT ? -1 : 1);
            return true;
        }
        case 'P': if (!control && pin_) { request(Job::Pin); return true; } break;
        case 'E': if (!control && preview_) { request(Job::Edit); return true; } break;
        case 'R': if (!control && preview_) { transform_preview(shift ? 3 : 1, false); return true; } break;
        case 'H': if (!control && preview_) { transform_preview(0, true); return true; } break;
        case 'B':
            if (!control && preview_) {
                checkerboard_override_ = !checkerboard_override_.value_or(has_transparency(*preview_));
                InvalidateRect(window_, nullptr, FALSE);
                return true;
            }
            break;
        case 'S': if (control) { request(shift ? Job::SaveAs : Job::Save); return true; } break;
        case VK_OEM_PLUS: case VK_ADD:
            if (control) { set_zoom((manual_zoom_ ? zoom_ : fit_scale()) * 1.25f); return true; }
            break;
        case VK_OEM_MINUS: case VK_SUBTRACT:
            if (control) { set_zoom((manual_zoom_ ? zoom_ : fit_scale()) * 0.8f); return true; }
            break;
        case '0': case VK_NUMPAD0:
            if (control) { reset_zoom(); InvalidateRect(window_, nullptr, FALSE); return true; }
            break;
        case '1': case VK_NUMPAD1:
            if (control) { set_zoom(1.0f); return true; }
            break;
        case 'A': if (control && preview_) { start_text_scan(true); return true; } break;
        case 'C':
            if (control) {
                const auto selected = text_.text();
                if (selected.empty()) {
                    copy_and_close_ = shift;
                    request(Job::Copy);
                } else {
                    status_message_ = copy_text(window_, selected) ? prefs_.label(L"已复制所选文字", L"Selected text copied")
                        : prefs_.label(L"无法写入剪贴板。", L"Couldn't write to the clipboard.");
                    update();
                }
                return true;
            }
            break;
        }
    }
    return IsDialogMessageW(window_, &message) != FALSE;
}

Rect HistoryPreview::placement() const {
    if (!preview_ || viewport_.empty()) return {};
    if (!manual_zoom_) return aspect_fit_rect(viewport_, {preview_->width(), preview_->height()});
    const int w = std::max(1, static_cast<int>(std::lround(preview_->width() * zoom_)));
    const int h = std::max(1, static_cast<int>(std::lround(preview_->height() * zoom_)));
    const int cx = viewport_.left + viewport_.width() / 2 + pan_.x;
    const int cy = viewport_.top + viewport_.height() / 2 + pan_.y;
    return {cx - w / 2, cy - h / 2, cx - w / 2 + w, cy - h / 2 + h};
}

std::optional<size_t> HistoryPreview::text_hit(Point point, bool nearest) const {
    if (!preview_ || !text_.size() || text_language_ != prefs_.ocr_language) return {};
    const auto area = placement();
    if (area.empty() || (!nearest && !area.contains(point))) return {};
    return text_.hit(image_text_pixel(point, area, {preview_->width(), preview_->height()}), nearest);
}

void HistoryPreview::start_text_scan(bool select_all) {
    if (!preview_) return;
    if (text_language_ != prefs_.ocr_language) {
        clear_text();
        text_changed(false);
    }
    text_language_ = prefs_.ocr_language;
    if (select_all && text_.size()) {
        focus_text();
        text_.select(0, text_.size() - 1);
        text_changed(true);
        return;
    }
    if (!text_scan_ && (select_all || !text_attempted_))
        text_scan_ = ImageTextScan::start(window_, text_ready, preview_, text_language_);
    if (select_all && text_scan_) {
        focus_text();
        text_select_all_ = true;
        status_message_ = prefs_.label(L"正在离线识字…", L"Recognizing text offline…");
        update();
    }
}

void HistoryPreview::finish_text_scan(WPARAM ticket) {
    if (!text_scan_ || !text_scan_->take(ticket, text_)) return;
    text_scan_.reset();
    text_attempted_ = true;
    if (std::exchange(text_select_all_, false)) {
        if (text_.size()) {
            status_message_ = L"";
            text_.select(0, text_.size() - 1);
            text_changed(true);
        } else status_message_ = prefs_.label(L"未找到可选择的文字。", L"No selectable text found.");
        update();
    }
    const auto pointer = screen_cursor();
    if (WindowFromPoint({pointer.x, pointer.y}) == window_)
        SendMessageW(window_, WM_SETCURSOR, reinterpret_cast<WPARAM>(window_), HTCLIENT);
}

void HistoryPreview::clear_text() {
    if (text_scan_) text_scan_->cancel();
    text_scan_.reset();
    text_ = {};
    text_attempted_ = text_select_all_ = text_dragging_ = false;
    if (window_ && GetCapture() == window_) ReleaseCapture();
    text_accessibility_.clear(window_);
}

void HistoryPreview::focus_text() {
    text_accessibility_.attach(window_, prefs_.label(L"截图预览文字", L"Text in capture preview"),
        prefs_.label(L"Ctrl+A 全选，Ctrl 加左右方向键选词。Shift 加左右方向键扩选，Ctrl+C 复制。",
                     L"Ctrl+A selects all. Ctrl with Left or Right selects a word. Shift with Left or Right extends selection. Ctrl+C copies text."));
    if (GetForegroundWindow() == window_) SetFocus(window_);
}

void HistoryPreview::text_changed(bool announce) {
    const auto region = native(viewport_);
    InvalidateRect(window_, &region, FALSE);
    if (announce) text_accessibility_.announce(window_, text_.text());
}

LRESULT CALLBACK HistoryPreview::button_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref) {
    auto* self = reinterpret_cast<HistoryPreview*>(ref);
    switch (msg) {
    case WM_MOUSEMOVE:
        if (self->hovered_button_ != hwnd) {
            TRACKMOUSEEVENT ev{sizeof(ev), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&ev);
            const auto prev = std::exchange(self->hovered_button_, hwnd);
            if (prev) InvalidateRect(prev, nullptr, FALSE);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        break;
    case WM_MOUSELEAVE:
        if (self->hovered_button_ == hwnd) {
            self->hovered_button_ = nullptr;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        break;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && IsWindowEnabled(hwnd)) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        break;
    case WM_NCDESTROY:
        RemoveWindowSubclass(hwnd, button_proc, id);
        break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

LRESULT CALLBACK HistoryPreview::dispatch(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) {
        auto* self = static_cast<HistoryPreview*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->window_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<HistoryPreview*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, message, wp, lp);
    if (message == WM_NCDESTROY) {
        self->clear_text();
        self->window_ = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return DefWindowProcW(hwnd, message, wp, lp);
    }
    try { return self->message(message, wp, lp); }
    catch (...) { self->close(); return message == WM_NCCREATE ? FALSE : 0; }
}

LRESULT HistoryPreview::message(UINT message, WPARAM wp, LPARAM lp) {
    switch (message) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint(); return 0;
    case WM_DRAWITEM:
        if (lp) {
            try { draw_button(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp)); }
            catch (...) { button_target_.Reset(); }
            return TRUE;
        }
        break;
    case WM_SIZE: layout(); return 0;
    case WM_SETCURSOR:
        if (reinterpret_cast<HWND>(wp) == window_ && LOWORD(lp) == HTCLIENT) {
            if (panning_) { SetCursor(LoadCursorW(nullptr, IDC_SIZEALL)); return TRUE; }
            const auto pt = client_cursor(window_);
            if (filmstrip_hit(pt)) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
            if (text_dragging_ || text_hit(pt)) {
                SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
                return TRUE;
            }
        }
        break;
    case WM_MOUSEWHEEL: {
        const short delta = GET_WHEEL_DELTA_WPARAM(wp);
        if ((wp & MK_CONTROL) || manual_zoom_) {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(window_, &pt);
            const float current = manual_zoom_ ? zoom_ : fit_scale();
            const float factor = delta > 0 ? 1.18f : (1.0f / 1.18f);
            set_zoom(current * factor, point(pt));
            return 0;
        }
        break;
    }
    case WM_LBUTTONDBLCLK: {
        const Point pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (viewport_.contains(pt)) { toggle_actual_size(); return 0; }
        break;
    }
    case WM_CONTEXTMENU: {
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (pt.x == -1 && pt.y == -1) {
            pt = {viewport_.left + viewport_.width() / 2, viewport_.top + viewport_.height() / 2};
            ClientToScreen(window_, &pt);
        }
        show_context_menu(pt);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        const Point pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (const auto slot = filmstrip_hit(pt)) {
            if (*slot != index_) select(*slot);
            return 0;
        }
        if ((wp & MK_CONTROL) && placement().contains(pt)) {
            begin_png_drag();
            return 0;
        }
        if (const auto word = text_hit(pt)) {
            if ((wp & MK_SHIFT) && text_.caret()) text_.extend(*word);
            else text_.select(*word, *word);
            focus_text();
            text_dragging_ = true;
            SetCapture(window_);
            text_changed(true);
        } else {
            if (text_.clear()) text_changed(true);
            if (manual_zoom_ && viewport_.contains(pt)) {
                panning_ = true;
                pan_anchor_ = pt;
                pan_start_ = pan_;
                SetCapture(window_);
            }
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        const Point pointer{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (panning_) {
            pan_ = {pan_start_.x + pointer.x - pan_anchor_.x, pan_start_.y + pointer.y - pan_anchor_.y};
            InvalidateRect(window_, nullptr, FALSE);
        } else if (text_dragging_) {
            if (const auto word = text_hit(pointer, true); word && text_.extend(*word)) text_changed(false);
        } else {
            const auto hit = filmstrip_hit(pointer);
            if (hit != hovered_thumb_) {
                hovered_thumb_ = hit;
                if (hit && !tracking_hover_) {
                    TRACKMOUSEEVENT ev{sizeof(ev), TME_LEAVE, window_, 0};
                    tracking_hover_ = TrackMouseEvent(&ev) != FALSE;
                }
                InvalidateRect(window_, nullptr, FALSE);
            }
            if (placement().contains(pointer)) start_text_scan(false);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        tracking_hover_ = false;
        if (hovered_thumb_) {
            hovered_thumb_.reset();
            InvalidateRect(window_, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONUP:
        if (panning_) {
            panning_ = false;
            if (GetCapture() == window_) ReleaseCapture();
        } else if (text_dragging_) {
            if (const auto word = text_hit({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}, true)) text_.extend(*word);
            text_dragging_ = false;
            if (GetCapture() == window_) ReleaseCapture();
            text_changed(true);
        }
        return 0;
    case WM_CAPTURECHANGED: case WM_CANCELMODE: text_dragging_ = false; panning_ = false; return 0;
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wp);
        const auto area = rect(*reinterpret_cast<const RECT*>(lp));
        SetWindowPos(window_, nullptr, area.left, area.top, area.width(), area.height(), SWP_NOZORDER | SWP_NOACTIVATE);
        if (status_) { fonts(); layout(); }
        return 0;
    }
    case WM_THEMECHANGED:
    case WM_SYSCOLORCHANGE:
    case WM_SETTINGCHANGE:
        refresh_appearance();
        break;
    case WM_GETMINMAXINFO: {
        auto& limits = *reinterpret_cast<MINMAXINFO*>(lp);
        const auto area = work_area(screen_cursor());
        limits.ptMinTrackSize = {std::min(dip(420, dpi_), area.width()), std::min(dip(260, dpi_), area.height())};
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        const auto dc = reinterpret_cast<HDC>(wp);
        const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
        const COLORREF bg = to_colorref(theme.canvas_bg);
        SetBkColor(dc, bg);
        SetTextColor(dc, to_colorref(theme.ink_secondary));
        SetDCBrushColor(dc, bg);
        return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
    }
    case WM_COMMAND:
        if (HIWORD(wp) == BN_CLICKED && lp) {
            switch (LOWORD(wp) - button_base) {
            case Previous: step(-1); break;
            case Next: step(1); break;
            case Zoom: toggle_actual_size(); break;
            case Pin: request(Job::Pin); break;
            case Edit: request(Job::Edit); break;
            case Save: request(GetKeyState(VK_SHIFT) < 0 ? Job::SaveAs : Job::Save); break;
            case Copy: request(Job::Copy); break;
            case Ocr: request(Job::Ocr); break;
            case Topmost: toggle_topmost(); break;
            case Close: close(); break;
            }
        }
        return 0;
    case WM_CLOSE: close(); return 0;
    case overlay_done:
        if (annotator_ && annotator_->window() == reinterpret_cast<HWND>(lp)) settle_inline_edit();
        return 0;
    case preview_ready: settle(); return 0;
    case text_ready: finish_text_scan(wp); return 0;
    }
    return DefWindowProcW(window_, message, wp, lp);
}

} // namespace wsnip::win
