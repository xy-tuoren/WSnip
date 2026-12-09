#include "win/translation_selection.hpp"

#include <algorithm>
#include <iterator>
#include <utility>

namespace wsnip::win {
namespace {
// EM_GETSEL can return both offsets directly while the edit is within this bound.
constexpr size_t value_limit = 65'534;
constexpr DWORD message_timeout = 150;

std::optional<DWORD_PTR> edit_message(HWND control, UINT message, WPARAM wp = 0, LPARAM lp = 0) {
    DWORD_PTR result{};
    if (!SendMessageTimeoutW(control, message, wp, lp, SMTO_ABORTIFHUNG | SMTO_BLOCK, message_timeout, &result)) return {};
    return result;
}

std::wstring line_breaks(std::wstring_view text, bool use_crlf) {
    std::wstring result;
    result.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'\r' || text[i] == L'\n') {
            if (text[i] == L'\r' && i + 1 < text.size() && text[i + 1] == L'\n') ++i;
            result += use_crlf ? L"\r\n" : L"\r";
        } else result += text[i];
    }
    return result;
}

std::optional<std::wstring> read_value(HWND control, bool rich) {
    const auto length = edit_message(control, WM_GETTEXTLENGTH);
    if (!length || *length > value_limit) return {};
    std::wstring text(*length + 1, L'\0');
    const auto count = edit_message(control, WM_GETTEXT, text.size(), reinterpret_cast<LPARAM>(text.data()));
    if (!count || *count >= text.size() || edit_message(control, WM_GETTEXTLENGTH) != length) return {};
    text.resize(*count);
    // Unicode Rich Edit offsets count CRLF as one paragraph delimiter.
    return rich ? line_breaks(text, false) : std::move(text);
}

std::optional<std::pair<size_t, size_t>> read_range(HWND control) {
    const auto range = edit_message(control, EM_GETSEL);
    if (!range || static_cast<DWORD>(*range) == MAXDWORD) return {};
    return std::pair{size_t(LOWORD(*range)), size_t(HIWORD(*range))};
}

bool focused(const EditableSelection& selection) {
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    DWORD process{};
    return GetForegroundWindow() == selection.window &&
           GetWindowThreadProcessId(selection.control, &process) == selection.thread && process == selection.process &&
           GetAncestor(selection.control, GA_ROOT) == selection.window &&
           GetGUIThreadInfo(selection.thread, &info) && info.hwndFocus == selection.control;
}

bool writable(HWND control, bool rich) {
    LONG_PTR unsupported = ES_READONLY | ES_PASSWORD | ES_NUMBER;
    if (!rich) unsupported |= ES_UPPERCASE | ES_LOWERCASE | ES_OEMCONVERT;
    if (!IsWindowEnabled(control) || !IsWindowVisible(control) || (GetWindowLongPtrW(control, GWL_STYLE) & unsupported)) return false;
    const auto password = edit_message(control, EM_GETPASSWORDCHAR);
    return password && *password == 0;
}

std::wstring replacement_text(const EditableSelection& selection, std::wstring_view replacement) {
    constexpr auto whitespace = L" \t\r\n";
    const auto first = replacement.find_first_not_of(whitespace);
    if (first == replacement.npos) return {};
    const auto last = replacement.find_last_not_of(whitespace);
    const auto source = selection.source();
    const auto leading = source.find_first_not_of(L" \t");
    const auto trailing = source.find_last_not_of(L" \t");
    std::wstring result(source.substr(0, leading));
    result += replacement.substr(first, last + 1 - first);
    if (trailing != source.npos) result += source.substr(trailing + 1);
    return line_breaks(result, true);
}
} // namespace

