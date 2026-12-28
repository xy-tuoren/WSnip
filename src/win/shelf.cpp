#include "win/shelf.hpp"
#include "win/messages.hpp"

#include "win/screen.hpp"
#include "win/selection_view.hpp"
#include <shobjidl.h>
#include "win/shelf_edge.hpp"
#include "win/text_note.hpp"
#include "win/ui_theme.hpp"

#include <cmath>
#include <fstream>
#include <shellapi.h>
#include <tuple>
#include <utility>
#include <windowsx.h>

namespace wsnip::win {
namespace {
constexpr auto shelf_class = L"WSnip.Shelf";
constexpr int shelf_height = 158;
constexpr size_t visible_slots = 32;

std::wstring png_dimensions_label(const std::wstring& path, bool chinese) {
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    unsigned char hdr[24]{};
    if (in.read(reinterpret_cast<char*>(hdr), sizeof(hdr)) &&
        hdr[0] == 0x89 && hdr[1] == 'P' && hdr[2] == 'N' && hdr[3] == 'G') {
        const uint32_t w = (uint32_t(hdr[16]) << 24) | (uint32_t(hdr[17]) << 16) | (uint32_t(hdr[18]) << 8) | hdr[19];
        const uint32_t h = (uint32_t(hdr[20]) << 24) | (uint32_t(hdr[21]) << 16) | (uint32_t(hdr[22]) << 8) | hdr[23];
        if (w > 0 && h > 0 && w <= 65535 && h <= 65535) {
            return std::to_wstring(w) + L" × " + std::to_wstring(h);
        }
    }
    return chinese ? L"暂存截图" : L"Staged";
}

Image render_shelf_text_card(const Graphics& graphics, std::wstring_view raw, Point size, int dpi,
                             const UiTheme& theme, bool chinese) {
    if (size.x <= 0 || size.y <= 0 || !graphics.d2d || !graphics.type) return {};
    const auto wic = imaging_factory();
    if (!wic) return {};
    const auto start = raw.find_first_not_of(L" \t\r\n");
    if (start == std::wstring_view::npos) return {};
    std::wstring snippet;
    snippet.reserve(std::min<size_t>(256, raw.size() - start));
    for (size_t i = start; i < raw.size() && snippet.size() < 256; ++i) {
        if (raw[i] == L'\r') {
            snippet.push_back(L'\n');
            if (i + 1 < raw.size() && raw[i + 1] == L'\n') ++i;
        } else {
            snippet.push_back(raw[i]);
        }
    }
    ComPtr<IWICBitmap> surface;
    if (FAILED(wic->CreateBitmap(size.x, size.y, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &surface))) return {};
    ComPtr<ID2D1RenderTarget> target;
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    if (FAILED(graphics.d2d->CreateWicBitmapRenderTarget(surface.Get(), props, &target))) return {};

    const float scale = dpi / 96.0f;
    const D2D1_COLOR_F card_bg = theme.contrast ? theme.card_bg
        : (theme.dark ? color(0xff1e222bu) : color(0xfffdfaf2u));
    const D2D1_COLOR_F header_ink = theme.contrast ? theme.accent
        : (theme.dark ? color(0xffe8c27au) : color(0xff986315u));
    const D2D1_COLOR_F divider_ink = theme.contrast ? theme.border_strong
        : (theme.dark ? color(0x40e8c27au) : color(0x46be9148u));
    const D2D1_COLOR_F body_ink = theme.contrast ? theme.ink_primary
        : (theme.dark ? color(0xfff2efe6u) : color(0xff2e2b26u));

    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    target->BeginDraw();
    target->Clear(card_bg);
    Painter pen(*target.Get(), graphics);

    const float pad_x = 5.5f * scale;
    const float header_h = 12.5f * scale;
    // Tiny warm-amber document glyph + "文本" / "Text" badge
    pen.round_border({static_cast<int>(std::lround(pad_x)), static_cast<int>(std::lround(2.5f * scale)),
                      static_cast<int>(std::lround(pad_x + 6.5f * scale)), static_cast<int>(std::lround(10.0f * scale))},
                     1.0f * scale, header_ink, std::max(1.0f, 1.0f * scale));
    pen.text({static_cast<int>(std::lround(pad_x + 9.0f * scale)), static_cast<int>(std::lround(1.0f * scale))},
             chinese ? L"文本" : L"Text", 8.0f * scale, header_ink, true);
    pen.line({static_cast<int>(std::lround(pad_x)), static_cast<int>(std::lround(header_h))},
             {size.x - static_cast<int>(std::lround(pad_x)), static_cast<int>(std::lround(header_h))},
             divider_ink, std::max(1.0f, 0.8f * scale));

    const float body_top = header_h + 1.5f * scale;
    const float body_w = std::max(8.0f, static_cast<float>(size.x) - pad_x * 2.0f);
    const float body_h = std::max(8.0f, static_cast<float>(size.y) - body_top - 2.0f * scale);
    const bool single_line = snippet.find(L'\n') == std::wstring::npos && snippet.size() <= 16;

    ComPtr<IDWriteTextFormat> fmt;
    const float font_px = (single_line ? 11.5f : 7.8f) * scale;
    if (SUCCEEDED(graphics.type->CreateTextFormat(L"Segoe UI", nullptr,
            single_line ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, font_px, L"", &fmt)) && fmt) {
        fmt->SetWordWrapping(single_line ? DWRITE_WORD_WRAPPING_NO_WRAP : DWRITE_WORD_WRAPPING_WRAP);
        if (single_line) {
            fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        } else {
            const float lh = body_h / 5.0f;
            fmt->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, lh, lh * 0.78f);
        }
        DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        ComPtr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(graphics.type->CreateEllipsisTrimmingSign(fmt.Get(), &ellipsis)))
            fmt->SetTrimming(&trimming, ellipsis.Get());
        if (auto* ink = pen.brush(body_ink)) {
            const D2D1_RECT_F box_r = D2D1::RectF(pad_x, body_top, pad_x + body_w, body_top + body_h);
            target->DrawText(snippet.c_str(), static_cast<UINT32>(snippet.size()), fmt.Get(), box_r, ink, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    }
    if (FAILED(target->EndDraw())) return {};
    Image card(size.x, size.y);
    if (FAILED(surface->CopyPixels(nullptr, static_cast<UINT>(size.x * 4), static_cast<UINT>(card.pixels().size_bytes()),
                                   reinterpret_cast<BYTE*>(card.pixels().data())))) return {};
    return card;
}

uint64_t item_time(const CaptureEntry& item) {
    return (static_cast<uint64_t>(item.time.dwHighDateTime) << 32) | item.time.dwLowDateTime;
}

bool image_path(const ShelfAttachment& item) {
    if (item.kind == AttachmentKind::Text) return false;
    auto extension = std::filesystem::path(item.value).extension().native();
    for (auto& ch : extension) if (ch >= L'A' && ch <= L'Z') ch += L'a' - L'A';
    constexpr std::array formats{L".png", L".jpg", L".jpeg", L".bmp", L".gif", L".tiff", L".tif", L".webp", L".heic", L".avif"};
    return std::ranges::any_of(formats, [&](auto format) { return extension == format; });
}

std::wstring compact_shelf_caption(std::wstring_view text, size_t max_cols = 14) {
    size_t cols = 0;
    size_t cut = 0;
    bool truncated = false;
    for (size_t i = 0; i < text.size(); ) {
        const bool surrogate = text[i] >= 0xd800 && text[i] <= 0xdbff && i + 1 < text.size();
        const size_t step = surrogate ? 2 : 1;
        const size_t w = (surrogate || text[i] > 0x7f) ? 2 : 1;
        if (cols + w > max_cols) {
            truncated = true;
            break;
        }
        cols += w;
        i += step;
        if (cols <= max_cols - 2) cut = i;
    }
    if (!truncated) return std::wstring(text);
    return std::wstring(text.substr(0, cut)) + L"…";
}

std::wstring card_title(const ShelfAttachment& item, bool chinese) {
    if (item.kind == AttachmentKind::Capture) {
        return png_dimensions_label(item.value, chinese);
    }
    if (item.kind != AttachmentKind::Text) {
        auto name = std::filesystem::path(item.value).filename().native();
        if (item.kind == AttachmentKind::Recording && name.size() == 64) name.erase(21, 39);
        return compact_shelf_caption(name.empty() ? item.value : name, 15);
    }
    const std::wstring_view text = item.value;
    const auto start = text.find_first_not_of(L" \t\r\n");
    if (start == std::wstring_view::npos) return {};
    const auto count = text.find_first_of(L"\r\n", start) - start;
    auto length = std::min<size_t>(60, count);
    if (length && start + length < text.size() && text[start + length - 1] >= 0xd800 && text[start + length - 1] <= 0xdbff) --length;
    return compact_shelf_caption(text.substr(start, length), 14);
}
} // namespace

Shelf::Shelf(HWND host, CaptureHistory& history, CaptureClipboard& clipboard, const Preferences& prefs,
             Pin pin, OpenCollage collage, Recognize recognize, PreviewCapture preview)
    : host_(host), history_(history), clipboard_(clipboard), prefs_(prefs), attachments_(shelf_items_path(history.directory())),
      pin_(std::move(pin)), collage_(std::move(collage)), recognize_(std::move(recognize)), preview_(std::move(preview)) {}

Shelf::~Shelf() {
    closing_ = true;
    if (window_) DestroyWindow(window_);
    round_stroke_.Reset();
    button_target_.Reset();
    if (images_) ImageList_Destroy(images_);
    if (font_) DeleteObject(font_);
    if (status_font_) DeleteObject(status_font_);
    if (panel_) DeleteObject(panel_);
}

int Shelf::units(int size) const { return dip(size, dpi_); }

bool Shelf::open(bool activate, bool persistent) {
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
    const int width = std::min(units(shelf_width_dip), work.width());
    const int height = std::min(units(shelf_height), work.height());
    const auto title = prefs_.label(L"WSnip 暂存架", L"WSnip Capture shelf");
    graphics_.open();
    window_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_CONTROLPARENT, shelf_class, title, WS_POPUP | WS_CLIPCHILDREN,
                              work.left + (work.width() - width) / 2, work.top, width, height, host_, nullptr, cls.hInstance, this);
    if (!window_ || !controls()) return false;
    set_persistent(persistent);
    appearance();
    fonts();
    layout();
    attachments_.load();
    refresh();
    ShowWindow(window_, activate ? SW_SHOW : SW_SHOWNOACTIVATE);
    if (activate) {
        SetForegroundWindow(window_);
        SetFocus(list_);
    }
    return true;
}

