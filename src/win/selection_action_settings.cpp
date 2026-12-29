#include "win/selection_action_settings.hpp"

#include "win/screen.hpp"
#include "win/selection_view.hpp"
#include "win/ui_theme.hpp"

#include <commctrl.h>

#include <algorithm>
#include <array>
#include <utility>
#include <vector>

namespace wsnip::win {
namespace {

constexpr auto dialog_class = L"WSnip.SelectionActionSettings";
constexpr int list_id = 101;
constexpr int move_up_id = 102;
constexpr int move_down_id = 103;
constexpr int reset_id = 104;
constexpr int engine_id = 105;
constexpr int position_id = 106;
constexpr int compact_id = 107;

struct ActionRow {
    SelectionActionKind kind;
    bool enabled{};
};

struct ActionDialogState {
    explicit ActionDialogState(Preferences& p) : prefs(p) {}
    Preferences& prefs;
    HWND window{};
    HWND list{};
    HWND move_up{};
    HWND move_down{};
    HWND reset{};
    HWND engine_label{};
    HWND engine{};
    HWND position_label{};
    HWND position{};
    HWND compact{};
    HWND hint{};
    HWND ok{};
    HWND cancel{};
    HFONT font{};
    HBRUSH bg_brush{};
    UiControlPainter ui_painter;
    RECT list_card{};
    COLORREF bg_color{};
    COLORREF ink_color{};
    bool custom_theme{};
    bool populating{};
    bool done{};
    bool accepted{};
    int dpi{96};
    std::vector<ActionRow> rows;
    SelectionSearchEngine chosen_engine{SelectionSearchEngine::Bing};
    SelectionBubblePosition chosen_position{SelectionBubblePosition::Above};
    bool chosen_compact{};

    ~ActionDialogState() {
        if (font) DeleteObject(font);
        if (bg_brush) DeleteObject(bg_brush);
    }

    int u(int v) const { return dip(v, dpi); }

    void load_from(std::span<const SelectionActionKind> enabled, SelectionSearchEngine eng,
                   SelectionBubblePosition pos, bool compact_mode) {
        rows.clear();
        const auto ordered = full_selection_action_order(enabled);
        for (const auto kind : ordered) {
            const bool is_on = std::ranges::find(enabled, kind) != enabled.end();
            rows.push_back({kind, is_on});
        }
        chosen_engine = eng;
        chosen_position = pos;
        chosen_compact = compact_mode;
    }

    void sync_list(int select_index = -1) {
        populating = true;
        ListView_DeleteAllItems(list);
        const bool zh = prefs.chinese();
        for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
            const auto kind = rows[static_cast<size_t>(i)].kind;
            auto text = selection_action_title(kind, zh);
            if (selection_action_is_context_only(kind)) {
                text += zh ? L"（匹配时自动出现）" : L" (shown on match)";
            } else if (kind == SelectionActionKind::Copy) {
                text += zh ? L"（Alt 追加 · Shift 单行）" : L" (Alt append · Shift one line)";
            }
            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = i;
            item.pszText = text.data();
            ListView_InsertItem(list, &item);
            ListView_SetCheckState(list, i, rows[static_cast<size_t>(i)].enabled ? TRUE : FALSE);
        }
        if (select_index >= 0 && select_index < static_cast<int>(rows.size())) {
            ListView_SetItemState(list, select_index, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_EnsureVisible(list, select_index, FALSE);
        }
        populating = false;
        update_buttons();
    }

    int selected_row() const {
        return ListView_GetNextItem(list, -1, LVNI_SELECTED);
    }

    void update_buttons() const {
        const int sel = selected_row();
        EnableWindow(move_up, sel > 0);
        EnableWindow(move_down, sel >= 0 && sel + 1 < static_cast<int>(rows.size()));
    }

    void move_selected(int delta) {
        const int sel = selected_row();
        const int target = sel + delta;
        if (sel < 0 || target < 0 || target >= static_cast<int>(rows.size())) return;
        std::swap(rows[static_cast<size_t>(sel)], rows[static_cast<size_t>(target)]);
        sync_list(target);
        SetFocus(list);
    }

    bool any_enabled() const {
        return std::ranges::any_of(rows, [](const ActionRow& row) { return row.enabled; });
    }