std::optional<EditableSelection> editable_input(HWND foreground, HWND expected_control) {
    if (!foreground || GetForegroundWindow() != foreground) return {};
    EditableSelection target;
    target.window = foreground;
    target.thread = GetWindowThreadProcessId(foreground, &target.process);
    if (!target.thread || !target.process || target.process == GetCurrentProcessId()) return {};
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    if (!GetGUIThreadInfo(target.thread, &info) || !info.hwndFocus ||
        (expected_control && info.hwndFocus != expected_control)) return {};
    target.control = info.hwndFocus;
    wchar_t name[32]{};
    if (!IsWindowUnicode(target.control) || !GetClassNameW(target.control, name, static_cast<int>(std::size(name)))) return {};
    target.rich = _wcsicmp(name, L"RichEdit20W") == 0 || _wcsicmp(name, L"RICHEDIT50W") == 0;
    if (!target.rich && _wcsicmp(name, L"Edit") != 0) return {};
    if (!focused(target) || !writable(target.control, target.rich)) return {};
    const auto range = read_range(target.control);
    auto value = read_value(target.control, target.rich);
    if (!range || !value || range->first > range->second || range->second > value->size() ||
        !focused(target) || read_range(target.control) != range) return {};
    target.value = std::move(*value);
    target.first = range->first;
    target.last = range->second;
    return target;
}

std::optional<EditableSelection> editable_selection(HWND foreground, std::wstring_view selected) {
    if (selected.empty()) return {};
    auto target = editable_input(foreground);
    if (!target || target->whole() || line_breaks(target->source(), false) != line_breaks(selected, false)) return {};
    return target;
}

ReplaceSelectionStatus replace_selection(const EditableSelection& selection, HWND translator,
                                         std::wstring_view replacement, std::stop_token stop) {
    using Status = ReplaceSelectionStatus;
    if (replacement.find(L'\0') != replacement.npos) return Status::InvalidText;
    const auto text = replacement_text(selection, replacement);
    if (text.empty()) return Status::InvalidText;
    const auto deadline = GetTickCount64() + 300;
    while (!focused(selection) && !stop.stop_requested() && GetTickCount64() < deadline) {
        const auto foreground = GetForegroundWindow();
        if (foreground && foreground != translator && foreground != selection.window) return Status::TargetChanged;
        Sleep(10);
    }
    if (stop.stop_requested()) return Status::Canceled;
    if (!focused(selection) || !writable(selection.control, selection.rich)) return Status::TargetChanged;
    const auto limit = edit_message(selection.control, EM_GETLIMITTEXT);
    if (!limit) return Status::Failed;
    if (!(GetWindowLongPtrW(selection.control, GWL_STYLE) & ES_MULTILINE) && text.find(L'\r') != text.npos) return Status::InvalidText;
    const size_t first = selection.whole() ? 0 : selection.first;
    const size_t last = selection.whole() ? selection.value.size() : selection.last;
    std::wstring expected = selection.value;
    expected.replace(first, last - first, selection.rich ? line_breaks(text, false) : text);
    if (expected.size() > std::min<size_t>(*limit, value_limit)) return Status::InvalidText;
    const auto before = read_value(selection.control, selection.rich);
    const auto range = read_range(selection.control);
    if (!before || *before != selection.value || !range || range->first != selection.first || range->second != selection.last ||
        !focused(selection)) return Status::TargetChanged;
    if (stop.stop_requested()) return Status::Canceled;
    if (selection.whole()) {
        if (!edit_message(selection.control, EM_SETSEL, first, last)) return Status::Failed;
        const auto active = read_range(selection.control);
        if (!active || active->first != first || active->second != last ||
            read_value(selection.control, selection.rich) != before || !focused(selection)) return Status::TargetChanged;
        if (stop.stop_requested()) {
            edit_message(selection.control, EM_SETSEL, selection.first, selection.last);
            return Status::Canceled;
        }
    }
    if (!edit_message(selection.control, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(text.c_str()))) return Status::Failed;
    return read_value(selection.control, selection.rich) == expected ? Status::Complete : Status::Failed;
}

} // namespace wsnip::win