void Shelf::set_persistent(bool persistent) {
    persistent_ = persistent;
    if (window_) {
        if (persistent_) set_excluded_from_capture(window_);
        else SetWindowDisplayAffinity(window_, WDA_NONE);
    }
    const auto button = buttons_[StayOpen - Add];
    EnableWindow(button, !persistent);
    InvalidateRect(button, nullptr, FALSE);
}

void Shelf::history_changed() {
    if (closing_) return;
    if (interacting_) history_changed_ = true;
    else refresh();
}

bool Shelf::controls() {
    list_ = CreateWindowExW(0, WC_LISTVIEWW, prefs_.label(L"暂存项目", L"Shelf items"),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_ICON | LVS_AUTOARRANGE | LVS_ALIGNLEFT |
        LVS_SHOWSELALWAYS | LVS_SHAREIMAGELISTS,
        0, 0, 0, 0, window_, nullptr, GetModuleHandleW(nullptr), nullptr);
    status_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_NOPREFIX | SS_CENTERIMAGE | SS_ENDELLIPSIS,
                             0, 0, 0, 0, window_, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!list_ || !status_) return false;
    DragAcceptFiles(window_, TRUE);
    if (SetWindowSubclass(list_, drop_target, 1, reinterpret_cast<DWORD_PTR>(this))) DragAcceptFiles(list_, TRUE);
    ListView_SetExtendedListViewStyle(list_, LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
    for (const auto& [id, zh, en] : {std::tuple{Add, L"加入剪贴板", L"Add clipboard"},
            {Copy, L"复制", L"Copy"}, {PinImage, L"贴到桌面", L"Pin"}, {Collage, L"拼图…", L"Collage…"},
            {StayOpen, L"保持打开", L"Keep open"},
            {Close, L"关闭", L"Close"}}) {
        buttons_[id - Add] = CreateWindowExW(0, L"BUTTON", prefs_.label(zh, en), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 0, 0, window_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
        if (!buttons_[id - Add] || !SetWindowSubclass(buttons_[id - Add], button_proc, 1, reinterpret_cast<DWORD_PTR>(this))) return false;
    }
    return true;
}

void Shelf::layout() {
    if (!list_) return;
    RECT client{};
    GetClientRect(window_, &client);
    const int edge = units(8), top = units(10), height = units(24);
    const auto place = [](HWND window, Rect bounds) {
        SetWindowPos(window, nullptr, bounds.left, bounds.top, std::max(1, bounds.width()), std::max(1, bounds.height()),
                     SWP_NOZORDER | SWP_NOACTIVATE);
    };
    int left = edge;
    const std::array widths{112, 62, 76, 84, 92};
    for (size_t i = 0; i < widths.size(); ++i) {
        const auto next = left + units(widths[i]);
        place(buttons_[i], {left, top, next, top + height});
        left = next + units(4);
    }
    const int right = static_cast<int>(client.right) - edge;
    const int close_left = std::max(left, right - units(64));
    place(buttons_[Close - Add], {close_left, top, right, top + height});
    place(status_, {left + units(4), top, close_left - units(6), top + height});
    place(list_, {edge, top + height + units(8), right, static_cast<int>(client.bottom) - units(6)});
    ListView_SetIconSpacing(list_, units(112), units(94));
    InvalidateRect(window_, nullptr, FALSE);
}

void Shelf::fonts() {
    const auto next = CreateFontW(-units(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                                  CLEARTYPE_QUALITY, 0, L"Segoe UI");
    if (!next) return;
    const auto next_status = CreateFontW(-units(11), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                                         CLEARTYPE_QUALITY, 0, L"Segoe UI");
    const auto set = [](HWND hwnd, HFONT f) { SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE); };
    set(list_, next);
    set(status_, next_status ? next_status : next);
    for (const auto button : buttons_) set(button, next);
    if (font_) DeleteObject(font_);
    if (status_font_) DeleteObject(status_font_);
    font_ = next;
    status_font_ = next_status;
}

void Shelf::appearance() {
    palette_ = Palette::load(prefs_.appearance);
    apply_window_chrome(window_, prefs_.appearance, prefs_.surface_style, SurfaceRole::FloatingPanel);
    apply_dark_scrollbars(list_, prefs_.appearance, prefs_.surface_style);
    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    const COLORREF bg = to_colorref(theme.bar_bg);
    const auto next = CreateSolidBrush(bg);
    if (next) {
        if (panel_) DeleteObject(panel_);
        panel_ = next;
    }
    ListView_SetBkColor(list_, bg);
    ListView_SetTextBkColor(list_, bg);
    ListView_SetTextColor(list_, to_colorref(theme.ink_primary));
    if (std::ranges::any_of(entries_, [](const Item& it) {
            const auto* a = std::get_if<ShelfAttachment>(&it);
            return a && a->kind == AttachmentKind::Text;
        })) {
        refresh();
    }
    RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_ERASE);
}

