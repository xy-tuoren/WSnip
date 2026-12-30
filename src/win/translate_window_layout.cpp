#include "win/translate_window.hpp"

#include "win/language_picker.hpp"
#include "win/markdown_richedit.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"

#include <algorithm>
#include <richedit.h>

namespace wsnip::win {
namespace {
void place(HWND control, int x, int y, int width, int height) {
    SetWindowPos(control, nullptr, x, y, std::max(1, width), std::max(1, height), SWP_NOACTIVATE | SWP_NOZORDER);
}

int wrapped_height(HWND edit, int dpi) {
    if (!GetWindowTextLengthW(edit)) return 0;
    const int lines = static_cast<int>(SendMessageW(edit, EM_GETLINECOUNT, 0, 0));
    const int line = editor_line_height(edit);
    int height = lines * line;
    // RichEdit uses fallback fonts and mixed sizes. Measure wrapped line positions
    // relative to the first line so scrolling never changes the requested height.
    if (lines > 1 && height < dip(680, dpi) && is_result_richedit(edit)) {
        const auto y = [&](int number) {
            POINTL point{};
            const auto start = SendMessageW(edit, EM_LINEINDEX, number, 0);
            if (start >= 0) SendMessageW(edit, EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&point), start);
            return static_cast<int>(point.y);
        };
        const int first = y(0), last = y(lines - 1), previous = y(lines - 2);
        if (first <= previous && previous < last) height = last - first + std::max(line, last - previous);
    }
    return height + dip(8, dpi);
}
} // namespace

void TranslateWindow::install_tooltips() {
    tips_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                            0, 0, 0, 0, window_, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!tips_) return;
    // Query captions on demand, so that "Stop reading" and translated task names stay current.
    for (auto control : {settings_, history_button_, dark_appearance_, pin_.control(), dictionary_menu_, swap_languages_,
                         read_source_, read_result_, read_word_, hide_definition_, clear_, close_, paste_, split_names_, status_,
                         original_label_, definition_label_, pronunciation_, from_, to_, services_,
                         result_services_, comparison_services_}) {
        if (!control) continue;
        TOOLINFOW info{};
        info.cbSize = sizeof(info);
        info.hwnd = window_;
        info.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        info.uId = reinterpret_cast<UINT_PTR>(control);
        info.lpszText = LPSTR_TEXTCALLBACKW;
        SendMessageW(tips_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&info));
    }
}

int TranslateWindow::layout_header(int width, int edge, int height) {
    const auto u = [this](int n) { return dip(n, dpi_); };
    const auto gap = u(1);
    const int top = u(6) - page_offset_;
    int right = width - edge;
    for (auto control : {close_, pin_.control(), dark_appearance_, history_button_, settings_}) {
        if (!control) continue;
        right -= height;
        place(control, right, top, height, height);
        right -= gap;
    }

    // Preserve the wider first English caption even on the narrowest window.
    const auto dc = GetDC(window_);
    const auto old = dc && font_ ? SelectObject(dc, font_) : nullptr;
    int sum = 0;
    std::array<int, 4> captions{};
    for (size_t i = 0; i < captions.size(); ++i) {
        wchar_t name[32]{};
        const int length = GetWindowTextW(task_buttons_[i], name, static_cast<int>(std::size(name)));
        SIZE extent{};
        if (dc) GetTextExtentPoint32W(dc, name, length, &extent);
        sum += captions[i] = std::max(u(20), static_cast<int>(extent.cx));
    }
    if (old) SelectObject(dc, old);
    if (dc) ReleaseDC(window_, dc);
    const int room = std::min(sum + u(40), right - edge - u(6) - 3 * gap);
    const int padding = (room - sum) / 4;
    int x = edge;
    for (size_t i = 0; i < captions.size(); ++i) {
        const int size = std::max(u(25), captions[i] + padding);
        place(task_buttons_[i], x, top, size, height);
        x += size + gap;
    }
    task_track_ = {edge - u(3), top - u(2), x - gap + u(3), top + height + u(2)};
    return top + height + u(6);
}

