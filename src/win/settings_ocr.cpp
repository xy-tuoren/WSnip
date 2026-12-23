#include "win/settings.hpp"
#include "win/ocr_engine_options.hpp"
#include "win/settings_control_ids.hpp"

#include <commctrl.h>
#include <cwchar>
#include <cwctype>
#include <utility>

namespace wsnip::win {
namespace {
constexpr std::array line_presets{0, 5, 10, 15};
constexpr std::array character_presets{0, 100, 200, 300};

void show_threshold(HWND combo, int value, const wchar_t* unlimited) {
    const auto presets = GetDlgCtrlID(combo) == OcrAutoLineLimit ? line_presets : character_presets;
    for (size_t index = 0; index < presets.size(); ++index) {
        if (presets[index] != value) continue;
        SendMessageW(combo, CB_SETCURSEL, index, 0);
        return;
    }
    SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(-1), 0);
    SetWindowTextW(combo, value ? std::to_wstring(value).c_str() : unlimited);
}

int parse_threshold(const wchar_t* input, int maximum, int previous, const wchar_t* unlimited) {
    while (std::iswspace(*input)) ++input;
    if (!*input || _wcsicmp(input, unlimited) == 0 || _wcsicmp(input, L"off") == 0 ||
        _wcsicmp(input, L"none") == 0 || wcscmp(input, L"不限") == 0 || wcscmp(input, L"无") == 0) return 0;
    wchar_t* end{};
    const auto value = std::wcstol(input, &end, 10);
    if (end == input) return previous;
    while (std::iswspace(*end)) ++end;
    if (*end) return previous;
    return static_cast<int>(std::clamp(value, 0L, static_cast<long>(maximum)));
}
} // namespace

void Settings::build_formula_settings(int top) {
    label(L"默认公式引擎", L"Default formula engine", {38, top, 270, top + 26});
    child(WC_COMBOBOXW, L"", {287, top + 1, 524, top + 186}, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, DefaultFormulaEngine);
    load_recognition_engines(OcrMode::Formula);
    button(SimpleTexSettings, L"SimpleTex…", L"SimpleTex…", {532, top, 619, top + 26});
    button(MathpixSettings, L"Mathpix…", L"Mathpix…", {625, top, 708, top + 26});
    label(L"默认复制格式", L"Default LaTeX copy format", {38, top + 34, 270, top + 60});
    const auto formats = formula_wrap_labels(prefs_);
    choice(FormulaWrapId, {287, top + 35, 535, top + 185}, {formats[0], formats[1], formats[2], formats[3]},
           static_cast<int>(prefs_.formula_wrap));
    button(TestFormula, L"测试公式", L"Test formula", {544, top + 34, 708, top + 60});
}

void Settings::load_recognition_engines(OcrMode mode) {
    const bool formula = mode == OcrMode::Formula;
    const auto combo = GetDlgItem(hwnd_, formula ? DefaultFormulaEngine : DefaultOcrEngine);
    if (!combo) return;
    auto& keys = formula ? formula_engine_keys_ : ocr_engine_keys_;
    const auto& preferred = formula ? prefs_.default_formula_engine : prefs_.default_ocr_engine;
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    keys.clear();
    const auto offline = prefs_.label(L"Windows 离线", L"Windows offline");
    if (SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(offline)) < 0) return;
    keys.emplace_back();
    size_t selected = 0;
    for (auto& option : ocr_engine_options(prefs_, mode)) {
        if (SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(option.name.c_str())) < 0) continue;
        if (option.key == preferred) selected = keys.size();
        keys.push_back(std::move(option.key));
    }
    if (!selected && !preferred.empty()) {
        const auto unavailable = prefs_.label(L"引擎不可用 · 使用离线", L"Unavailable · using offline");
        if (SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(unavailable)) >= 0) {
            selected = keys.size();
            keys.push_back(preferred);
        }
    }
    SendMessageW(combo, CB_SETCURSEL, selected, 0);
}

bool Settings::recognition_option_command(int id, int notice, HWND control) {
    if (id != DefaultOcrEngine && id != DefaultFormulaEngine && id != FormulaWrapId) return false;
    if (notice != CBN_SELENDOK && (notice != CBN_SELCHANGE || SendMessageW(control, CB_GETDROPPEDSTATE, 0, 0))) return true;
    const auto selection = SendMessageW(control, CB_GETCURSEL, 0, 0);
    if (selection < 0) return true;
    if (id == FormulaWrapId) {
        if (selection > static_cast<int>(FormulaWrap::DisplayBrackets)) return true;
        const auto previous = std::exchange(prefs_.formula_wrap, static_cast<FormulaWrap>(selection));
        if (previous == prefs_.formula_wrap || prefs_.save()) return true;
        prefs_.formula_wrap = previous;
        SendMessageW(control, CB_SETCURSEL, static_cast<int>(previous), 0);
        MessageBoxW(hwnd_, prefs_.label(L"无法保存默认复制格式。", L"Couldn't save the default copy format."),
                    L"WSnip", MB_OK | MB_ICONWARNING);
        return true;
    }
    const bool formula = id == DefaultFormulaEngine;
    const auto& keys = formula ? formula_engine_keys_ : ocr_engine_keys_;
    if (static_cast<size_t>(selection) >= keys.size()) return true;
    auto& preferred = formula ? prefs_.default_formula_engine : prefs_.default_ocr_engine;
    const auto previous = std::exchange(preferred, keys[static_cast<size_t>(selection)]);
    if (previous == preferred) return true;
    if (prefs_.save()) {
        cancel_recognition_test();
        return true;
    }
    preferred = previous;
    load_recognition_engines(formula ? OcrMode::Formula : OcrMode::Text);
    MessageBoxW(hwnd_, prefs_.label(L"无法保存默认识别引擎。", L"Couldn't save the default recognition engine."),
                L"WSnip", MB_OK | MB_ICONWARNING);
    return true;
}