void Shelf::paint_chrome() {
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(window_, &ps);
    struct End { HWND w; PAINTSTRUCT& p; ~End() { EndPaint(w, &p); } } end{window_, ps};
    RECT client{};
    GetClientRect(window_, &client);
    if (client.right <= client.left || client.bottom <= client.top) return;

    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    if (!graphics_.d2d) {
        if (panel_) FillRect(dc, &client, panel_);
        return;
    }
    if (!button_target_) {
        const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
        if (FAILED(graphics_.d2d->CreateDCRenderTarget(&props, &button_target_))) {
            if (panel_) FillRect(dc, &client, panel_);
            return;
        }
    }
    if (FAILED(button_target_->BindDC(dc, &client))) {
        if (panel_) FillRect(dc, &client, panel_);
        return;
    }
    const float scale = dpi_ / 96.0f;
    const int w = client.right - client.left;
    const int h = client.bottom - client.top;
    button_target_->BeginDraw();
    button_target_->Clear(theme.bar_bg);
    Painter pen(*button_target_.Get(), graphics_);

    // MSnip top-edge floating drawer grip capsule.
    const int grip_w = units(36);
    const int grip_h = std::max(3, units(3));
    const int grip_y = std::max(2, units(3));
    const Rect grip{(w - grip_w) / 2, grip_y, (w - grip_w) / 2 + grip_w, grip_y + grip_h};
    const auto grip_ink = theme.contrast ? theme.ink_muted
                        : (theme.dark ? color(0x45ffffff) : color(0x280f172a));
    pen.round(grip, grip_h * 0.5f, grip_ink);

    // Subtle header-to-cards hairline divider.
    const int edge = units(8);
    const int div_y = units(10) + units(24) + units(4);
    pen.line({edge, div_y}, {std::max(edge, w - edge), div_y}, theme.divider, std::max(1.0f, 1.0f * scale));

    // Crisp outer hairline around the floating drawer.
    pen.border({0, 0, w, h}, theme.contrast ? theme.border_strong : theme.border_hairline, std::max(1.0f, 1.0f * scale));
    if (FAILED(button_target_->EndDraw())) button_target_.Reset();
}

