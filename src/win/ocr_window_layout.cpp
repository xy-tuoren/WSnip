#include "win/ocr_window.hpp"

#include "win/selection_view.hpp"

#include <commctrl.h>

namespace wsnip::win {

void OcrWindow::add_tip(HWND control) {
    if (!control || !tips_) return;
    TOOLINFOW info{};
    info.cbSize = sizeof(info);
    info.hwnd = window_;
    info.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    info.uId = reinterpret_cast<UINT_PTR>(control);
    info.lpszText = LPSTR_TEXTCALLBACKW;
    SendMessageW(tips_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&info));
}

void OcrWindow::name_selector(HWND combo, HWND label) {
    if (!accessibility_ || !combo || !label) return;
    wchar_t text[64]{};
    GetWindowTextW(label, text, static_cast<int>(std::size(text)));
    accessibility_->SetHwndPropStr(combo, msaa::client_id, CHILDID_SELF, msaa::name, text);
}

void OcrWindow::layout_commands(int right, int top, int& card_top) {
    const auto u = [this](int n) { return dip(n, dpi_); };
    const int side = u(26), gap = u(3);
    int x = right;
    const auto action = [&](HWND control, int width) {
        if (!control) return;
        place(control, {x - width, top, x, top + side});
        x -= width + gap;
    };
    for (const auto control : {close_, pin_.control(), dark_appearance_, review_settings_}) action(control, side);
    x -= u(5);
    action(recognize_formula_, u(68));
    action(translation_toggle_, u(prefs_.chinese() ? 85 : 120));

    const bool formula = mode_ == OcrMode::Formula;
    const auto title = formula ? prefs_.label(L"公式识别", L"Formula") :
                       translation_visible_ ? prefs_.label(L"截图翻译", L"Translation") : prefs_.label(L"截图识字", L"OCR");
    SetWindowTextW(review_title_, title);
    const int left = u(16);
    const int label_end = std::min(x, left + u(prefs_.chinese() ? 64 : translation_visible_ ? 86 : formula ? 63 : 36));
    place(review_title_, {left, top, label_end, top + side});
    const bool wrap = x - label_end < u(prefs_.chinese() ? 305 : 390);
    const int y = top + (wrap ? side : 0);
    place(status_, {wrap ? left : label_end + gap, y, wrap ? right : x, y + side});
    card_top = y + side + u(6);
}

void OcrWindow::layout_footer(int right, int top) {
    const auto u = [this](int n) { return dip(n, dpi_); };
    const int height = u(26), gap = u(6);
    const bool zh = prefs_.chinese();
    int left = u(12);
    const auto leading = [&](HWND control, int width) {
        place(control, {left, top, left + width, top + height});
        left += width + gap;
    };
    const auto trailing = [&](HWND control, int width) {
        place(control, {right - width, top, right, top + height});
        right -= width + gap;
    };
    if (translation_visible_) trailing(copy_translation_, u(zh ? 94 : 128));
    trailing(copy_, u(zh ? 94 : 104));
    const int extras = (table_ready_ ? 1 : 0) + (codes_ready_ ? 1 : 0);
    const int pin = std::min(u(92), right - left - extras * (u(84) + gap));
    leading(pin_image_, pin < u(78) ? u(26) : pin);
    if (table_ready_) leading(copy_table_, std::min(u(91), (right - left - gap * (extras - 1)) / extras));
    if (codes_ready_) leading(codes_button_, std::min(u(82), right - left));
}