int TranslateWindow::layout_languages(int width, int top, int edge, int height, int column) {
    const auto u = [this](int n) { return dip(n, dpi_); };
    const bool polish = task_ == TextTask::Polish;
    const bool compact = width < u(610);
    const bool named = !accessibility_ || high_contrast();
    const int gap = u(5);
    const int swap = compact && !named ? u(26) : u(114);
    const int source = combo_caption_width(from_, dpi_), target = combo_caption_width(to_, dpi_);
    const int service = service_row_ ? std::max(u(118), combo_caption_width(services_, dpi_)) : u(118);
    const int inline_space = width - 2 * u(12) - swap - 3 * gap;
    // MSAA supplies the three labels when the selectors share a row.
    // Keep explicit labels in high contrast and when that service is unavailable.
    const bool inline_service = !named && !polish &&
        (prefs_.chinese() || width >= u(460) || source + target + service <= inline_space);
    const int outer = compact || inline_service ? u(12) : edge;
    const int full = width - 2 * outer;
    const int selector_space = full - swap - 3 * gap;
    const int group = !inline_service ? (full - swap - 2 * gap) / 2
              : compact ? std::min(u(prefs_.chinese() ? 102 : 131), (selector_space - u(118)) / 2)
                        : selector_space / 3;
    int pair = 2 * group, first = group;
    if (inline_service) {
        if (service_row_) {
            // The two names need their combined width, not twice the longer
            // name. Leave the remainder for the selected service.
            const int minimum = std::min(source + target, selector_space - u(118));
            pair = std::max(minimum, std::min(pair, selector_space - service));
        }
        first = source_picker_width(pair, source, target, u(75));
    }
    const bool labels = named || (!compact && !inline_service);
    const bool above = labels && width < u(755);
    const int indent = labels && !above ? u(106) : 0;
    const int label_height = above ? u(20) : 0;
    const auto language = [&](HWND label, HWND combo, int x, int y, int size) {
        ShowWindow(label, labels ? SW_SHOWNA : SW_HIDE);
        if (labels) place(label, x, y, above ? size : indent - gap, above ? label_height : height);
        place(combo, x + indent, y + label_height, size - indent, u(252));
    };
    if (polish) {
        const int tone_gap = u(3);
        const int third = (column - 2 * tone_gap) / 3;
        const int side = prefs_.chinese() ? third : std::min(third, (column - u(95) - 2 * tone_gap) / 2);
        const int y = top + (compact ? 0 : label_height);
        for (int i = 0; i < static_cast<int>(tone_buttons_.size()); ++i)
            place(tone_buttons_[i], edge + i * (side + tone_gap), y,
                  i == 2 ? column - 2 * (side + tone_gap) : side, height);
        tone_track_ = {edge - u(3), y - u(2), edge + column + u(3), y + height + u(2)};
        if (compact) top += height + u(6);
        language(target_label_, to_, width - edge - column, top, column);
    } else {
        tone_track_ = {};
        language(source_label_, from_, outer, top, first);
        place(swap_languages_, outer + first + gap, top + label_height, swap, height);
        language(target_label_, to_, outer + first + swap + 2 * gap, top, pair - first);
    }
    const int next = top + label_height + height + u(6);
    const int service_x = inline_service ? outer + pair + swap + 3 * gap : outer + u(121);
    const int service_y = inline_service ? top : next;
    ShowWindow(service_label_, inline_service ? SW_HIDE : SW_SHOWNA);
    if (!inline_service) place(service_label_, outer, service_y, u(116), height);
    place(service_row_ ? services_ : configure_service_, service_x, service_y, width - outer - service_x,
          service_row_ ? u(238) : height);
    return inline_service ? next : next + height + u(6);
}

