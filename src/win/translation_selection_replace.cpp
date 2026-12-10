#include "win/translation_selection.hpp"
#include "win/graphics.hpp"

#include <oleauto.h>
#include <uiautomationclient.h>

#include <algorithm>
#include <iterator>
#include <memory>
#include <utility>

namespace wsnip::win {
namespace {
// EM_GETSEL can return both offsets directly while the edit is within this bound.
constexpr size_t value_limit = 65'534;
constexpr DWORD message_timeout = 150;
constexpr GUID automation_class{0xe22ad333, 0xb25f, 0x460c, {0x83, 0xd0, 0x05, 0x81, 0x10, 0x73, 0x95, 0xc9}};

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
    if (GetForegroundWindow() != selection.window) return false;
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    if (!GetGUIThreadInfo(selection.thread, &info) || !info.hwndFocus) return false;
    // A UI Automation edit is identified by its runtime ID. The native focus window can change on activation.
    if (selection.automation_runtime_id.empty() && info.hwndFocus != selection.control) return false;
    DWORD process{};
    return GetWindowThreadProcessId(info.hwndFocus, &process) == selection.thread && process == selection.process &&
           GetAncestor(info.hwndFocus, GA_ROOT) == selection.window;
}

bool writable(HWND control, bool rich) {
    LONG_PTR unsupported = ES_READONLY | ES_PASSWORD | ES_NUMBER;
    if (!rich) unsupported |= ES_UPPERCASE | ES_LOWERCASE | ES_OEMCONVERT;
    if (!IsWindowEnabled(control) || !IsWindowVisible(control) || (GetWindowLongPtrW(control, GWL_STYLE) & unsupported)) return false;
    const auto password = edit_message(control, EM_GETPASSWORDCHAR);
    return password && *password == 0;
}

struct Apartment {
    HRESULT result{CoInitializeEx(nullptr, COINIT_MULTITHREADED)};
    ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
};

using Bstr = std::unique_ptr<wchar_t, decltype(&SysFreeString)>;
using SafeArray = std::unique_ptr<SAFEARRAY, decltype(&SafeArrayDestroy)>;

std::wstring_view text_view(BSTR text) {
    return text ? std::wstring_view(text, SysStringLen(text)) : std::wstring_view{};
}

std::optional<Bstr> pattern_value(IUIAutomationValuePattern& pattern) {
    BSTR raw{};
    const auto result = pattern.get_CurrentValue(&raw);
    Bstr value(raw, SysFreeString);
    if (FAILED(result) || SysStringLen(raw) > value_limit) return {};
    return value;
}

std::optional<Bstr> range_text(IUIAutomationTextRange& range) {
    BSTR raw{};
    const auto result = range.GetText(static_cast<int>(value_limit + 1), &raw);
    Bstr text(raw, SysFreeString);
    if (FAILED(result) || SysStringLen(raw) > value_limit) return {};
    return text;
}

std::vector<int> runtime_id(IUIAutomationElement& element) {
    SAFEARRAY* raw{};
    const auto result = element.GetRuntimeId(&raw);
    SafeArray array(raw, SafeArrayDestroy);
    LONG first{}, last{};
    if (FAILED(result) || !raw || SafeArrayGetDim(raw) != 1 || SafeArrayGetElemsize(raw) != sizeof(int) ||
        FAILED(SafeArrayGetLBound(raw, 1, &first)) || FAILED(SafeArrayGetUBound(raw, 1, &last))) return {};
    const auto length = static_cast<int64_t>(last) - first + 1;
    if (length < 1 || length > 64) return {};
    std::vector<int> id(static_cast<size_t>(length));
    for (size_t i = 0; i < id.size(); ++i) {
        LONG index = first + static_cast<LONG>(i);
        if (FAILED(SafeArrayGetElement(raw, &index, &id[i]))) return {};
    }
    return id;
}

struct AutomationEdit {
    std::vector<int> id;
    std::wstring value;
    size_t first{}, last{};
    ComPtr<IUIAutomationValuePattern> writer;
};

std::optional<AutomationEdit> read_automation_edit(const EditableSelection& target) {
    if (!focused(target)) return {};
    ComPtr<IUIAutomation2> automation;
    if (FAILED(CoCreateInstance(automation_class, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&automation)))) return {};
    automation->put_ConnectionTimeout(160);
    automation->put_TransactionTimeout(260);
    ComPtr<IUIAutomationCacheRequest> cache;
    if (FAILED(automation->CreateCacheRequest(&cache))) return {};
    for (const auto property : {UIA_ProcessIdPropertyId, UIA_IsPasswordPropertyId, UIA_ControlTypePropertyId,
                                UIA_IsEnabledPropertyId, UIA_HasKeyboardFocusPropertyId, UIA_IsOffscreenPropertyId}) {
        if (FAILED(cache->AddProperty(property))) return {};
    }
    ComPtr<IUIAutomationElement> element;
    if (FAILED(automation->GetFocusedElementBuildCache(cache.Get(), &element)) || !element) return {};
    int process{};
    CONTROLTYPEID type{};
    BOOL secret = TRUE, enabled = FALSE, has_focus = FALSE, offscreen = TRUE;
    if (FAILED(element->get_CachedProcessId(&process)) || static_cast<DWORD>(process) != target.process ||
        FAILED(element->get_CachedControlType(&type)) || type != UIA_EditControlTypeId ||
        FAILED(element->get_CachedIsPassword(&secret)) || secret || FAILED(element->get_CachedIsEnabled(&enabled)) || !enabled ||
        FAILED(element->get_CachedHasKeyboardFocus(&has_focus)) || !has_focus ||
        FAILED(element->get_CachedIsOffscreen(&offscreen)) || offscreen) return {};

