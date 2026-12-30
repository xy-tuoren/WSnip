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
    const int footer = area.bottom - u(34);
    int top{};
    layout_commands(right, u(6), top);
    layout_footer(right, footer);
    const int bottom = footer - u(8);
    // Keep the preview stable across swaps. English language names need
    // room for both "Auto-detect" and "Simplified Chinese" in a narrow window.
    const int editor_min = u(translation_visible_ && !prefs_.chinese() ? 296 : 267);
    // A wide non-client frame during a DPI change can leave less than
    // the requested client width. Spend the gutter before clipping a name.
    const int preview_min = u(112);
    const int gap = translation_visible_ ? std::clamp(right - edge - preview_min - editor_min, u(6), u(10)) : u(10);
    const int usable = right - edge - gap;
    const auto widths = translation_widths();
    int image_width = std::max(preview_min, std::min(usable * 42 / 100, usable - editor_min));
    if (widths.single_row && accessibility_ && !high_contrast()) {
        // Keep the 42% preview where possible. At fractional scales even
        // one rounded divider can otherwise force a second row. Share up
        // to four percentage points without crowding the image heading.
        const int minimum = std::max(usable * 38 / 100, u(prefs_.chinese() ? 214 : 292));
        image_width = std::min(image_width, std::max(minimum, usable - widths.single_row - 2 * u(8)));
    }
    image_card_ = {edge, top, edge + image_width, bottom};
    source_card_ = {image_card_.right + gap, top, right, bottom};
    result_card_ = {};
    layout_image_heading();
    place(preview_, {edge + u(6), top + u(33), image_card_.right - u(6), bottom - u(6)});
    layout_editor(source_card_.inflated(-u(8)), widths);
    layout_preview();
    RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

void OcrWindow::layout_image_heading() {
    if (image_card_.empty()) return;
    const auto u = [this](int n) { return dip(n, dpi_); };
    const int left = image_card_.left + u(12), right = image_card_.right - u(12);
    const int top = image_card_.top + u(2), bottom = image_card_.top + u(28);
    const bool hint = source_hint_ && !panoramic_ && draft_matches_recognition_ && !line_offsets_.empty() &&
                      right - left >= u(prefs_.chinese() ? 190 : 268);
    const int split = hint ? left + u(prefs_.chinese() ? 43 : 92) : right;
    place(source_label_, {left, top, split, bottom});
    if (hint) place(source_hint_, {split, top, right, bottom});
    if (source_hint_) ShowWindow(source_hint_, hint ? SW_SHOWNA : SW_HIDE);
}

void OcrWindow::layout_editor(Rect area, const TranslationWidths& widths) {
    const auto u = [this](int n) { return dip(n, dpi_); };
    const bool formula = mode_ == OcrMode::Formula, zh = prefs_.chinese();
    const int row = u(25), gap = u(3);
    const int merge = formula ? 0 : u(zh ? 76 : high_contrast() ? 112 : 62);
    const int actions = formula ? 0 : 2 * (row + gap);
    const int run_text = u(zh ? 75 : 118), engine_label = u(zh ? 32 : 48);
    const int name = u(formula ? (zh ? 63 : 110) : (zh ? 34 : 52));
    const int line = area.top - u(4);
    const bool labels = !accessibility_ || high_contrast();
    const int engine = std::max(u(90), combo_caption_width(engine_, dpi_));
    const int details = formula ? 0 : u(zh ? 78 : 100);
    const int room = area.width() - name - merge - actions - engine - 4 * gap;
    // Keep "Send image" explicit for a remote service. Local recognition
    // can use its named refresh button between the engine and text flow.
    const bool compact = !formula && !labels && !selected_engine() && room < run_text + details;
    const bool wrap = labels || room < (compact ? row : run_text) + details;
    const int run = compact && !wrap ? row : run_text;
    const int end = area.right - (wrap ? 0 : merge + actions + gap);
    const int label_end = wrap ? area.right - merge - actions - gap : end - run - engine - gap * 2;
    const int start = wrap ? area.left : std::min(label_end, area.left + name + u(122)) + gap;
    const bool label = labels || (wrap && area.width() >= engine_label + run + engine + 2 * gap);
    // The high-contrast Merge button uses its full name. When the counts
    // would clip, share the engine's label row instead of squeezing either.
    const bool move_counts = labels && !formula && label_end - area.left < name + gap + details;
    const bool above = label && (move_counts || end - start < engine_label + run + engine + 2 * gap);
    const int commands = line + (wrap ? row + gap : 0) + (above ? row : 0);
    ShowWindow(engine_label_, label ? SW_SHOWNA : SW_HIDE);
    if (label) {
        const auto y = commands - (above ? row : 0);
        place(engine_label_, {start, y, start + engine_label, y + row});
    }
    place(engine_, {start + (label && !above ? engine_label + gap : 0), commands, end - run - gap, commands + u(245)});
    SendMessageW(engine_, CB_SETDROPPEDWIDTH, u(245), 0);
    place(recognize_, {end - run, commands, end, commands + row});
    const int limit = wrap ? label_end : start - gap;
    const int right = std::min(limit, area.left + name);
    place(formula ? formula_label_ : text_label_, {area.left + u(3), line, right, line + row});
    if (source_counts_) {
        const bool show = move_counts || limit - right - gap >= u(50);
        if (move_counts) place(source_counts_, {start + engine_label + gap, commands - row, end, commands});
        else if (show) place(source_counts_, {right + gap, line, limit, line + row});
        ShowWindow(source_counts_, show ? SW_SHOWNA : SW_HIDE);
    }
    area.top = commands + row + u(5);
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
        place(merge_paragraphs_, {area.right - actions - merge, line, area.right - actions, line + row});
        place(read_source_, {area.right - actions + gap, line, area.right - row - gap, line + row});
        place(copy_source_part_, {area.right - row, line, area.right, line + row});
        if (translation_visible_) layout_translation(area, widths);
        else place(text_, area);
    }
}

} // namespace wsnip::win