void Shelf::draw_button(const DRAWITEMSTRUCT& item) {
    if (!graphics_.d2d) return;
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
    const bool disabled = (item.itemState & ODS_DISABLED) != 0;
    const bool pressed = (item.itemState & ODS_SELECTED) != 0;
    const bool focused = (item.itemState & ODS_FOCUS) != 0;
    const bool hovered = !disabled && hovered_button_ == item.hwndItem;
    const bool toggled = item.CtlID == StayOpen && stay_open();
    const bool primary = !disabled && ((item.CtlID == Collage && selection_order_.size() >= 2) ||
                                       (item.CtlID == Copy && selection_order_.size() <= 1));

    wchar_t caption[48]{};
    GetWindowTextW(item.hwndItem, caption, static_cast<int>(std::size(caption)));

    button_target_->BeginDraw();
    button_target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    button_target_->Clear(theme.bar_bg);
    Painter pen(*button_target_.Get(), graphics_);
    const Rect pill = area.inflated(-1);
    const float radius = 6.0f * scale;

    if (primary) {
        paint_primary_cta(pen, pill, radius, theme, hovered, pressed, scale);
    } else if (toggled) {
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
             : toggled ? theme.accent
             : theme.ink_primary;
    if (disabled) ink.a = 0.45f;

    const float font_px = 11.5f * scale;
    const bool bold = primary || toggled;
    const float icon_sz = 11.5f * scale;
    const float icon_gap = 4.0f * scale;
    const auto text_sz = pen.measure(caption, font_px, bold);
    const float total_w = std::min(static_cast<float>(pill.width() - units(4)),
                                   icon_sz + icon_gap + static_cast<float>(text_sz.x));
    const float start_x = pill.left + (pill.width() - total_w) * 0.5f;
    const float cy = pill.top + pill.height() * 0.5f;
    const D2D1_RECT_F icon_box = D2D1::RectF(start_x, cy - icon_sz * 0.5f, start_x + icon_sz, cy + icon_sz * 0.5f);
    const float sw = std::max(1.1f, 1.2f * scale);

    if (item.CtlID == Collage) {
        // Crisp 2x2 collage grid icon.
        auto* br = pen.brush(ink);
        const float cell = icon_sz * 0.38f;
        const float gap = icon_sz - 2.0f * cell;
        const float cr = 1.2f * scale;
        for (int r = 0; r < 2; ++r) {
            for (int c = 0; c < 2; ++c) {
                const float x0 = icon_box.left + c * (cell + gap);
                const float y0 = icon_box.top + r * (cell + gap);
                button_target_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, y0, x0 + cell, y0 + cell), cr, cr),
                                                     br, sw * 0.85f, round_stroke_.Get());
            }
        }
    } else {
        const auto glyph = [&]() -> UiGlyph {
            switch (item.CtlID) {
            case Add: return UiGlyph::Plus;
            case Copy: return UiGlyph::Copy;
            case PinImage: return UiGlyph::Pin;
            case StayOpen: return toggled ? UiGlyph::PinFilled : UiGlyph::Pin;
            case Close: return UiGlyph::Close;
            default: return UiGlyph::None;
            }
        }();
        draw_ui_glyph(*button_target_.Get(), pen.brush(ink), round_stroke_.Get(), glyph, icon_box, ink, sw);
    }
    const Rect text_rect{static_cast<int>(std::lround(start_x + icon_sz + icon_gap)), pill.top,
                         std::max(pill.right - units(2), static_cast<int>(std::lround(start_x + total_w)) + units(2)),
                         pill.bottom};
    pen.centered(text_rect, caption, font_px, ink, bold);
    if (FAILED(button_target_->EndDraw())) button_target_.Reset();
}

LRESULT Shelf::custom_draw_list(NMLVCUSTOMDRAW& draw) {
    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    switch (draw.nmcd.dwDrawStage) {
    case CDDS_PREPAINT:
        return CDRF_NOTIFYITEMDRAW;
    case CDDS_ITEMPREPAINT:
        draw.clrText = to_colorref(theme.ink_primary);
        draw.clrTextBk = to_colorref(theme.bar_bg);
        return CDRF_NOTIFYPOSTPAINT;
    case CDDS_ITEMPOSTPAINT: {
        const int idx = static_cast<int>(draw.nmcd.dwItemSpec);
        RECT rc{};
        if (idx < 0 || !ListView_GetItemRect(list_, idx, &rc, LVIR_BOUNDS)) return CDRF_DODEFAULT;
        const bool selected = ListView_GetItemState(list_, idx, LVIS_SELECTED) != 0;
        const bool hovered = !selected && idx == hovered_card_;
        const auto order_it = std::ranges::find(selection_order_, static_cast<size_t>(idx));
        const float scale = dpi_ / 96.0f;
        if (!theme.contrast && graphics_.d2d) {
            if (!button_target_) {
                const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
                graphics_.d2d->CreateDCRenderTarget(&props, &button_target_);
            }
            RECT icon_rc{};
            const bool has_icon = ListView_GetItemRect(list_, idx, &icon_rc, LVIR_ICON) != FALSE;
            RECT card_rc = rc;
            if (has_icon) {
                card_rc.left = std::max(rc.left, icon_rc.left - units(1));
                card_rc.right = std::min(rc.right, icon_rc.right + units(1));
                if (card_rc.right <= card_rc.left) card_rc = rc;
            }
            if (button_target_ && SUCCEEDED(button_target_->BindDC(draw.nmcd.hdc, &card_rc))) {
                const float w = static_cast<float>(card_rc.right - card_rc.left);
                const float h = static_cast<float>(card_rc.bottom - card_rc.top);
                const float label_top = has_icon
                    ? std::clamp(static_cast<float>(icon_rc.bottom - card_rc.top), 0.0f, std::max(0.0f, h - 14.0f * scale))
                    : std::max(0.0f, h - 22.0f * scale);
                wchar_t caption[128]{};
                ListView_GetItemText(list_, idx, 0, caption, static_cast<int>(std::size(caption)));

                button_target_->BeginDraw();
                button_target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
                Painter pen(*button_target_.Get(), graphics_);

                // Paint a clean theme-aware caption footer (prevents Win32 dark-mode white label highlight & wrap overflow).
                const D2D1_RECT_F footer_bg = D2D1::RectF(1.0f, label_top, w - 1.0f, h - 1.0f);
                button_target_->FillRectangle(footer_bg, pen.brush(theme.bar_bg));
                if (selected || hovered) {
                    const D2D1_RECT_F pill = D2D1::RectF(3.5f * scale, label_top + 1.5f * scale,
                                                         w - 3.5f * scale, h - 3.0f * scale);
                    const float pcr = 4.5f * scale;
                    button_target_->FillRoundedRectangle(D2D1::RoundedRect(pill, pcr, pcr),
                                                         pen.brush(selected ? theme.active_soft_fill : theme.hover_fill));
                }
                if (caption[0] && graphics_.type) {
                    ComPtr<IDWriteTextFormat> fmt;
                    if (SUCCEEDED(graphics_.type->CreateTextFormat(L"Segoe UI", nullptr,
                            selected ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 11.5f * scale, L"", &fmt)) && fmt) {
                        fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                        fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                        fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                        DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                        ComPtr<IDWriteInlineObject> ellipsis;
                        if (SUCCEEDED(graphics_.type->CreateEllipsisTrimmingSign(fmt.Get(), &ellipsis)))
                            fmt->SetTrimming(&trimming, ellipsis.Get());
                        const D2D1_RECT_F text_r = D2D1::RectF(5.5f * scale, label_top + 1.0f * scale,
                                                               w - 5.5f * scale, h - 2.5f * scale);
                        button_target_->DrawText(caption, static_cast<UINT32>(wcslen(caption)), fmt.Get(), text_r,
                                                 pen.brush(selected ? theme.accent : theme.ink_primary),
                                                 D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    }
                }

                const float cr = 8.0f * scale;
                const D2D1_RECT_F border_r = D2D1::RectF(1.0f, 1.0f, w - 1.0f, h - 1.0f);
                const auto border_color = selected ? theme.accent
                                        : hovered ? theme.border_strong
                                        : theme.border_hairline;
                const float border_w = selected ? 2.0f : (hovered ? 1.4f : 1.0f);
                button_target_->DrawRoundedRectangle(D2D1::RoundedRect(border_r, cr, cr),
                    pen.brush(border_color), std::max(1.0f, border_w * scale));
                if (order_it != selection_order_.end() && selection_order_.size() >= 2) {
                    const int num = static_cast<int>(order_it - selection_order_.begin()) + 1;
                    const float d = 18.0f * scale;
                    const float r = d * 0.5f;
                    const float cx = w - 4.0f * scale - r;
                    const float cy = 4.0f * scale + r;
                    button_target_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), pen.brush(theme.accent));
                    pen.centered({static_cast<int>(cx - r), static_cast<int>(cy - r),
                                  static_cast<int>(cx + r), static_cast<int>(cy + r)},
                                 std::to_wstring(num), 10.5f * scale, theme.on_accent, true);
                }
                if (FAILED(button_target_->EndDraw())) button_target_.Reset();
                return CDRF_DODEFAULT;
            }
        }
        const int radius = units(7);
        const int border_w = selected ? std::max(2, units(2)) : 1;
        const COLORREF stroke = to_colorref(selected ? theme.accent : theme.ink_muted);
        const HPEN pen = CreatePen(PS_SOLID, border_w, stroke);
        const HBRUSH hollow = static_cast<HBRUSH>(GetStockObject(HOLLOW_BRUSH));
        if (pen && hollow) {
            const auto old_pen = SelectObject(draw.nmcd.hdc, pen);
            const auto old_brush = SelectObject(draw.nmcd.hdc, hollow);
            RoundRect(draw.nmcd.hdc, rc.left + 1, rc.top + 1, rc.right - 1, rc.bottom - 1, radius, radius);
            SelectObject(draw.nmcd.hdc, old_brush);
            SelectObject(draw.nmcd.hdc, old_pen);
            DeleteObject(pen);
        }
        return CDRF_DODEFAULT;
    }
    }
    return CDRF_DODEFAULT;
}

