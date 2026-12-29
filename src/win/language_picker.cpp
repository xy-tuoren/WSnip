#include "win/language_picker.hpp"
#include "win/translation_direction.hpp"
#include "wsnip_ids.h"

#include <commctrl.h>
#include <algorithm>
#include <memory>

namespace wsnip::win {
namespace {
constexpr int search_action = -2, custom_item = -3;
constexpr UINT open_search = WM_APP + 144;
constexpr UINT_PTR subclass_id = 1;
constexpr int query_limit = translation_style_limit;

struct Search {
    bool chinese;
    int current;
    bool allow_style;
    std::wstring initial, query;
    std::optional<LanguagePick> choice;
    int exact{-1};
};

bool contains(std::wstring_view name, std::wstring_view query) {
    return !name.empty() && FindStringOrdinal(FIND_FROMSTART, name.data(), static_cast<int>(name.size()),
        query.data(), static_cast<int>(query.size()), TRUE) >= 0;
}

void filter(HWND dialog, Search& state) {
    wchar_t buffer[query_limit + 1]{};
    const auto length = GetDlgItemTextW(dialog, IDC_PICKER_SEARCH, buffer, static_cast<int>(std::size(buffer)));
    std::wstring_view query(buffer, length);
    const auto first = query.find_first_not_of(L" \t\r\n");
    query = first == query.npos ? std::wstring_view{} : query.substr(first, query.find_last_not_of(L" \t\r\n") - first + 1);
    state.query.assign(query);
    state.exact = -1;
    const auto equals = [&](std::wstring_view name) {
        return !query.empty() && name.size() == query.size() && CompareStringOrdinal(query.data(), static_cast<int>(query.size()),
            name.data(), static_cast<int>(name.size()), TRUE) == CSTR_EQUAL;
    };
    const auto list = GetDlgItem(dialog, IDC_PICKER_LIST);
    SendMessageW(list, WM_SETREDRAW, FALSE, 0);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    LRESULT selected = 0;
    for (int i = 0; i < automatic_translation_target; ++i) {
        const auto& language = translation_languages[i];
        const std::string_view code = language.codes.standard;
        const std::wstring tag(code.begin(), code.end());
        std::wstring_view native(language.native);
        std::wstring_view alias;
        if (code == "lzh") alias = L"wyw";
        else if (code == "fil") alias = L"tl";
        else if (code == "jv") alias = L"jw";
        const bool exact = equals(tag) || equals(language.tag) || equals(alias) || equals(language.zh) || equals(language.en) || equals(native);
        if (!exact && !query.empty() && !contains(tag, query) && !contains(language.zh, query) && !contains(language.en, query) &&
            !contains(native, query) && !contains(language.tag, query) && !contains(alias, query)) continue;
        if (exact) state.exact = i;
        std::wstring label = state.chinese ? language.zh : language.en;
        if (!native.empty() && native != label) label += L"  ·  " + std::wstring(native);
        label += L"  (" + tag + L")";
        const auto row = SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
        if (row < 0) continue;
        SendMessageW(list, LB_SETITEMDATA, row, i);
        if (exact || (query.empty() && i == state.current)) selected = row;
    }
    const bool any = SendMessageW(list, LB_GETCOUNT, 0, 0) > 0;
    if (any) SendMessageW(list, LB_SETCURSEL, selected, 0);
    std::wstring description = any ? (state.chinese ? L"语种" : L"Languages") : (state.chinese ? L"没有匹配的语种" : L"No matching languages");
    if (!any && state.allow_style && valid_translation_style(query)) {
        const auto& base = translation_languages[language_for_style(query)];
        description = state.chinese ? std::wstring(L"普通翻译服务将使用") + base.zh : std::wstring(L"Standard translation services will use ") + base.en;
    }
    SetDlgItemTextW(dialog, IDC_PICKER_LIST_LABEL, description.c_str());
    EnableWindow(GetDlgItem(dialog, IDOK), any);
    if (state.allow_style) {
        const bool custom = valid_translation_style(query);
        EnableWindow(GetDlgItem(dialog, IDC_PICKER_CUSTOM), custom);
        SendMessageW(dialog, DM_SETDEFID, !any && custom ? IDC_PICKER_CUSTOM : IDOK, 0);
    }
    SendMessageW(list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(list, nullptr, TRUE);
}

INT_PTR CALLBACK search_proc(HWND dialog, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_INITDIALOG) SetWindowLongPtrW(dialog, DWLP_USER, lp);
    auto* state = reinterpret_cast<Search*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!state) return FALSE;
    try {
        if (msg == WM_INITDIALOG) {
            SetWindowTextW(dialog, state->chinese ? L"搜索翻译语种" : L"Search translation languages");
            SetDlgItemTextW(dialog, IDC_PICKER_SEARCH_LABEL, state->chinese ? L"搜索名称或语言代码" : L"Search by name or language code");
            SetDlgItemTextW(dialog, IDOK, state->chinese ? L"选择" : L"Select");
            SetDlgItemTextW(dialog, IDCANCEL, state->chinese ? L"取消" : L"Cancel");
            if (state->allow_style) {
                SetDlgItemTextW(dialog, IDC_PICKER_SEARCH_LABEL, state->chinese ? L"搜索语种或输入翻译风格" : L"Search languages or enter a translation style");
                SetDlgItemTextW(dialog, IDC_PICKER_CUSTOM, state->chinese ? L"使用自定义目标" : L"Use as custom target");
                ShowWindow(GetDlgItem(dialog, IDC_PICKER_CUSTOM), SW_SHOW);
            }
            SendDlgItemMessageW(dialog, IDC_PICKER_SEARCH, EM_SETLIMITTEXT, query_limit, 0);
            if (!state->initial.empty()) {
                SetDlgItemTextW(dialog, IDC_PICKER_SEARCH, state->initial.c_str());
                SendDlgItemMessageW(dialog, IDC_PICKER_SEARCH, EM_SETSEL, 0, -1);
            }
            filter(dialog, *state);
            SetFocus(GetDlgItem(dialog, IDC_PICKER_SEARCH));
            return FALSE;
        }
        if (msg == WM_CLOSE || (msg == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        }
        if (msg != WM_COMMAND) return FALSE;
        if (LOWORD(wp) == IDC_PICKER_SEARCH && HIWORD(wp) == EN_CHANGE) {
            filter(dialog, *state);
            return TRUE;
        }
        if (LOWORD(wp) == IDC_PICKER_CUSTOM && state->allow_style && valid_translation_style(state->query)) {
            if (state->exact >= 0) state->choice = LanguagePick{state->exact};
            else state->choice = LanguagePick{language_for_style(state->query), state->query};
            EndDialog(dialog, IDOK);
            return TRUE;
        }
        if (LOWORD(wp) == IDOK || (LOWORD(wp) == IDC_PICKER_LIST && HIWORD(wp) == LBN_DBLCLK)) {
            const auto row = SendDlgItemMessageW(dialog, IDC_PICKER_LIST, LB_GETCURSEL, 0, 0);
            if (row != LB_ERR) {
                const auto index = SendDlgItemMessageW(dialog, IDC_PICKER_LIST, LB_GETITEMDATA, row, 0);
                if (index >= 0 && index < automatic_translation_target) {
                    state->choice = LanguagePick{static_cast<int>(index)};
                    EndDialog(dialog, IDOK);
                }
            }
            return TRUE;
        }
    } catch (...) { EndDialog(dialog, IDCANCEL); return TRUE; }
    return FALSE;
}

struct Combo {
    bool chinese;
    LanguageMenu menu;
    int choice;
    bool pending{}, notify_on_reselect{}, custom_selected{};
    int custom_choice{};
    std::wstring custom_text{}, automatic_label{};
};
LRESULT CALLBACK combo_proc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
Combo* state_of(HWND combo) {
    DWORD_PTR data{};
    return GetWindowSubclass(combo, combo_proc, subclass_id, &data) ? reinterpret_cast<Combo*>(data) : nullptr;
}
int selected_value(HWND combo) {
    const auto row = SendMessageW(combo, CB_GETCURSEL, 0, 0);
    return row < 0 ? CB_ERR : static_cast<int>(SendMessageW(combo, CB_GETITEMDATA, row, 0));
}

void rebuild(HWND combo, const Combo& state, int choice) {
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    const auto add = [&](const wchar_t* title, int id) {
        const auto row = SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(title));
        if (row < 0) return;
        SendMessageW(combo, CB_SETITEMDATA, row, id);
        if (id == (state.custom_selected ? custom_item : choice)) SendMessageW(combo, CB_SETCURSEL, row, 0);
    };
    const bool target = state.menu == LanguageMenu::Target;
    if (state.menu == LanguageMenu::Source) add(state.chinese ? L"自动检测" : L"Auto-detect", 0);
    if (state.menu == LanguageMenu::InputTarget) add(state.chinese ? L"自动（中英互译）" : L"Auto (Chinese and English)", 0);
    const auto add_language = [&](int index) {
        const auto& lang = translation_languages[index];
        add(state.chinese ? lang.zh : lang.en, target ? index : index + 1);
    };
    for (int i = 0; i < common_translation_language_count; ++i) add_language(i);
    if (target) add(state.automatic_label.empty() ? (state.chinese ? L"自动互译" : L"Auto translate")
                                                   : state.automatic_label.c_str(), automatic_translation_target);
    if (state.menu == LanguageMenu::InputTarget) {
        add(state.chinese ? L"按上次译文反译" : L"Reverse last translation", reverse_last_translation_target);
    }
    const int index = target ? choice : choice - 1;
    if (!state.custom_selected && choice != reverse_last_translation_target &&
        index >= common_translation_language_count && index < automatic_translation_target) add_language(index);
    if (!state.custom_text.empty()) {
        const auto title = (state.chinese ? L"自定义 · " : L"Custom · ") + state.custom_text;
        add(title.c_str(), custom_item);
    }
    add(state.chinese ? L"搜索所有语种…" : L"Search all languages…", search_action);
}

LRESULT CALLBACK combo_proc(HWND combo, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto* state = reinterpret_cast<Combo*>(data);
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(combo, combo_proc, id);
        delete state;
    } else if (msg == open_search) {
        if (!state->pending) return 0;
        const int old = state->choice;
        const std::wstring old_style(language_style(combo));
        const bool target = state->menu == LanguageMenu::Target;
        SendMessageW(combo, CB_SHOWDROPDOWN, FALSE, 0);
        rebuild(combo, *state, old);
        const int search_current = target ? old : (old == reverse_last_translation_target ? -1 : old - 1);
        const auto choice = search_translation_languages(GetAncestor(combo, GA_ROOT), state->chinese, search_current,
                                                         state->menu != LanguageMenu::Source, old_style);
        if (state_of(combo) != state) return 0;
        state->pending = false;
        if (choice && state->choice == old && language_style(combo) == old_style) {
            const int value = target ? choice->language : choice->language + 1;
            if (value != old || choice->style != old_style || state->notify_on_reselect) {
                set_language_choice(combo, value, choice->style);
                SendMessageW(GetParent(combo), WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(combo), CBN_SELCHANGE), reinterpret_cast<LPARAM>(combo));
            }
        }
        return 0;
    } else if (msg == WM_KEYDOWN && wp == 'F' && GetKeyState(VK_CONTROL) < 0) {
        if (!state->pending) state->pending = PostMessageW(combo, open_search, 0, 0) != 0;
        return 0;
    }
    return DefSubclassProc(combo, msg, wp, lp);
}
} // namespace