void TranslateWindow::layout_results(int left, int top, int width, int bottom) {
    const auto unit = [this](int n) { return dip(n, dpi_); };
    if (result_service_row_) {
        const int label_width = unit(107);
        place(result_service_label_, left, top, label_width - unit(4), unit(28));
        place(result_services_, left + label_width, top, width - label_width, unit(188));
        top += unit(32);
    }
    const int available = bottom - top;
    const bool compare = result_service_row_ && available >= unit(122);
    if (compare != comparison_visible_) {
        comparison_visible_ = compare;
        if (!compare && (GetFocus() == comparison_ || GetFocus() == comparison_services_)) SetFocus(result_services_);
        for (const auto control : {comparison_service_label_, comparison_services_, comparison_label_, comparison_})
            ShowWindow(control, compare ? SW_SHOWNA : SW_HIDE);
        if (compare && shown_comparison_ < responses_.size()) {
            render_markdown_to_edit(comparison_, responses_[shown_comparison_].text,
                                    window_theme(), dpi_);
        } else SetWindowTextW(comparison_, L"");
    }
    if (!compare) {
        place(translated_, left, top, width, available);
        return;
    }
    const int comparison_header = unit(54);
    const int first_height = (available - comparison_header) / 2;
    const int comparison_top = top + first_height + unit(5);
    const int comparison_label_width = unit(135);
    place(translated_, left, top, width, first_height);
    place(comparison_service_label_, left, comparison_top, comparison_label_width - unit(4), unit(28));
    place(comparison_services_, left + comparison_label_width, comparison_top, width - comparison_label_width, unit(188));
    place(comparison_label_, left, comparison_top + unit(28), width, unit(19));
    const int comparison_edit_top = top + first_height + comparison_header;
    place(comparison_, left, comparison_edit_top, width, bottom - comparison_edit_top);
}

int TranslateWindow::preferred_input_height() const {
    return std::clamp(wrapped_height(source_, dpi_), dip(38, dpi_), dip(130, dpi_));
}

void TranslateWindow::request_fit() {
    // Let the edit finish wrapping first. A burst of updates needs a single measurement.
    if (automatic_height_ && !closing_ && !composing_ && !fit_pending_ && window_)
        fit_pending_ = PostMessageW(window_, fit_content, 0, 0) != FALSE;
}

void TranslateWindow::layout(bool fit) {
    if (!close_ || IsIconic(window_) || laying_out_) return;
    // SetWindowPos and scrollbar changes can send WM_SIZE synchronously. Remeasure the client
    // after resizing, adding the scrollbar, and wrapping captions at the new width.
    laying_out_ = true;
    for (int pass = 0; pass < 5; ++pass) if (layout_page(fit && !composing_)) break;
    laying_out_ = false;
}

void TranslateWindow::scroll_to(int offset) {
    const int next = std::clamp(offset, 0, page_extent_);
    if (next == page_offset_) return;
    page_offset_ = next;
    SetScrollPos(window_, SB_VERT, next, TRUE);
    layout();
}

void TranslateWindow::reveal_focus() {
    if (!page_extent_ || laying_out_) return;
    auto control = GetFocus();
    while (control && control != window_ && GetParent(control) != window_) control = GetParent(control);
    RECT area{}, child{};
    if (!control || control == window_ || !GetClientRect(window_, &area) || !GetWindowRect(control, &child)) return;
    MapWindowPoints(nullptr, window_, reinterpret_cast<POINT*>(&child), 2);
    const int pad = dip(5, dpi_);
    if (child.top < pad) scroll_to(page_offset_ + child.top - pad);
    else if (child.bottom + pad > area.bottom) scroll_to(page_offset_ + child.bottom + pad - area.bottom);
}