void Shelf::preview_selected() {
    const auto* selected = selected_item();
    if (!selected || !preview_ || closing_) return;
    const auto* capture = std::get_if<CaptureEntry>(selected);
    if (!capture) return;
    auto recent = history_.recent();
    const auto it = std::ranges::find_if(recent, [&](const CaptureEntry& e) { return e.name == capture->name; });
    if (it == recent.end()) return;
    const size_t idx = static_cast<size_t>(it - recent.begin());
    preview_(std::move(recent), idx);
    if (!stay_open()) close();
}

void Shelf::refresh() {
    hovered_card_ = -1;
    const auto previous = std::exchange(entries_, {});
    const auto order = std::exchange(selection_order_, {});
    labels_.clear();
    if (prefs_.shelf_includes_recent) {
        for (auto& item : history_.recent()) entries_.push_back(std::move(item));
    }
    for (const auto& item : attachments_.attachments()) entries_.push_back(item);
    const auto timestamp = [](const Item& item) {
        if (const auto* capture = std::get_if<CaptureEntry>(&item)) return item_time(*capture);
        return std::get<ShelfAttachment>(item).time;
    };
    std::ranges::stable_sort(entries_, std::greater{}, timestamp);
    if (entries_.size() > visible_slots) entries_.resize(visible_slots);
    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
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
            label = card_title(attachment, prefs_.chinese());
            if (images_) {
                if (attachment.kind == AttachmentKind::Text) {
                    const auto card = render_shelf_text_card(graphics_, attachment.value, size, dpi_, theme, prefs_.chinese());
                    if (!card.empty()) {
                        if (const auto bitmap = fit_thumbnail_bitmap(card, size)) {
                            icon = ImageList_Add(images_, bitmap, nullptr);
                            DeleteObject(bitmap);
                        }
                    }
                } else if (image_path(attachment)) {
                    const auto img = load_image(attachment.value, size);
                    if (!img.empty()) {
                        if (const auto bitmap = fit_thumbnail_bitmap(img, size)) {
                            icon = ImageList_Add(images_, bitmap, nullptr);
                            DeleteObject(bitmap);
                        }
                    }
                } else if (attachment.kind == AttachmentKind::Recording) {
                    // Use Shell's cached video thumbnail extractor (fast, non-blocking, zero extra MF sessions).
                    ComPtr<IShellItemImageFactory> factory;
                    if (SUCCEEDED(SHCreateItemFromParsingName(attachment.value.c_str(), nullptr, IID_PPV_ARGS(&factory))) && factory) {
                        HBITMAP thumb{};
                        if (SUCCEEDED(factory->GetImage({size.x, size.y}, SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK, &thumb)) && thumb) {
                            // Draw centered into a target-sized DIB so ImageList_Add receives exact image-list dimensions.
                            BITMAP bm{};
                            if (GetObjectW(thumb, sizeof(bm), &bm) > 0 && bm.bmWidth > 0 && bm.bmHeight > 0) {
                                BgraDib canvas;
                                if (canvas.resize(size)) {
                                    const HDC mem = CreateCompatibleDC(canvas.dc());
                                    if (mem) {
                                        const auto old = SelectObject(mem, thumb);
                                        SetStretchBltMode(canvas.dc(), HALFTONE);
                                        const auto dest = aspect_fit_rect({0, 0, size.x, size.y}, {bm.bmWidth, bm.bmHeight});
                                        StretchBlt(canvas.dc(), dest.left, dest.top, dest.width(), dest.height(),
                                                   mem, 0, 0, bm.bmWidth, bm.bmHeight, SRCCOPY);
                                        SelectObject(mem, old);
                                        DeleteDC(mem);
                                        Image frame(size.x, size.y);
                                        for (int y = 0; y < size.y; ++y) {
                                            const uint32_t* src = canvas.pixels() + static_cast<size_t>(y) * size.x;
                                            uint32_t* dst = frame.row(y);
                                            for (int x = 0; x < size.x; ++x) dst[x] = src[x] | 0xff000000u;
                                        }
                                        if (const auto bitmap = fit_thumbnail_bitmap(frame, size)) {
                                            icon = ImageList_Add(images_, bitmap, nullptr);
                                            DeleteObject(bitmap);
                                        }
                                    }
                                }
                            }
                            DeleteObject(thumb);
                        }
                    }
                }
                if (icon == I_IMAGENONE) {
                    SHFILEINFOW info{};
                    const auto* kind = attachment.kind == AttachmentKind::Text ? L"Text.txt" : attachment.value.c_str();
                    if (SHGetFileInfoW(kind, FILE_ATTRIBUTE_NORMAL, &info, sizeof(info),
                                       SHGFI_USEFILEATTRIBUTES | SHGFI_ICON | SHGFI_LARGEICON)) {
                        icon = ImageList_AddIcon(images_, info.hIcon);
                        DestroyIcon(info.hIcon);
                    }
                }
            }
        }
        LVITEMW row{};
        row.mask = LVIF_TEXT | LVIF_IMAGE;
        row.iItem = i;
        row.iImage = icon;
        row.pszText = const_cast<wchar_t*>(label.c_str());
        ListView_InsertItem(list_, &row);
        labels_.push_back(std::move(label));
    }
    if (images_) ListView_SetImageList(list_, images_, LVSIL_NORMAL);
    ListView_Arrange(list_, LVA_DEFAULT);
    const auto same_item = [](const Item& a, const Item& b) {
        if (a.index() != b.index()) return false;
        if (const auto* capture = std::get_if<CaptureEntry>(&a)) return capture->name == std::get<CaptureEntry>(b).name;
        const auto& left = std::get<ShelfAttachment>(a);
        const auto& right = std::get<ShelfAttachment>(b);
        return left.time == right.time && left.kind == right.kind && left.value == right.value;
    };
    for (const auto index : order) {
        if (index >= previous.size()) continue;
        const auto match = std::ranges::find_if(entries_, [&](const Item& item) { return same_item(item, previous[index]); });
        if (match == entries_.end()) continue;
        const auto i = static_cast<int>(match - entries_.begin());
        ListView_SetItemState(list_, i, LVIS_SELECTED, LVIS_SELECTED);
        selection_order_.push_back(static_cast<size_t>(i));
    }
    if (selection_order_.empty() && !entries_.empty()) {
        ListView_SetItemState(list_, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    } else if (!selection_order_.empty()) {
        const auto focused = static_cast<int>(selection_order_.back());
        ListView_SetItemState(list_, focused, LVIS_FOCUSED, LVIS_FOCUSED);
        ListView_EnsureVisible(list_, focused, FALSE);
    }
    // Newly inserted rows have the plain labels even when the selection indices survived.
    for (size_t i = 0; i < selection_order_.size(); ++i) {
        const auto index = selection_order_[i];
        auto name = std::to_wstring(i + 1) + L". " + labels_[index];
        ListView_SetItemText(list_, static_cast<int>(index), 0, name.data());
    }
    SendMessageW(list_, WM_SETREDRAW, TRUE, 0);
    refreshing_ = false;
    InvalidateRect(list_, nullptr, TRUE);
    update_selection();
}