int source_picker_width(int available, int source, int target, int minimum) {
    // Keep the swap button centered when possible. Give the longer
    // caption unused space without squeezing a short name off screen.
    if (available <= 0) return 0;
    const int half = available / 2;
    const int limit = std::min(minimum, half);
    if (source <= half) return std::clamp(available - target, std::max(source, limit), half);
    if (target <= half) return available - std::clamp(available - source, std::max(target, limit), half);
    return half;
}

std::optional<LanguagePick> search_translation_languages(HWND owner, bool chinese, int current, bool allow_style, std::wstring_view style) {
    Search state{chinese, current, allow_style, std::wstring(style), {}, {}};
    return DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_SEARCH_PICKER), owner, search_proc,
                           reinterpret_cast<LPARAM>(&state)) == IDOK ? state.choice : std::nullopt;
}

bool initialize_language_combo(HWND combo, bool chinese, LanguageMenu menu, int choice, std::wstring style) {
    auto state = std::make_unique<Combo>(Combo{chinese, menu, choice});
    state->custom_text = std::move(style);
    state->custom_selected = !state->custom_text.empty();
    state->custom_choice = choice;
    if (!SetWindowSubclass(combo, combo_proc, subclass_id, reinterpret_cast<DWORD_PTR>(state.get()))) return false;
    rebuild(combo, *state.release(), choice);
    return true;
}