void Settings::build_ocr_rules(int top) {
    const auto& policy = prefs_.ocr_auto_review;
    const auto unlimited = prefs_.label(L"不限", L"Unlimited");
    const auto threshold = [&](int id, const wchar_t* zh, const wchar_t* en, int label_left, int combo_left, int combo_right,
                               int value, const auto& presets) {
        label(zh, en, {label_left, top, combo_left - 4, top + 26});
        const auto combo = child(WC_COMBOBOXW, L"", {combo_left, top + 1, combo_right, top + 151},
                                 CBS_DROPDOWN | WS_VSCROLL | WS_TABSTOP, id);
        SendMessageW(combo, CB_LIMITTEXT, 16, 0);
        for (const int preset : presets) {
            const auto text = preset ? std::to_wstring(preset) : std::wstring(unlimited);
            SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
        }
        show_threshold(combo, value, unlimited);
    };
    threshold(OcrAutoLineLimit, L"超过此行数打开双栏", L"Review above (lines)", 38, 204, 344, policy.max_silent_lines, line_presets);
    threshold(OcrAutoCharacterLimit, L"超过此字数打开双栏", L"Review above (characters)", 360, 562, 708, policy.max_silent_characters, character_presets);
    check(OcrAutoTable, L"识别到表格时打开双栏", L"Open review for tables", {38, top + 32, 337, top + 58}, policy.open_on_table);
    check(OcrAutoLargeRegion, L"大区域或长截图直接打开双栏", L"Open review for large or scrolling captures",
          {348, top + 32, 708, top + 58}, policy.open_on_large_region);
}

bool Settings::commit_ocr_limit(HWND control, bool choosing_preset) {
    if (!control || !hwnd_ || building_) return false;
    if (GetParent(control) != hwnd_) control = GetParent(control);
    if (!control || GetParent(control) != hwnd_) return false;
    const int id = GetDlgCtrlID(control);
    if (id != OcrAutoLineLimit && id != OcrAutoCharacterLimit) return false;
    if (!choosing_preset && SendMessageW(control, CB_GETDROPPEDSTATE, 0, 0)) return false;
    const bool lines = id == OcrAutoLineLimit;
    auto& policy = prefs_.ocr_auto_review;
    auto& saved = lines ? policy.max_silent_lines : policy.max_silent_characters;
    const auto unlimited = prefs_.label(L"不限", L"Unlimited");
    const auto selected = choosing_preset ? SendMessageW(control, CB_GETCURSEL, 0, 0) : CB_ERR;
    int next = saved;
    const auto presets = lines ? line_presets : character_presets;
    if (selected >= 0 && static_cast<size_t>(selected) < presets.size()) next = presets[static_cast<size_t>(selected)];
    else {
        wchar_t input[17]{};
        GetWindowTextW(control, input, static_cast<int>(std::size(input)));
        next = parse_threshold(input, lines ? OcrAutoReview::line_limit : OcrAutoReview::character_limit, saved, unlimited);
    }
    const auto previous = std::exchange(saved, next);
    if (previous != next && !prefs_.save()) {
        saved = previous;
        MessageBoxW(hwnd_, prefs_.label(L"无法保存识字自动规则。", L"Couldn't save the OCR review rule."), L"WSnip", MB_OK | MB_ICONWARNING);
    }
    show_threshold(control, saved, unlimited);
    return true;
}

bool Settings::ocr_rule_command(int id, int notice, HWND control) {
    if (id == OcrAutoLineLimit || id == OcrAutoCharacterLimit) {
        if (notice == CBN_SELENDOK || notice == CBN_KILLFOCUS) commit_ocr_limit(control, notice == CBN_SELENDOK);
        return true;
    }
    if (notice != BN_CLICKED || (id != OcrAutoTable && id != OcrAutoLargeRegion)) return false;
    auto& policy = prefs_.ocr_auto_review;
    auto& saved = id == OcrAutoTable ? policy.open_on_table : policy.open_on_large_region;
    const auto previous = std::exchange(saved, IsDlgButtonChecked(hwnd_, id) == BST_CHECKED);
    if (previous != saved && !prefs_.save()) {
        saved = previous;
        SendMessageW(control, BM_SETCHECK, previous ? BST_CHECKED : BST_UNCHECKED, 0);
        MessageBoxW(hwnd_, prefs_.label(L"无法保存识字自动规则。", L"Couldn't save the OCR review rule."), L"WSnip", MB_OK | MB_ICONWARNING);
    }
    return true;
}
} // namespace wsnip::win