void Shelf::status(const wchar_t* zh, const wchar_t* en) {
    SetWindowTextW(status_, prefs_.label(zh, en));
}

void Shelf::update_selection() {
    if (refreshing_) return;
    const auto previous = selection_order_;
    std::erase_if(selection_order_, [&](size_t index) {
        return index >= entries_.size() || !ListView_GetItemState(list_, static_cast<int>(index), LVIS_SELECTED);
    });
    for (int i = ListView_GetNextItem(list_, -1, LVNI_SELECTED); i >= 0; i = ListView_GetNextItem(list_, i, LVNI_SELECTED)) {
        if (static_cast<size_t>(i) < entries_.size() && std::ranges::find(selection_order_, i) == selection_order_.end())
            selection_order_.push_back(static_cast<size_t>(i));
    }
    if (selection_order_ != previous) {
        for (size_t i = 0; i < labels_.size(); ++i) {
            const auto before = std::ranges::find(previous, i);
            const auto after = std::ranges::find(selection_order_, i);
            if (before == previous.end() && after == selection_order_.end()) continue;
            if (before != previous.end() && after != selection_order_.end() && before - previous.begin() == after - selection_order_.begin()) continue;
            auto name = labels_[i];
            if (after != selection_order_.end()) name = std::to_wstring(after - selection_order_.begin() + 1) + L". " + name;
            ListView_SetItemText(list_, static_cast<int>(i), 0, name.data());
        }
    }
    const auto image_or_note = [](const Item& item) {
        const auto* attachment = std::get_if<ShelfAttachment>(&item);
        return !attachment || attachment->kind == AttachmentKind::Text || image_path(*attachment);
    };
    const auto* item = selected_item();
    EnableWindow(buttons_[Copy - Add], item != nullptr);
    EnableWindow(buttons_[PinImage - Add], item && image_or_note(*item));
    const size_t total_collageable = static_cast<size_t>(std::ranges::count_if(entries_, image_or_note));
    const bool selected_collage = selection_order_.size() >= 2 &&
        std::ranges::all_of(selection_order_, [&](size_t index) { return image_or_note(entries_[index]); });
    const bool can_collage = collage_ && (selected_collage || (selection_order_.size() < 2 && total_collageable >= 2));
    EnableWindow(buttons_[Collage - Add], can_collage);
    if (entries_.empty()) status(L"拖入文件或加入剪贴板", L"Drop files or add from clipboard");
    else if (selection_order_.size() <= 1) status(L"Ctrl 多选 · 空格预览 · 拼最近 2 项", L"Ctrl-click picks · Space previews");
    else if (selected_collage) status(L"按编号顺序拼接", L"Images are joined in numbered order");
    else status(L"请选择图片或便签", L"Select images or notes for the collage");
}

const Shelf::Item* Shelf::selected_item() const {
    if (selection_order_.size() != 1) return nullptr;
    const auto index = selection_order_.front();
    return index < entries_.size() ? &entries_[index] : nullptr;
}

void Shelf::make_collage() {
    if (!collage_ || !IsWindowEnabled(buttons_[Collage - Add])) return;
    const auto image_or_note = [](const Item& item) {
        const auto* attachment = std::get_if<ShelfAttachment>(&item);
        return !attachment || attachment->kind == AttachmentKind::Text || image_path(*attachment);
    };
    std::vector<size_t> indices;
    if (selection_order_.size() >= 2 &&
        std::ranges::all_of(selection_order_, [&](size_t idx) { return image_or_note(entries_[idx]); })) {
        indices = selection_order_;
    } else {
        for (size_t i = 0; i < entries_.size() && indices.size() < 2; ++i) {
            if (image_or_note(entries_[i])) indices.push_back(i);
        }
    }
    if (indices.size() < 2) return;
    std::vector<CollageSource> sources;
    sources.reserve(indices.size());
    const auto& directory = history_.directory();
    for (const auto index : indices) {
        const auto& item = entries_[index];
        if (const auto* capture = std::get_if<CaptureEntry>(&item)) {
            auto path = directory.empty() ? std::filesystem::path{} : directory / capture->name;
            sources.push_back({labels_[index], std::move(path), history_.pending_image(*capture)});
        } else {
            const auto& attachment = std::get<ShelfAttachment>(item);
            if (attachment.kind == AttachmentKind::Text) sources.push_back({labels_[index], {}, {}, attachment.value, prefs_.chinese()});
            else sources.push_back({labels_[index], std::filesystem::path(attachment.value), {}});
        }
    }
    interacting_ = true;
    bool opened{};
    try { opened = collage_(std::move(sources)); }
    catch (...) { interaction_ended(); throw; }
    interaction_ended();
    if (opened) { if (!stay_open()) close(); }
    else status(L"无法打开拼图工作室", L"Couldn't open the collage studio");
}

