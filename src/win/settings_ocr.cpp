#include "win/settings.hpp"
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

void Settings::build_ocr_rules() {
    const auto& policy = prefs_.ocr_auto_review;
    const auto unlimited = prefs_.label(L"不限", L"Unlimited");
    const auto threshold = [&](int id, const wchar_t* zh, const wchar_t* en, int y, int value, const auto& presets) {
        label(zh, en, {38, y, 270, y + 28});
        const auto combo = child(WC_COMBOBOXW, L"", {287, y + 1, 535, y + 151}, CBS_DROPDOWN | WS_VSCROLL | WS_TABSTOP, id);
        SendMessageW(combo, CB_LIMITTEXT, 16, 0);
        for (const int preset : presets) {
            const auto text = preset ? std::to_wstring(preset) : std::wstring(unlimited);
            SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
        }
        show_threshold(combo, value, unlimited);
    };
    threshold(OcrAutoLineLimit, L"超过此行数打开双栏", L"Review above (lines)", 209, policy.max_silent_lines, line_presets);
    threshold(OcrAutoCharacterLimit, L"超过此字数打开双栏", L"Review above (characters)", 245,
              policy.max_silent_characters, character_presets);
    check(OcrAutoTable, L"识别到表格时打开双栏", L"Open review for tables", {38, 281, 337, 309}, policy.open_on_table);
    check(OcrAutoLargeRegion, L"大区域或长截图直接打开双栏", L"Open review for large or scrolling captures",
          {348, 281, 703, 309}, policy.open_on_large_region);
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