    void save_and_close() {
        std::vector<SelectionActionKind> enabled;
        for (const auto& row : rows) {
            if (row.enabled) enabled.push_back(row.kind);
        }
        if (enabled.empty()) enabled = default_selection_actions();
        prefs.selection_actions = sanitize_selection_actions(enabled);
        const auto sel = static_cast<int>(SendMessageW(engine, CB_GETCURSEL, 0, 0));
        if (sel >= 0 && sel < static_cast<int>(SelectionSearchEngine::Count)) {
            prefs.selection_search_engine = static_cast<SelectionSearchEngine>(sel);
        }
        const auto pos_sel = static_cast<int>(SendMessageW(position, CB_GETCURSEL, 0, 0));
        if (pos_sel == 0 || pos_sel == 1) {
            prefs.selection_bubble_position = static_cast<SelectionBubblePosition>(pos_sel);
        }
        prefs.selection_bubble_compact = SendMessageW(compact, BM_GETCHECK, 0, 0) == BST_CHECKED;
        accepted = true;
        done = true;
        DestroyWindow(window);
    }

    void apply_theme() {
        apply_window_chrome(window, prefs.appearance, prefs.surface_style, SurfaceRole::Window);
        if (engine) install_modern_combo_subclass(engine, prefs.appearance, prefs.surface_style, false);
        if (position) install_modern_combo_subclass(position, prefs.appearance, prefs.surface_style, false);
        if (list) apply_dark_scrollbars(list, prefs.appearance, prefs.surface_style);
        const auto theme = UiTheme::load(prefs.appearance, prefs.surface_style);
        custom_theme = !theme.contrast;
        if (bg_brush) { DeleteObject(bg_brush); bg_brush = nullptr; }
        if (custom_theme) {
            bg_color = to_colorref(theme.canvas_bg);
            ink_color = to_colorref(theme.ink_primary);
            bg_brush = CreateSolidBrush(bg_color);
            const COLORREF list_bg = to_colorref(theme.card_bg);
            ListView_SetBkColor(list, list_bg);
            ListView_SetTextBkColor(list, list_bg);
            ListView_SetTextColor(list, ink_color);
        } else {
            ListView_SetBkColor(list, GetSysColor(COLOR_WINDOW));
            ListView_SetTextBkColor(list, GetSysColor(COLOR_WINDOW));
            ListView_SetTextColor(list, GetSysColor(COLOR_WINDOWTEXT));
        }
        InvalidateRect(window, nullptr, TRUE);
    }
};

LRESULT CALLBACK dialog_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* state = static_cast<ActionDialogState*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        state->window = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
    }
    auto* state = reinterpret_cast<ActionDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!state) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
    case WM_CTLCOLORDLG:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        if (state->custom_theme && state->bg_brush) {
            const auto dc = reinterpret_cast<HDC>(wp);
            SetTextColor(dc, state->ink_color);
            SetBkColor(dc, state->bg_color);
            return reinterpret_cast<INT_PTR>(state->bg_brush);
        }
        break;
    case WM_ERASEBKGND:
        if (state->custom_theme && state->bg_brush) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            FillRect(reinterpret_cast<HDC>(wp), &rc, state->bg_brush);
            return 1;
        }
        break;
    case WM_PAINT:
        if (state->custom_theme && state->list_card.right > state->list_card.left) {
            PAINTSTRUCT ps{};
            const HDC dc = BeginPaint(hwnd, &ps);
            if (dc) {
                if (state->bg_brush) FillRect(dc, &ps.rcPaint, state->bg_brush);
                const auto theme = UiTheme::load(state->prefs.appearance, state->prefs.surface_style);
                draw_themed_card(dc, state->list_card, 8.0f, theme, state->dpi, theme.canvas_bg, &state->ui_painter, false);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        break;
    case WM_NOTIFY: {
        const auto* hdr = reinterpret_cast<const NMHDR*>(lp);
        if (hdr && hdr->code == NM_CUSTOMDRAW && state->custom_theme) {
            if (hdr->hwndFrom == state->list) {
                const auto& lv = *reinterpret_cast<const NMLVCUSTOMDRAW*>(lp);
                if (lv.nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
                if (lv.nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                    const int idx = static_cast<int>(lv.nmcd.dwItemSpec);
                    if (idx >= 0 && idx < static_cast<int>(state->rows.size())) {
                        RECT rc{};
                        if (ListView_GetItemRect(state->list, idx, &rc, LVIR_BOUNDS)) {
                            const auto theme = UiTheme::load(state->prefs.appearance, state->prefs.surface_style);
                            const float scale = state->dpi / 96.0f;
                            const bool selected = ListView_GetItemState(state->list, idx, LVIS_SELECTED) != 0;
                            const bool checked = state->rows[static_cast<size_t>(idx)].enabled;
                            const HDC dc = lv.nmcd.hdc;
                            if (auto* target = state->ui_painter.begin(dc, rc)) {
                                target->Clear(theme.card_bg);
                                auto* br = state->ui_painter.brush(theme.card_bg);
                                const float w = static_cast<float>(rc.right - rc.left);
                                const float h = static_cast<float>(rc.bottom - rc.top);
                                if (selected) {
                                    const float cr = 5.5f * scale;
                                    const D2D1_RECT_F pill = D2D1::RectF(2.0f * scale, 1.0f * scale, w - 2.0f * scale, h - 1.0f * scale);
                                    br->SetColor(theme.active_soft_fill);
                                    target->FillRoundedRectangle(D2D1::RoundedRect(pill, cr, cr), br);
                                    br->SetColor(theme.accent);
                                    target->DrawRoundedRectangle(D2D1::RoundedRect(pill, cr, cr), br, std::max(1.0f, 1.0f * scale));
                                }
                                // Antialiased rounded checkbox aligned with ListView's native state-image hit rect.
                                const float cb = 15.0f * scale;
                                const float cb_x = 5.0f * scale;
                                const float cb_y = (h - cb) * 0.5f;
                                const D2D1_RECT_F cb_r = D2D1::RectF(cb_x, cb_y, cb_x + cb, cb_y + cb);
                                const float cb_cr = 4.0f * scale;
                                if (checked) {
                                    br->SetColor(theme.accent);
                                    target->FillRoundedRectangle(D2D1::RoundedRect(cb_r, cb_cr, cb_cr), br);
                                    const float pad_i = 3.0f * scale;
                                    draw_ui_glyph(*target, br, state->ui_painter.round_stroke(), UiGlyph::Check,
                                                  D2D1::RectF(cb_r.left + pad_i, cb_r.top + pad_i, cb_r.right - pad_i, cb_r.bottom - pad_i),
                                                  theme.on_accent, std::max(1.5f, 1.6f * scale));
                                } else {
                                    br->SetColor(theme.input_bg);
                                    target->FillRoundedRectangle(D2D1::RoundedRect(cb_r, cb_cr, cb_cr), br);
                                    br->SetColor(theme.border_strong);
                                    target->DrawRoundedRectangle(D2D1::RoundedRect(cb_r, cb_cr, cb_cr), br, std::max(1.0f, 1.1f * scale));
                                }
                                state->ui_painter.end();
                            }
                            const int saved = SaveDC(dc);
                            if (state->font) SelectObject(dc, state->font);
                            SetBkMode(dc, TRANSPARENT);
                            const bool zh = state->prefs.chinese();
                            const auto kind = state->rows[static_cast<size_t>(idx)].kind;
                            const std::wstring title = selection_action_title(kind, zh);
                            RECT text_rc{rc.left + state->u(27), rc.top, rc.right - state->u(6), rc.bottom};
                            SetTextColor(dc, to_colorref(theme.ink_primary));
                            DrawTextW(dc, title.c_str(), static_cast<int>(title.size()), &text_rc,
                                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                            std::wstring suffix;
                            if (selection_action_is_context_only(kind)) {
                                suffix = zh ? L"（匹配时自动出现）" : L" (shown on match)";
                            } else if (kind == SelectionActionKind::Copy) {
                                suffix = zh ? L"（Alt 追加 · Shift 单行）" : L" (Alt append · Shift one line)";
                            }
                            if (!suffix.empty()) {
                                RECT measure{};
                                DrawTextW(dc, title.c_str(), static_cast<int>(title.size()), &measure,
                                          DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
                                RECT suf_rc{text_rc.left + (measure.right - measure.left), rc.top, text_rc.right, rc.bottom};
                                SetTextColor(dc, to_colorref(theme.ink_secondary));
                                DrawTextW(dc, suffix.c_str(), static_cast<int>(suffix.size()), &suf_rc,
                                          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
                            }
                            RestoreDC(dc, saved);
                            return CDRF_SKIPDEFAULT;
                        }
                    }
                }
            }
            const auto& draw = *reinterpret_cast<const NMCUSTOMDRAW*>(lp);
            if (draw.dwDrawStage == CDDS_PREPAINT && hdr->hwndFrom != state->list) {
                const auto theme = UiTheme::load(state->prefs.appearance, state->prefs.surface_style);
                const bool primary = hdr->idFrom == IDOK;
                UiGlyph glyph = UiGlyph::None;
                if (hdr->idFrom == move_up_id) glyph = UiGlyph::ArrowUp;
                else if (hdr->idFrom == move_down_id) glyph = UiGlyph::ArrowDown;
                else if (hdr->idFrom == reset_id) glyph = UiGlyph::Reset;
                else if (hdr->idFrom == IDOK) glyph = UiGlyph::Check;
                if (draw_themed_button_cd(draw, state->font, theme, state->dpi, theme.canvas_bg, primary, false, glyph, &state->ui_painter))
                    return CDRF_SKIPDEFAULT;
            }
        }
        if (hdr && hdr->idFrom == list_id && hdr->code == LVN_ITEMCHANGED) {
            const auto* change = reinterpret_cast<const NMLISTVIEW*>(lp);
            if (!state->populating && change->iItem >= 0 && change->iItem < static_cast<int>(state->rows.size())) {
                const UINT old_state = (change->uOldState & LVIS_STATEIMAGEMASK) >> 12;
                const UINT new_state = (change->uNewState & LVIS_STATEIMAGEMASK) >> 12;
                if (old_state != new_state && (new_state == 1 || new_state == 2)) {
                    const bool want = new_state == 2;
                    state->rows[static_cast<size_t>(change->iItem)].enabled = want;
                    if (!want && !state->any_enabled()) {
                        // Always keep at least one action enabled.
                        state->rows[static_cast<size_t>(change->iItem)].enabled = true;
                        state->populating = true;
                        ListView_SetCheckState(state->list, change->iItem, TRUE);
                        state->populating = false;
                    }
                }
            }
            state->update_buttons();
        }
        break;
    }
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        const int code = HIWORD(wp);
        if (code == BN_CLICKED) {
            if (id == move_up_id) { state->move_selected(-1); return 0; }
            if (id == move_down_id) { state->move_selected(1); return 0; }
            if (id == reset_id) {
                state->load_from(default_selection_actions(), SelectionSearchEngine::Bing,
                                 SelectionBubblePosition::Above, false);
                state->sync_list(0);
                SendMessageW(state->engine, CB_SETCURSEL, static_cast<WPARAM>(SelectionSearchEngine::Bing), 0);
                SendMessageW(state->position, CB_SETCURSEL, static_cast<WPARAM>(SelectionBubblePosition::Above), 0);
                SendMessageW(state->compact, BM_SETCHECK, BST_UNCHECKED, 0);
                return 0;
            }
            if (id == IDOK) { state->save_and_close(); return 0; }
            if (id == IDCANCEL) { state->done = true; DestroyWindow(hwnd); return 0; }
        }
        break;
    }
    case WM_CLOSE:
        state->done = true;
        DestroyWindow(hwnd);
        return 0;
    case WM_NCDESTROY:
        state->window = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

std::wstring selection_action_title(SelectionActionKind kind, bool chinese) {
    switch (kind) {
    case SelectionActionKind::OpenLink: return chinese ? L"打开链接" : L"Open link";
    case SelectionActionKind::OpenPath: return chinese ? L"打开路径" : L"Open path";
    case SelectionActionKind::Translate: return chinese ? L"翻译" : L"Translate";
    case SelectionActionKind::Copy: return chinese ? L"复制" : L"Copy";
    case SelectionActionKind::Search: return chinese ? L"搜索" : L"Search";
    case SelectionActionKind::Pin: return chinese ? L"贴图" : L"Pin";
    case SelectionActionKind::Polish: return chinese ? L"润色" : L"Polish";
    case SelectionActionKind::Explain: return chinese ? L"解释" : L"Explain";
    case SelectionActionKind::Speak: return chinese ? L"朗读" : L"Read aloud";
    case SelectionActionKind::Shelf: return chinese ? L"加入暂存架" : L"Add to shelf";
    default: return {};
    }
}

std::wstring selection_search_engine_title(SelectionSearchEngine engine, bool chinese) {
    switch (engine) {
    case SelectionSearchEngine::Bing: return L"Bing";
    case SelectionSearchEngine::Google: return L"Google";
    case SelectionSearchEngine::Baidu: return chinese ? L"百度" : L"Baidu";
    default: return L"Bing";
    }
}

std::wstring resolved_action_title(const SelectionResolvedAction& action, bool chinese) {
    switch (action.kind) {
    case ResolvedActionKind::OpenUrl: return chinese ? L"打开链接" : L"Open link";
    case ResolvedActionKind::OpenFile: return chinese ? L"打开文件" : L"Open file";
    case ResolvedActionKind::OpenDirectory: return chinese ? L"打开文件夹" : L"Open folder";
    case ResolvedActionKind::RevealInExplorer: return chinese ? L"在资源管理器中显示" : L"Reveal in Explorer";
    case ResolvedActionKind::PinImageFile: return chinese ? L"贴图预览" : L"Pin image";
    case ResolvedActionKind::PinColor: return chinese ? L"贴色卡" : L"Pin color card";
    case ResolvedActionKind::Standard: return selection_action_title(action.standard, chinese);
    case ResolvedActionKind::CopyMenu: return chinese ? L"更多复制方式" : L"More copy options";
    }
    return {};
}

bool edit_selection_actions(HWND owner, Preferences& prefs) {
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.hInstance = instance;
    cls.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    cls.lpfnWndProc = dialog_proc;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.lpszClassName = dialog_class;
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    ActionDialogState state{prefs};
    state.load_from(prefs.selection_actions, prefs.selection_search_engine,
                    prefs.selection_bubble_position, prefs.selection_bubble_compact);

    const Point anchor = [&] {
        RECT r{};
        if (owner && GetWindowRect(owner, &r)) return Point{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
        return screen_cursor();
    }();
    state.dpi = monitor_dpi(anchor);
    const auto u = [&](int v) { return dip(v, state.dpi); };

    const int client_w = u(440);
    const int client_h = u(454);
    RECT window_rc{0, 0, client_w, client_h};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    const DWORD ex_style = WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT;
    AdjustWindowRectExForDpi(&window_rc, style, FALSE, ex_style, static_cast<UINT>(state.dpi));
    const int total_w = window_rc.right - window_rc.left;
    const int total_h = window_rc.bottom - window_rc.top;
    const auto area = work_area(anchor);
    const int x = std::clamp(anchor.x - total_w / 2, area.left, std::max(area.left, area.right - total_w));
    const int y = std::clamp(anchor.y - total_h / 2, area.top, std::max(area.top, area.bottom - total_h));

    const bool zh = prefs.chinese();
    HWND hwnd = CreateWindowExW(ex_style, dialog_class,
        prefs.label(L"自定义划词动作", L"Customize selection actions"),
        style, x, y, total_w, total_h, owner, nullptr, instance, &state);
    if (!hwnd) return false;

    state.font = CreateFontW(-u(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, ui_font_family(zh));
    const auto make = [&](const wchar_t* cls_name, const wchar_t* text, int cx, int cy, int cw, int ch,
                          DWORD child_style, int id = 0) {
        HWND ctrl = CreateWindowExW(0, cls_name, text, WS_CHILD | WS_VISIBLE | child_style,
            cx, cy, cw, ch, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
        if (ctrl && state.font) SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(state.font), FALSE);
        return ctrl;
    };

    const int pad = u(16);
    const int list_w = u(286);
    const int list_h = u(252);
    const int card_inset = u(4);
    state.list_card = RECT{pad, u(40), pad + list_w, u(40) + list_h};
    state.hint = make(L"STATIC",
        prefs.label(L"勾选要显示的动作，并用右侧按钮调整顺序。", L"Check actions to show and reorder them with the buttons."),
        pad, u(12), client_w - pad * 2, u(22), SS_LEFT | SS_CENTERIMAGE);

    const bool high_contrast = UiTheme::load(prefs.appearance, prefs.surface_style).contrast;
    state.list = CreateWindowExW(high_contrast ? WS_EX_CLIENTEDGE : 0, WC_LISTVIEWW,
        prefs.label(L"划词动作列表", L"Selection actions"),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOCOLUMNHEADER,
        pad + (high_contrast ? 0 : card_inset), u(40) + (high_contrast ? 0 : card_inset),
        list_w - (high_contrast ? 0 : card_inset * 2), list_h - (high_contrast ? 0 : card_inset * 2),
        hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(list_id)), instance, nullptr);
    if (!state.list) { DestroyWindow(hwnd); return false; }
    if (state.font) SendMessageW(state.list, WM_SETFONT, reinterpret_cast<WPARAM>(state.font), FALSE);
    ListView_SetExtendedListViewStyle(state.list, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    LVCOLUMNW col{};
    col.mask = LVCF_WIDTH;
    col.cx = list_w - (high_contrast ? u(26) : card_inset * 2 + u(2));
    ListView_InsertColumn(state.list, 0, &col);

    const int btn_x = pad + list_w + u(10);
    const int btn_w = client_w - btn_x - pad;
    const int btn_h = u(28);
    state.move_up = make(L"BUTTON", prefs.label(L"上移", L"Move up"), btn_x, u(40), btn_w, btn_h, WS_TABSTOP, move_up_id);
    state.move_down = make(L"BUTTON", prefs.label(L"下移", L"Move down"), btn_x, u(76), btn_w, btn_h, WS_TABSTOP, move_down_id);
    state.reset = make(L"BUTTON", prefs.label(L"恢复默认", L"Reset"), btn_x, u(124), btn_w, btn_h, WS_TABSTOP, reset_id);

    const int engine_y = u(304);
    state.engine_label = make(L"STATIC", prefs.label(L"搜索使用引擎", L"Search engine"),
                              pad, engine_y, u(110), u(26), SS_LEFT | SS_CENTERIMAGE);
    state.engine = make(WC_COMBOBOXW, L"", pad + u(114), engine_y, u(172), u(120),
                        CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, engine_id);
    for (int i = 0; i < static_cast<int>(SelectionSearchEngine::Count); ++i) {
        const auto title = selection_search_engine_title(static_cast<SelectionSearchEngine>(i), zh);
        SendMessageW(state.engine, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(title.c_str()));
    }
    SendMessageW(state.engine, CB_SETCURSEL, static_cast<WPARAM>(state.chosen_engine), 0);

    const int pos_y = u(338);
    state.position_label = make(L"STATIC", prefs.label(L"工具条位置", L"Bar position"),
                                pad, pos_y, u(110), u(26), SS_LEFT | SS_CENTERIMAGE);
    state.position = make(WC_COMBOBOXW, L"", pad + u(114), pos_y, u(172), u(100),
                          CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, position_id);
    SendMessageW(state.position, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(prefs.label(L"选区上方", L"Above selection")));
    SendMessageW(state.position, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(prefs.label(L"选区下方", L"Below selection")));
    SendMessageW(state.position, CB_SETCURSEL, static_cast<WPARAM>(state.chosen_position), 0);

    const int compact_y = u(372);
    state.compact = make(L"BUTTON",
                         prefs.label(L"工具条折叠为小图标（悬停或双击 Ctrl 展开）",
                                     L"Collapse bar to compact icon (hover or double-Ctrl)"),
                         pad, compact_y, client_w - pad * 2, u(26), BS_AUTOCHECKBOX | WS_TABSTOP, compact_id);
    SendMessageW(state.compact, BM_SETCHECK, state.chosen_compact ? BST_CHECKED : BST_UNCHECKED, 0);

    const int footer_y = client_h - u(42);
    const int ok_w = u(82);
    state.ok = make(L"BUTTON", prefs.label(L"保存", L"Save"), client_w - pad - ok_w * 2 - u(8), footer_y, ok_w, btn_h,
                    WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK);
    state.cancel = make(L"BUTTON", prefs.label(L"取消", L"Cancel"), client_w - pad - ok_w, footer_y, ok_w, btn_h,
                        WS_TABSTOP, IDCANCEL);

    state.apply_theme();
    state.sync_list(0);

    const bool owner_was_enabled = owner && IsWindowEnabled(owner);
    if (owner_was_enabled) EnableWindow(owner, FALSE);
    ShowWindow(hwnd, SW_SHOWNORMAL);
    SetForegroundWindow(hwnd);
    SetFocus(state.list);

    MSG msg{};
    BOOL ret{};
    while (!state.done && (ret = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        if (state.window && IsDialogMessageW(state.window, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (ret == 0) PostQuitMessage(static_cast<int>(msg.wParam));
    if (state.window) DestroyWindow(state.window);

    if (owner_was_enabled && IsWindow(owner)) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
    return state.accepted;
}

} // namespace wsnip::win