bool TranslateWindow::layout_page(bool fit) {
    RECT area{};
    if (!GetClientRect(window_, &area) || area.right < 1 || area.bottom < 1) return true;
    const int w = area.right, page = area.bottom, h = page + page_extent_ - page_offset_;
    const auto u = [this](int n) { return dip(n, dpi_); };
    const int outer = u(12), pad = u(9), edge = outer + pad;
    const int height = u(25), spacing = u(2);
    const int full_width = w - 2 * edge;
    const bool vertical = w < u(610);
    const int column = vertical ? full_width : (full_width - u(28)) / 2;
    const int second = w - edge - column;
    const int language_top = layout_header(w, outer, height);
    if (tips_) SendMessageW(tips_, TTM_SETMAXTIPWIDTH, 0, u(350));
    const int panel_top = layout_languages(w, language_top, edge, height, column) + u(6);

    const int space = u(6);
    const int run_width = u(prefs_.chinese() ? 62 : 78);
    const int copy_width = u(prefs_.chinese() ? 90 : 123);
    const int replace_width = u(prefs_.chinese() ? 90 : 132);
    const int footer = h - u(7) - height;
    const int right_actions = w - outer - copy_width - run_width - 2 * space;
    const int replace_space = edit_target_ ? replace_width + space : 0;
    const int min_status = u(prefs_.chinese() ? 126 : 174);
    const bool two_rows = right_actions - replace_space - outer < min_status || choose_all_services_ ||
                          (selection_prompt_.active() && right_actions - replace_space - outer < u(260));
    const int status_top = footer - (two_rows ? height + u(3) : 0);
    const int status_left = outer;
    const int status_right = (two_rows ? w - outer : right_actions) - replace_space;
    const int card_end = status_top - u(11);
    const int tool_width = u(25), merge_width = u(prefs_.chinese() ? 72 : 86);
    const int split_width = vertical && !high_contrast() ? tool_width : u(prefs_.chinese() ? 86 : 110);
    const bool wrap = column < u(92) + merge_width + split_width + 4 * tool_width + 6 * spacing;
    const int heading = u(27), tool_row = wrap ? u(28) : 0;
    const int source_top = panel_top + heading + tool_row;
    const bool definition = !dictionary_word_.empty();
    const int source_min = heading + tool_row + u(definition ? 118 : 38);
    const int result_min = heading + u(result_service_row_ ? 74 : 42);
    const int between = vertical ? u(16) : 0;
    const int minimum = vertical ? source_min + between + result_min : std::max(source_min, result_min);
    const auto prompt = selection_prompt_.layout({edge, panel_top, w - edge, card_end},
        {status_left, status_top, status_right, status_top + height}, second, result_service_row_ || choose_all_services_,
        status_after_copy_.has_value(), dpi_, minimum);
    minimum_client_height_ = h + page_offset_ + (prompt.missing_height ? prompt.missing_height :
                                                panel_top + minimum - prompt.result_bottom);
    const int extent = std::max(0, minimum_client_height_ - page);
    const bool adaptive = vertical && automatic_height_ && !IsZoomed(window_);
    // Keep the input and glossary short. A long answer can then use all remaining space.
    fitted_input_height_ = adaptive ? preferred_input_height() : 0;
    const int glossary = adaptive && definition ? u(44) + std::clamp(wrapped_height(definition_, dpi_), u(36), u(82)) : 0;
    const int wanted_source = heading + tool_row + fitted_input_height_ + glossary;
    if (extent > 0 || (adaptive && fit)) {
        RECT bounds{};
        if (!IsZoomed(window_) && GetWindowRect(window_, &bounds)) {
            const auto frame = rect(bounds);
            const auto work = work_area(handle_point(frame, Handle::None));
            int new_height = std::min(frame.height() + extent, work.height());
            if (adaptive && fit && !work.empty()) {
                int output = std::max(wrapped_height(translated_, dpi_), u(45));
                if (result_service_row_) {
                    // The two result editors share their vertical space equally.
                    output = u(32) + u(54) + 2 * std::max(output, wrapped_height(comparison_, dpi_));
                }
                const int required = minimum_client_height_ + frame.height() - page;
                const int preferred = required + wanted_source - source_min + heading + output - result_min;
                const int limit = std::min(u(680), work.height() * 4 / 5);
                new_height = std::min(work.height(), std::max({u(minimum_height), required, std::min(preferred, limit)}));
            }
            if (new_height > 0 && new_height != frame.height()) {
                const int y = adaptive ? frame.top : frame.bottom - new_height;
                if (SetWindowPos(window_, nullptr, frame.left, std::clamp(y, work.top, work.bottom - new_height),
                                 frame.width(), new_height, SWP_NOACTIVATE | SWP_NOZORDER)) {
                    // A content-driven resize should never pass for a user-saved frame.
                    if (adaptive && placement_frame_ == frame && GetWindowRect(window_, &bounds))
                        placement_frame_ = rect(bounds);
                    if (GetClientRect(window_, &area) && area.bottom != page) return false;
                }
            }
        }
    }
    if (extent != page_extent_ || extent > 0) {
        // On short work areas keep each editor readable and scroll the whole page. Bring a
        // newly expanded disclosure into view before its one-time recommendation is recorded.
        const int previous = page_extent_;
        page_extent_ = extent;
        if (extent > previous && selection_prompt_.expanded()) page_offset_ = extent;
        page_offset_ = std::min(page_offset_, extent);
        SCROLLINFO info{sizeof(info), SIF_PAGE | SIF_RANGE | SIF_POS, 0, page + extent - 1,
                        static_cast<UINT>(page), page_offset_, 0};
        SetScrollInfo(window_, SB_VERT, &info, TRUE);
        if (previous != extent || (GetClientRect(window_, &area) && area.right != w)) return false;
    }

    int source_end = prompt.source_bottom;
    int result_top = panel_top;
    if (vertical) {
        const int room = prompt.result_bottom - panel_top - between;
        const int extra = std::max(0, room - source_min - result_min);
        // Extra room goes primarily to the translation. A dictionary entry always keeps its own line.
        const int source_height = adaptive ? std::clamp(wanted_source, source_min, source_min + extra)
                                           : source_min + extra * 2 / 5;
        source_end = panel_top + source_height;
        result_top = source_end + between;
    }
    const int source_right = edge + column;
    const int step = tool_width + spacing;
    const int clear_x = source_right - tool_width;
    const int paste_x = clear_x - step;
    const int read_x = paste_x - step;
    const int book_x = read_x - step;
    const int merge_x = wrap ? edge : book_x - 2 * spacing - merge_width - split_width;
    const int tools_y = wrap ? panel_top + heading : panel_top;
    place(original_label_, edge, panel_top, (wrap ? book_x : merge_x) - edge - spacing, height);
    place(merge_lines_, merge_x, tools_y, merge_width, height);
    place(split_names_, merge_x + merge_width + spacing, tools_y, split_width, height);
    place(dictionary_menu_, book_x, panel_top, tool_width, height);
    place(read_source_, read_x, panel_top, tool_width, height);
    place(paste_, paste_x, panel_top, tool_width, height);
    place(clear_, clear_x, panel_top, tool_width, height);
    place(translated_label_, second, result_top, column - tool_width - spacing, height);
    place(read_result_, second + column - tool_width, result_top, tool_width, height);

    const int content_height = source_end - source_top;
    const int source_height = !definition ? content_height :
        adaptive ? std::min(fitted_input_height_, content_height - u(80)) :
        std::clamp((content_height - u(44)) * 2 / 5, 1, u(125));
    place(source_, edge, source_top, column, source_height);
    update_editor_scrollbar(source_);
    definition_card_ = {};
    if (definition) {
        const int top = source_top + source_height + u(16);
        const int dismiss = high_contrast() ? u(112) : tool_width;
        const int speak = source_right - dismiss - step;
        definition_card_ = {edge - pad, top - u(4), source_right + pad, source_end + u(4)};
        const int available = speak - edge - spacing;
        int term_width = available;
        if (GetWindowTextLengthW(pronunciation_)) {
            SIZE size{};
            if (const auto dc = GetDC(definition_label_)) {
                const auto old = SelectObject(dc, heading_font_ ? heading_font_ : font_);
                GetTextExtentPoint32W(dc, dictionary_word_.data(), static_cast<int>(dictionary_word_.size()), &size);
                if (old) SelectObject(dc, old);
                ReleaseDC(definition_label_, dc);
            }
            term_width = std::min(size.cx ? static_cast<int>(size.cx) + u(4) : available / 2, available * 2 / 3);
            const int reading = edge + term_width + u(8);
            place(pronunciation_, reading, top, speak - spacing - reading, height);
        }
        place(definition_label_, edge, top, term_width, height);
        place(read_word_, speak, top, tool_width, height);
        place(hide_definition_, source_right - dismiss, top, dismiss, height);
        place(definition_, edge, top + u(28), column, source_end - top - u(28));
        update_editor_scrollbar(definition_);
    }
    layout_results(second, result_top + heading, column, prompt.result_bottom);

    left_card_ = {edge - pad, panel_top - u(4), edge + column + pad, source_top + source_height + u(4)};
    // An embedded disclosure shares the translation card background down to the footer.
    right_card_ = {second - pad, result_top - u(4), second + column + pad, prompt.source_bottom + u(4)};
    left_divider_y_ = source_top - u(2);
    right_divider_y_ = result_top + heading - u(2);
    footer_divider_y_ = status_top - u(5);
    place(copy_, w - outer - copy_width, footer, copy_width, height);
    place(translate_, right_actions + space, footer, run_width, height);
    if (edit_target_) place(replace_, status_right + space, status_top, replace_width, height);
    place(status_, prompt.status_left, status_top, status_right - prompt.status_left, height);
    ShowWindow(status_, prompt.status_left >= status_right ? SW_HIDE : SW_SHOWNA);
    // WS_CLIPCHILDREN excludes the native labels from parent invalidation. After a row
    // wraps, preserved pixels can contain the old baseline or a clipped caption.
    RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    return true;
}