void OcrWindow::layout() {
    if (!status_ || IsIconic(window_)) return;
    RECT area{};
    GetClientRect(window_, &area);
    if (area.right <= 0 || area.bottom <= 0) return;
    const auto u = [this](int n) { return dip(n, dpi_); };
    const int edge = u(12), right = area.right - edge;
    if (!reviewing_) {
        const int gap = u(8), height = u(28), y = area.bottom - edge - height;
        const int count = codes_ready_ ? 3 : 2;
        const int width = std::clamp((right - edge - gap * (count - 1)) / count, 1, u(104));
        int x = right;
        for (const auto button : {close_, review_, codes_ready_ ? codes_button_ : nullptr}) {
            if (!button) continue;
            place(button, {x - width, y, x, y + height});
            x -= width + gap;
        }
        place(status_, {edge, edge, right, edge + height});
        return;
    }
    // Reserve a stable 42% image column at normal widths. The text commands
    // wrap before the preview gives up space on a small display.
    const int footer = area.bottom - u(34);
    int top{};
    layout_commands(right, u(6), top);
    layout_footer(right, footer);
    const int gap = u(10), bottom = footer - u(8);
    const int usable = right - edge - gap;
    // Keep the preview stable across swaps. English language names need
    // room for both "Auto-detect" and "Simplified Chinese" in a narrow window.
    const int editor_min = u(translation_visible_ && !prefs_.chinese() ? 296 : 267);
    const int image_width = std::max(u(112), std::min(usable * 42 / 100, usable - editor_min));
    image_card_ = {edge, top, edge + image_width, bottom};
    source_card_ = {image_card_.right + gap, top, right, bottom};
    result_card_ = {};
    place(source_label_, {edge + u(12), top + u(2), image_card_.right - u(12), top + u(28)});
    place(preview_, {edge + u(6), top + u(33), image_card_.right - u(6), bottom - u(6)});
    layout_editor(source_card_.inflated(-u(8)));
    layout_preview();
    RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

void OcrWindow::layout_editor(Rect area) {
    const auto u = [this](int n) { return dip(n, dpi_); };
    const bool formula = mode_ == OcrMode::Formula, zh = prefs_.chinese();
    const int row = u(25), gap = u(5);
    const int merge = formula ? 0 : u(zh ? 78 : 125);
    const int speak = translation_visible_ ? row + gap : 0;
    const int run = u(zh ? 75 : 118), engine_label = u(zh ? 32 : 48);
    const int name = u(zh ? 63 : 83);
    const int line = area.top - u(4);
    const bool wrap = area.width() < name + run + merge + speak + u(122) + 4 * gap;
    const int commands = line + (wrap ? row + gap : 0);
    const int end = area.right - (wrap ? 0 : merge + speak + gap);
    const int start = wrap ? area.left : area.left + name + gap;
    const bool label = !accessibility_ || end - start >= engine_label + run + u(123);
    ShowWindow(engine_label_, label ? SW_SHOWNA : SW_HIDE);
    if (label) place(engine_label_, {start, commands, start + engine_label, commands + row});
    place(engine_, {start + (label ? engine_label + gap : 0), commands, end - run - gap, commands + u(245)});
    SendMessageW(engine_, CB_SETDROPPEDWIDTH, u(245), 0);
    place(recognize_, {end - run, commands, end, commands + row});
    const int label_right = wrap ? area.right - merge - speak - gap : start - gap;
    place(formula ? formula_label_ : text_label_, {area.left + u(3), line, label_right, line + row});
    area.top = commands + row + gap;
    if (formula) {
        const int height = std::max(u(32), (area.height() - row * 2) * 2 / 5);
        place(formula_preview_, {area.left, area.top, area.right, area.top + height});
        const int y = area.top + height + gap;
        place(text_label_, {area.left, y, area.right, y + row});
        place(text_, {area.left, y + row, area.right, area.bottom - row - gap});
        const int format = area.left + u(84);
        place(formula_format_label_, {area.left, area.bottom - row, format - gap, area.bottom});
        place(formula_format_, {format, area.bottom - row, area.right, area.bottom + u(140)});
    } else {
        place(merge_paragraphs_, {area.right - speak - merge, line, area.right - speak, line + row});
        if (translation_visible_) place(read_source_, {area.right - row, line, area.right, line + row});
        if (translation_visible_) layout_translation(area);
        else place(text_, area);
    }
}

} // namespace wsnip::win