std::wstring_view language_style(HWND combo) {
    const auto* state = state_of(combo);
    return state && state->custom_selected ? std::wstring_view(state->custom_text) : std::wstring_view{};
}

void set_automatic_target_label(HWND combo, std::wstring label) {
    if (auto* state = state_of(combo); state && state->menu == LanguageMenu::Target && state->automatic_label != label) {
        state->automatic_label = std::move(label);
        rebuild(combo, *state, state->choice);
    }
}

void set_language_choice(HWND combo, int choice, std::wstring style) {
    if (auto* state = state_of(combo); state && choice >= 0 &&
        (choice <= automatic_translation_target ||
         (state->menu == LanguageMenu::InputTarget && choice == reverse_last_translation_target))) {
        if (choice == reverse_last_translation_target) style.clear();
        state->custom_text = std::move(style);
        state->custom_selected = !state->custom_text.empty();
        state->custom_choice = choice;
        rebuild(combo, *state, choice);
        state->choice = choice;
        state->notify_on_reselect = true; // A swap or history entry can differ from the saved preference.
    }
}

int language_choice(HWND combo) {
    const auto* state = state_of(combo);
    return state ? state->choice : CB_ERR;
}

bool accept_language_notification(HWND combo, WORD notification) {
    auto* state = state_of(combo);
    if (!state || state->pending) return false;
    // Moving the highlight in an open list is not a committed choice. Wait for
    // Enter or the click before saving preferences or sending a new request.
    if (notification != CBN_SELENDOK && (notification != CBN_SELCHANGE || SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0))) return false;
    const int value = selected_value(combo);
    if (value == search_action) {
        state->pending = PostMessageW(combo, open_search, 0, 0) != 0;
        return false;
    }
    const bool custom = value == custom_item && !state->custom_text.empty();
    const int choice = custom ? state->custom_choice : value;
    if (choice < 0 || (choice == state->choice && custom == state->custom_selected && !state->notify_on_reselect)) return false;
    state->notify_on_reselect = false;
    state->custom_selected = custom;
    state->choice = choice;
    return true;
}
} // namespace wsnip::win