bool Shelf::track_file(const std::filesystem::path& file, bool copied, bool gif, std::filesystem::path* saved) {
    const bool added = copied ? attachments_.add_recording_copy(file, gif, saved) : attachments_.add_files(std::span(&file, 1));
    if (added) history_changed();
    return added;
}

bool Shelf::stage_capture(const Image& image) {
    const bool added = attachments_.add_capture(image);
    if (added) history_changed();
    return added;
}

bool Shelf::stage_text(std::wstring text) {
    const bool added = attachments_.add_text(std::move(text));
    if (added) history_changed();
    return added;
}

void Shelf::add_clipboard() {
    const auto files = clipboard_files(window_);
    auto image = files.empty() ? clipboard_.paste(window_) : nullptr;
    if (!files.empty()) {
        if (attachments_.add_files(files)) refresh();
        else status(L"无法加入这些文件", L"Couldn't add these files");
    } else if (image) {
        const bool added = (!prefs_.shelf_includes_recent || !prefs_.capture_history_limit)
            ? attachments_.add_capture(*image)
            : history_.record_shared(std::move(image)).has_value();
        if (added) refresh();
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
        if (attachment.kind != AttachmentKind::Text) path = attachment.value;
    }
    if (path.empty()) return;
    interacting_ = true;
    const auto status_code = drag_shelf_file(window_, path);
    interaction_ended();
    if (closing_) return;
    if (FAILED(status_code)) status(L"暂时无法拖出这个文件", L"Couldn't drag this file");
    else if (status_code == DRAGDROP_S_DROP && !stay_open() && GetForegroundWindow() != window_) close();
}

void Shelf::command(Button button) {
    if (closing_) return;
    if (button == Close) { close(); return; }
    if (button == StayOpen) {
        if (!persistent_) {
            stay_open_ = !stay_open_;
            InvalidateRect(buttons_[StayOpen - Add], nullptr, FALSE);
        }
        return;
    }
    if (button == Add) { add_clipboard(); return; }
    if (button == Collage) { make_collage(); return; }
    const auto* selected = selected_item();
    if (!selected) return;
    const auto* capture = std::get_if<CaptureEntry>(selected);
    const auto* file = std::get_if<ShelfAttachment>(selected);
    if (button == Copy && file && file->kind != AttachmentKind::Capture) {
        if (copy_attachment(window_, *file)) status(L"已复制", L"Copied");
        else status(L"无法复制这项内容", L"Couldn't copy this item");
        return;
    }
    std::shared_ptr<const Image> image;
    int source_dpi = 0;
    if (capture) image = history_.snapshot(*capture);
    else if (file->kind == AttachmentKind::Text) {
        source_dpi = monitor_dpi(screen_cursor());
        image = std::make_shared<const Image>(render_text_note(file->value, prefs_.chinese(), source_dpi));
    } else if (image_path(*file)) image = std::make_shared<const Image>(load_image(file->value));
    if (!image || image->empty()) status(L"无法读取图片", L"Couldn't read this image");
    else if (button == PinImage) {
        if (pin_) pin_(std::move(image), source_dpi);
    } else if (button == Copy) {
        if (clipboard_.copy(host_, std::move(image))) status(L"已复制原图", L"Copied original image");
        else status(L"无法写入剪贴板", L"Couldn't write to the clipboard");
    }
}

void Shelf::recognize_selected() {
    const auto* selected = selected_item();
    if (!selected || !recognize_ || interacting_ || closing_) return;
    std::shared_ptr<const Image> image;
    if (const auto* capture = std::get_if<CaptureEntry>(selected)) image = history_.snapshot(*capture);
    else if (const auto& attachment = std::get<ShelfAttachment>(*selected); image_path(attachment))
        image = std::make_shared<const Image>(load_image(attachment.value));
    else return;
    if (!image || image->empty()) {
        status(L"无法读取图片", L"Couldn't read this image");
        return;
    }
    RECT bounds{};
    GetWindowRect(window_, &bounds);
    if (recognize_(std::move(image), handle_point(rect(bounds), Handle::None), GetKeyState(VK_MENU) < 0)) {
        if (!stay_open()) close();
    } else status(L"无法打开识字窗口", L"Couldn't open the OCR window");
}

void Shelf::close() {
    if (closing_) return;
    closing_ = true;
    hovered_card_ = -1;
    ShowWindow(window_, SW_HIDE);
    // Start tearing down thumbnail and D2D resources as soon as hiding begins.
    if (list_) {
        ListView_DeleteAllItems(list_);
        ListView_SetImageList(list_, nullptr, LVSIL_NORMAL);
    }
    if (images_) {
        ImageList_Destroy(images_);
        images_ = nullptr;
    }
    entries_.clear();
    labels_.clear();
    selection_order_.clear();
    round_stroke_.Reset();
    button_target_.Reset();
    if (!interacting_) PostMessageW(host_, shelf_closed, 0, reinterpret_cast<LPARAM>(window_));
}

void Shelf::interaction_ended() {
    interacting_ = false;
    // Drag-and-drop and popup menus run nested message loops. Defer the
    // owning window's destruction until the nested call has returned.
    if (closing_) PostMessageW(host_, shelf_closed, 0, reinterpret_cast<LPARAM>(window_));
    else if (std::exchange(history_changed_, false)) refresh();
}