void TranslateWindow::paint_chrome(HDC dc) {
    RECT client{};
    GetClientRect(window_, &client);
    const auto theme = window_theme();
    FillRect(dc, &client, panel_ ? panel_ : GetSysColorBrush(COLOR_WINDOW));
    if (theme.contrast) { selection_prompt_.paint(dc, theme, ui_painter_); return; }
    if (!task_track_.empty())
        draw_themed_segmented_track(dc, native(task_track_), 8.5f, theme, dpi_, theme.canvas_bg, &ui_painter_);
    if (!tone_track_.empty())
        draw_themed_segmented_track(dc, native(tone_track_), 8.5f, theme, dpi_, theme.canvas_bg, &ui_painter_);
    const auto card = [&](Rect bounds, int divider) {
        if (bounds.empty()) return;
        draw_themed_card(dc, native(bounds), 10.0f, theme, dpi_, theme.canvas_bg, &ui_painter_, true);
        if (!divider || divider <= bounds.top + dip(4, dpi_) || divider >= bounds.bottom - dip(4, dpi_)) return;
        const RECT line{bounds.left + dip(8, dpi_), divider, bounds.right - dip(8, dpi_), divider + 1};
        draw_theme_divider(dc, line, theme, theme.card_bg);
    };
    card(left_card_, left_divider_y_);
    card(definition_card_, 0);
    card(right_card_, right_divider_y_);
    selection_prompt_.paint(dc, theme, ui_painter_);
    if (footer_divider_y_ > 0 && footer_divider_y_ < client.bottom) {
        const RECT line{dip(14, dpi_), footer_divider_y_, client.right - dip(14, dpi_), footer_divider_y_ + 1};
        draw_theme_divider(dc, line, theme, theme.canvas_bg);
    }
}

} // namespace wsnip::win