    AutomationEdit edit;
    edit.id = runtime_id(*element.Get());
    if (edit.id.empty() || (!target.automation_runtime_id.empty() && target.automation_runtime_id != edit.id)) return {};
    BOOL read_only = TRUE;
    if (FAILED(element->GetCurrentPatternAs(UIA_ValuePatternId, IID_PPV_ARGS(&edit.writer))) || !edit.writer ||
        FAILED(edit.writer->get_CurrentIsReadOnly(&read_only)) || read_only) return {};
    const auto value = pattern_value(*edit.writer.Get());
    if (!value) return {};
    const auto plain = text_view(value->get());
    if (plain.find_first_of(L"\r\n") != plain.npos || plain.find(L'\0') != plain.npos) return {};

    // TextPattern supplies offsets via ranges. Require it to describe the same text as ValuePattern.
    ComPtr<IUIAutomationTextPattern> pattern;
    ComPtr<IUIAutomationTextRange> document, selection;
    ComPtr<IUIAutomationTextRangeArray> ranges;
    int count{};
    if (FAILED(element->GetCurrentPatternAs(UIA_TextPatternId, IID_PPV_ARGS(&pattern))) || !pattern ||
        FAILED(pattern->get_DocumentRange(&document)) || !document ||
        FAILED(pattern->GetSelection(&ranges)) || !ranges || FAILED(ranges->get_Length(&count)) || count != 1 ||
        FAILED(ranges->GetElement(0, &selection)) || !selection) return {};
    const auto all = range_text(*document.Get());
    if (!all || text_view(all->get()) != plain) return {};
    if (FAILED(document->MoveEndpointByRange(TextPatternRangeEndpoint_End, selection.Get(), TextPatternRangeEndpoint_Start))) return {};
    const auto prefix = range_text(*document.Get());
    const auto selected = range_text(*selection.Get());
    if (!prefix || !selected) return {};
    const auto preceding = text_view(prefix->get());
    const auto chosen = text_view(selected->get());
    if (!plain.starts_with(preceding) || !plain.substr(preceding.size()).starts_with(chosen)) return {};
    const auto confirmed = pattern_value(*edit.writer.Get());
    if (!confirmed || text_view(confirmed->get()) != plain || !focused(target)) return {};
    edit.value.assign(plain);
    edit.first = preceding.size();
    edit.last = edit.first + chosen.size();
    return edit;
}

std::optional<EditableSelection> automation_input(EditableSelection target) {
    Apartment apartment;
    if (FAILED(apartment.result)) return {};
    auto edit = read_automation_edit(target);
    if (!edit) return {};
    target.automation_runtime_id = std::move(edit->id);
    target.value = std::move(edit->value);
    target.first = edit->first;
    target.last = edit->last;
    return target;
}

ReplaceSelectionStatus replace_automation(const EditableSelection& target, std::wstring_view text, std::stop_token stop) {
    using Status = ReplaceSelectionStatus;
    if (text.find_first_of(L"\r\n") != text.npos) return Status::InvalidText;
    Apartment apartment;
    if (FAILED(apartment.result)) return Status::Failed;
    const auto edit = read_automation_edit(target);
    if (!edit || edit->value != target.value || edit->first != target.first || edit->last != target.last) return Status::TargetChanged;
    auto expected = target.value;
    const auto first = target.whole() ? 0 : target.first;
    const auto last = target.whole() ? expected.size() : target.last;
    expected.replace(first, last - first, text);
    if (expected.size() > value_limit) return Status::InvalidText;
    const Bstr value(SysAllocStringLen(expected.data(), static_cast<UINT>(expected.size())), SysFreeString);
    if (!value) return Status::Failed;
    if (stop.stop_requested()) return Status::Canceled;
    if (!focused(target)) return Status::TargetChanged;
    if (FAILED(edit->writer->SetValue(value.get()))) return Status::Failed;

    // Providers can acknowledge SetValue before exposing the update on this element.
    const auto deadline = GetTickCount64() + 300;
    for (;;) {
        if (stop.stop_requested()) return Status::Canceled;
        const auto result = pattern_value(*edit->writer.Get());
        if (!result) return Status::Failed;
        const auto actual = text_view(result->get());
        if (actual == expected) return Status::Complete;
        if (actual != target.value || GetTickCount64() >= deadline) return Status::Failed;
        Sleep(15);
    }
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
    if (!target.rich && _wcsicmp(name, L"Edit") != 0) return automation_input(std::move(target));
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
    if (!focused(selection)) return Status::TargetChanged;
    if (!selection.automation_runtime_id.empty()) return replace_automation(selection, text, stop);
    if (!writable(selection.control, selection.rich)) return Status::TargetChanged;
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