bool Shelf::route(MSG& msg) {
    if (closing_ || !window_ || (msg.hwnd != window_ && !IsChild(window_, msg.hwnd))) return false;
    if (msg.hwnd == list_ && (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN) && msg.wParam == 'T') {
        recognize_selected();
        return true;
    }
    if (msg.message == WM_KEYDOWN) {
        const bool control = GetKeyState(VK_CONTROL) < 0;
        if (msg.wParam == VK_ESCAPE) { close(); return true; }
        if (control && msg.wParam == 'C') { command(Copy); return true; }
        if (control && msg.wParam == 'V') { command(Add); return true; }
        if (control && msg.wParam == 'G') { command(Collage); return true; }
        if (msg.hwnd == list_ && msg.wParam == VK_DELETE) { remove_selected(); return true; }
        if (msg.hwnd == list_ && msg.wParam == VK_SPACE && preview_) { preview_selected(); return true; }
        if (msg.hwnd == list_ && msg.wParam == VK_RETURN) { command(control ? PinImage : Copy); return true; }
    }
    return IsDialogMessageW(window_, &msg) != FALSE;
}

LRESULT CALLBACK Shelf::button_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref) {
    auto* self = reinterpret_cast<Shelf*>(ref);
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

LRESULT CALLBACK Shelf::drop_target(HWND window, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref) {
    auto* self = reinterpret_cast<Shelf*>(ref);
    if (msg == WM_DROPFILES && self && self->window_) return SendMessageW(self->window_, msg, wp, lp);
    if (msg == WM_MOUSEMOVE && self) {
        LVHITTESTINFO ht{};
        ht.pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        const int hit = ListView_HitTest(window, &ht);
        if (hit != self->hovered_card_) {
            const int prev = std::exchange(self->hovered_card_, hit);
            if (hit >= 0) {
                TRACKMOUSEEVENT ev{sizeof(ev), TME_LEAVE, window, 0};
                TrackMouseEvent(&ev);
            }
            if (prev >= 0) ListView_RedrawItems(window, prev, prev);
            if (hit >= 0) ListView_RedrawItems(window, hit, hit);
        }
    } else if (msg == WM_MOUSELEAVE && self) {
        const int prev = std::exchange(self->hovered_card_, -1);
        if (prev >= 0) ListView_RedrawItems(window, prev, prev);
    } else if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(window, drop_target, id);
    }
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
        if (LOWORD(wp) == WA_INACTIVE && !stay_open() && !interacting_) close();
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
    case appearance_changed: case WM_SYSCOLORCHANGE: case WM_THEMECHANGED: case WM_SETTINGCHANGE:
        if (list_) appearance();
        break;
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
    case WM_DRAWITEM:
        if (lp) {
            try { draw_button(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp)); }
            catch (...) { button_target_.Reset(); }
            return TRUE;
        }
        break;
    case WM_NOTIFY: {
        const auto* header = reinterpret_cast<const NMHDR*>(lp);
        if (header->hwndFrom == list_) {
            if (header->code == NM_CUSTOMDRAW) return custom_draw_list(*reinterpret_cast<NMLVCUSTOMDRAW*>(lp));
            if (header->code == LVN_ITEMCHANGED) {
                const auto* change = reinterpret_cast<const NMLISTVIEW*>(lp);
                if ((change->uChanged & LVIF_STATE) && ((change->uOldState ^ change->uNewState) & LVIS_SELECTED)) update_selection();
            }
            if (header->code == NM_DBLCLK && reinterpret_cast<const NMITEMACTIVATE*>(lp)->iItem >= 0) command(Copy);
            if (header->code == LVN_BEGINDRAG) begin_drag(reinterpret_cast<const NMLISTVIEW*>(lp)->iItem);
        }
        return 0;
    }
    case WM_PAINT:
        paint_chrome();
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_CTLCOLORSTATIC:
        if (panel_) {
            const auto dc = reinterpret_cast<HDC>(wp);
            const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
            SetTextColor(dc, to_colorref(theme.ink_secondary));
            SetBkColor(dc, to_colorref(theme.bar_bg));
            return reinterpret_cast<LRESULT>(panel_);
        }
        break;
    }
    return DefWindowProcW(window_, msg, wp, lp);
}

void Shelf::context_menu(LPARAM position) {
    if (interacting_ || closing_ || selection_order_.empty()) return;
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
    std::filesystem::path selected_path;
    if (const auto* item = selected_item()) {
        if (const auto* capture = std::get_if<CaptureEntry>(item)) {
            if (!history_.directory().empty()) selected_path = history_.directory() / capture->name;
            if (preview_) AppendMenuW(menu, MF_STRING, 6, prefs_.label(L"预览与标注…\tSpace", L"Preview & edit…\tSpace"));
        } else if (const auto* att = std::get_if<ShelfAttachment>(item); att && att->kind != AttachmentKind::Text) {
            selected_path = att->value;
        }
        AppendMenuW(menu, MF_STRING, 1, prefs_.label(L"复制", L"Copy"));
        if (IsWindowEnabled(buttons_[PinImage - Add])) AppendMenuW(menu, MF_STRING, 2, prefs_.label(L"贴到桌面", L"Pin"));
        if (recognize_ && (std::holds_alternative<CaptureEntry>(*item) || image_path(std::get<ShelfAttachment>(*item))))
            AppendMenuW(menu, MF_STRING, 5, prefs_.label(L"离线识字\tT", L"Offline OCR\tT"));
        if (!selected_path.empty()) {
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, 7, prefs_.label(L"打开文件", L"Open file"));
            AppendMenuW(menu, MF_STRING, 8, prefs_.label(L"在资源管理器中显示", L"Show in Explorer"));
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, 3, prefs_.label(L"从暂存架移除", L"Remove from shelf"));
    } else if (IsWindowEnabled(buttons_[Collage - Add])) {
        AppendMenuW(menu, MF_STRING, 4, prefs_.label(L"拼图…", L"Collage…"));
    } else {
        DestroyMenu(menu);
        return;
    }
    interacting_ = true;
    const auto choice = track_themed_popup_menu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                                cursor.x, cursor.y, window_, prefs_.appearance, prefs_.surface_style);
    DestroyMenu(menu);
    interaction_ended();
    if (closing_) return;
    if (choice == 1) command(Copy);
    else if (choice == 2) command(PinImage);
    else if (choice == 3) remove_selected();
    else if (choice == 4) make_collage();
    else if (choice == 5) recognize_selected();
    else if (choice == 6) preview_selected();
    else if (choice == 7 && !selected_path.empty())
        ShellExecuteW(nullptr, L"open", selected_path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    else if (choice == 8 && !selected_path.empty()) {
        const std::wstring params = L"/select,\"" + selected_path.native() + L"\"";
        ShellExecuteW(nullptr, L"open", L"explorer.exe", params.c_str(), nullptr, SW_SHOWNORMAL);
    }
}

} // namespace wsnip::win
