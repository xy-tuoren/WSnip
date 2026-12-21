#include "win/translation_selection.hpp"
#include "win/translation_selection_copy.hpp"
#include "win/translation_clipboard.hpp"
#include "win/graphics.hpp"

#include <oleauto.h>
#include <richedit.h>
#include <uiautomationclient.h>

#include <algorithm>
#include <iterator>
#include <memory>
#include <mutex>
#include <type_traits>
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

bool rich_edit_has_empty_history(HWND control) {
    return edit_message(control, EM_CANUNDO) == 0 && edit_message(control, EM_CANREDO) == 0;
}

// RichEdit20W and RICHEDIT50W switch shaping engines for different text, including
// invisible direction marks and decomposed accents. Try the replacement on a private
// message-only control of the same system class. Check an older edit as well: some
// inputs undo correctly once but silently discard everything before that point.
bool preserves_simple_rich_undo(HWND control, const std::wstring& replacement) {
    wchar_t name[32]{};
    if (!GetClassNameW(control, name, static_cast<int>(std::size(name)))) return false;
    const wchar_t* library = nullptr;
    if (_wcsicmp(name, L"RichEdit20W") == 0) library = L"riched20.dll";
    if (_wcsicmp(name, L"RICHEDIT50W") == 0) library = L"msftedit.dll";
    if (!library) return false;
    const std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> module{
        LoadLibraryExW(library, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), FreeLibrary};
    if (!module) return false;
    const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> probe{
        CreateWindowExW(0, name, L"a", WS_CHILD | ES_MULTILINE, 0, 0, 0, 0, HWND_MESSAGE,
                        nullptr, GetModuleHandleW(nullptr), nullptr), DestroyWindow};
    if (!probe) return false;
    const auto field = probe.get();
    SendMessageW(field, EM_EXLIMITTEXT, 0, static_cast<LPARAM>(value_limit));
    SendMessageW(field, EM_SETSEL, 1, 1);
    SendMessageW(field, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L"b"));
    SendMessageW(field, EM_SETSEL, 0, -1);
    SendMessageW(field, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(replacement.c_str()));
    const auto undo_restores = [&](std::wstring_view expected) {
        wchar_t restored[4]{};
        return SendMessageW(field, EM_UNDO, 0, 0) && GetWindowTextW(field, restored, 4) == static_cast<int>(expected.size()) &&
               expected == restored;
    };
    return undo_restores(L"ab") && undo_restores(L"a");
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
    bool multiline{};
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
        FAILED(element->get_CachedControlType(&type)) || (type != UIA_EditControlTypeId && type != UIA_DocumentControlTypeId) ||
        FAILED(element->get_CachedIsPassword(&secret)) || secret || FAILED(element->get_CachedIsEnabled(&enabled)) || !enabled ||
        FAILED(element->get_CachedHasKeyboardFocus(&has_focus)) || !has_focus ||
        FAILED(element->get_CachedIsOffscreen(&offscreen)) || offscreen) return {};

    AutomationEdit edit;
    edit.id = runtime_id(*element.Get());
    if (edit.id.empty() || (!target.automation_runtime_id.empty() && target.automation_runtime_id != edit.id)) return {};
    BOOL read_only = TRUE;
    const bool has_writable_value =
        SUCCEEDED(element->GetCurrentPatternAs(UIA_ValuePatternId, IID_PPV_ARGS(&edit.writer))) && edit.writer &&
        SUCCEEDED(edit.writer->get_CurrentIsReadOnly(&read_only)) && !read_only;

    // TextPattern supplies offsets via ranges.
    ComPtr<IUIAutomationTextPattern> pattern;
    ComPtr<IUIAutomationTextRange> document, selection;
    ComPtr<IUIAutomationTextRangeArray> ranges;
    int count{};
    if (FAILED(element->GetCurrentPatternAs(UIA_TextPatternId, IID_PPV_ARGS(&pattern))) || !pattern ||
        FAILED(pattern->get_DocumentRange(&document)) || !document ||
        FAILED(pattern->GetSelection(&ranges)) || !ranges || FAILED(ranges->get_Length(&count)) || count != 1 ||
        FAILED(ranges->GetElement(0, &selection)) || !selection) return {};

    if (has_writable_value && type == UIA_EditControlTypeId) {
        const auto value = pattern_value(*edit.writer.Get());
        if (value) {
            const auto plain = text_view(value->get());
            if (plain.find(L'\0') == plain.npos && plain.find_first_of(L"\r\n") == plain.npos) {
                const auto all = range_text(*document.Get());
                if (all && text_view(all->get()) == plain &&
                    SUCCEEDED(document->MoveEndpointByRange(TextPatternRangeEndpoint_End, selection.Get(), TextPatternRangeEndpoint_Start))) {
                    const auto prefix = range_text(*document.Get());
                    const auto selected = range_text(*selection.Get());
                    if (prefix && selected) {
                        const auto preceding = text_view(prefix->get());
                        const auto chosen = text_view(selected->get());
                        const auto confirmed = pattern_value(*edit.writer.Get());
                        if (plain.starts_with(preceding) && plain.substr(preceding.size()).starts_with(chosen) &&
                            confirmed && text_view(confirmed->get()) == plain && focused(target)) {
                            edit.value.assign(plain);
                            edit.first = preceding.size();
                            edit.last = edit.first + chosen.size();
                            return edit;
                        }
                    }
                }
            }
        }
    }

    // Multiline Edit or editable Document (e.g., Chromium/Electron textarea or contenteditable):
    // require explicit TextPattern selection (or writable ValuePattern) and local-only clipboard policy.
    if (!selection_copy_stays_local()) return {};
    if (type == UIA_DocumentControlTypeId && !has_writable_value) {
        // Ensure the document isn't explicitly read-only via ValuePattern.
        ComPtr<IUIAutomationValuePattern> vp;
        BOOL ro = FALSE;
        if (SUCCEEDED(element->GetCurrentPatternAs(UIA_ValuePatternId, IID_PPV_ARGS(&vp))) && vp &&
            SUCCEEDED(vp->get_CurrentIsReadOnly(&ro)) && ro) return {};
    }
    const auto selected = range_text(*selection.Get());
    if (!selected) return {};
    const auto chosen = text_view(selected->get());
    if (!chosen.empty() && chosen.find(L'\0') == chosen.npos) {
        if (!focused(target)) return {};
        edit.value.assign(chosen);
        edit.first = 0;
        edit.last = edit.value.size();
        edit.multiline = true;
        return edit;
    }
    if (has_writable_value) {
        const auto value = pattern_value(*edit.writer.Get());
        if (value) {
            const auto plain = text_view(value->get());
            if (!plain.empty() && plain.find(L'\0') == plain.npos && focused(target)) {
                edit.value.assign(plain);
                edit.first = 0;
                edit.last = 0; // whole() == true
                edit.multiline = true;
                return edit;
            }
        }
    }
    return {};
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
    target.automation_multiline = edit->multiline;
    return target;
}

// Only borrow formats whose complete data we can duplicate before replacing the clipboard.
class PasteClipboard {
public:
    PasteClipboard() : owner_(CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                             GetModuleHandleW(nullptr), nullptr)) {}
    PasteClipboard(const PasteClipboard&) = delete;
    PasteClipboard& operator=(const PasteClipboard&) = delete;
    ~PasteClipboard() {
        if (!owner_) return;
        const auto deadline = GetTickCount64() + 500;
        for (;;) {
            service_messages();
            if (!owns_contents()) break;
            OpenedClipboard lock(owner_);
            if (lock.open) {
                if (owns_contents()) original_.restore();
                break;
            }
            if (GetTickCount64() >= deadline) break;
            Sleep(10);
        }
        DestroyWindow(owner_);
    }

    bool publish(const std::wstring& text) {
        if (!owner_) return false;
        constexpr DWORD do_not_monitor = 1;
        const auto exclusion = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
        auto policy = clipboard_memory(&do_not_monitor, sizeof(do_not_monitor));
        auto replacement = clipboard_memory(text.c_str(), (text.size() + 1) * sizeof(wchar_t));
        if (!exclusion || !policy || !replacement) return false;
        const auto previous_owner = GetClipboardOwner();
        DWORD_PTR ignored{};
        if (previous_owner && !SendMessageTimeoutW(previous_owner, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, message_timeout, &ignored))
            return false;
        bool published;
        {
            OpenedClipboard lock(owner_);
            if (!lock.open || GetClipboardOwner() != previous_owner || !original_.capture(1024 * 1024) || !EmptyClipboard()) return false;
            published = publish_clipboard_format(exclusion, policy) && publish_clipboard_format(CF_UNICODETEXT, replacement);
            borrowed_ = true;
        }
        // Closing the clipboard can add synthesized text formats and advance its sequence number.
        sequence_ = GetClipboardSequenceNumber();
        return published;
    }

    void service_messages() const {
        // Deliver sent clipboard-owner messages when another app copies during this operation.
        MSG pending{};
        PeekMessageW(&pending, owner_, 0, 0, PM_NOREMOVE);
    }

    bool owns_contents() const {
        return borrowed_ && GetClipboardOwner() == owner_ && GetClipboardSequenceNumber() == sequence_;
    }

private:
    HWND owner_{};
    DWORD sequence_{};
    bool borrowed_{};
    TextClipboardSnapshot original_;
};

bool is_chromium_or_electron_window(const EditableSelection& target) {
    wchar_t window_class[64]{};
    const auto length = GetClassNameW(target.window, window_class, static_cast<int>(std::size(window_class)));
    const std::wstring_view cls(window_class, static_cast<size_t>(length));
    if (cls != L"Chrome_WidgetWin_1" && cls != L"Chrome_WidgetWin_0") return false;
    const auto handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, target.process);
    if (!handle) return false;
    wchar_t path[1024];
    DWORD size = static_cast<DWORD>(std::size(path));
    const bool read = QueryFullProcessImageNameW(handle, 0, path, &size) != FALSE;
    CloseHandle(handle);
    if (!read) return false;
    const std::wstring_view full(path, size);
    const auto slash = full.find_last_of(L"\\/");
    const auto executable = slash == full.npos ? full : full.substr(slash + 1);
    static constexpr std::wstring_view kApps[] = {
        L"msedge.exe", L"chrome.exe", L"brave.exe", L"vivaldi.exe", L"opera.exe", L"arc.exe",
        L"code.exe", L"code - insiders.exe", L"cursor.exe", L"windsurf.exe", L"trae.exe",
        L"slack.exe", L"discord.exe", L"notion.exe", L"feishu.exe", L"lark.exe",
        L"dingtalk.exe", L"obsidian.exe", L"teams.exe", L"ms-teams.exe", L"qq.exe",
    };
    for (const auto app : kApps) {
        if (CompareStringOrdinal(executable.data(), static_cast<int>(executable.size()),
                                 app.data(), static_cast<int>(app.size()), TRUE) == CSTR_EQUAL)
            return true;
    }
    return false;
}

void send_ctrl_key(WORD vk) {
    INPUT inputs[4]{};
    inputs[0].type = INPUT_KEYBOARD; inputs[0].ki.wVk = VK_CONTROL;
    inputs[1].type = INPUT_KEYBOARD; inputs[1].ki.wVk = vk;
    inputs[2].type = INPUT_KEYBOARD; inputs[2].ki.wVk = vk; inputs[2].ki.dwFlags = KEYEVENTF_KEYUP;
    inputs[3].type = INPUT_KEYBOARD; inputs[3].ki.wVk = VK_CONTROL; inputs[3].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(4, inputs, sizeof(INPUT));
}

bool matches_edit(const std::optional<AutomationEdit>& edit, const EditableSelection& target) {
    return edit && edit->value == target.value && edit->first == target.first && edit->last == target.last;
}

std::optional<ReplaceSelectionStatus> paste_chromium_selection(const EditableSelection& target, const std::wstring& text,
                                                               const std::wstring& expected, std::stop_token stop) {
    using Status = ReplaceSelectionStatus;
    if (!selection_copy_stays_local()) return {};
    const std::unique_lock serial(translation_clipboard_mutex(), std::try_to_lock);
    if (!serial.owns_lock()) return Status::Failed;
    if (stop.stop_requested()) return Status::Canceled;
    PasteClipboard clipboard;
    if (!clipboard.publish(text)) return {};
    const auto edit = read_automation_edit(target);
    if (!matches_edit(edit, target)) return Status::TargetChanged;
    clipboard.service_messages();
    if (stop.stop_requested()) return Status::Canceled;
    if (!clipboard.owns_contents()) return Status::Failed;
    if (!focused(target)) return Status::TargetChanged;

    // Chromium/Electron routes WM_APPCOMMAND(APPCOMMAND_PASTE) to the focused renderer and records native undo.
    DWORD_PTR accepted{};
    const bool appcmd_ok = SendMessageTimeoutW(target.window, WM_APPCOMMAND, reinterpret_cast<WPARAM>(target.window),
                                               MAKELPARAM(0, APPCOMMAND_PASTE), SMTO_ABORTIFHUNG, message_timeout, &accepted) && accepted;
    if (!appcmd_ok) {
        if (!target.automation_multiline) return Status::Failed;
        if (target.whole()) {
            send_ctrl_key('A');
            Sleep(25);
            if (!focused(target)) return Status::TargetChanged;
        }
        send_ctrl_key('V');
    }
    const auto deadline = GetTickCount64() + 450;
    do {
        clipboard.service_messages();
        if (edit->writer && !target.automation_multiline) {
            const auto result = pattern_value(*edit->writer.Get());
            if (!result) return Status::Failed;
            const auto actual = text_view(result->get());
            if (actual == expected) return Status::Complete;
            if (actual != target.value) return Status::Failed;
        } else {
            // For multiline contenteditable/textarea controls, allow the renderer ~180ms to consume the paste.
            Sleep(180);
            clipboard.service_messages();
            return focused(target) ? Status::Complete : Status::Failed;
        }
        Sleep(15);
    } while (GetTickCount64() < deadline);
    return Status::Failed;
}

ReplaceSelectionStatus replace_automation(const EditableSelection& target, const std::wstring& text, std::stop_token stop) {
    using Status = ReplaceSelectionStatus;
    if (!target.automation_multiline && text.find_first_of(L"\r\n") != text.npos) return Status::InvalidText;
    Apartment apartment;
    if (FAILED(apartment.result)) return Status::Failed;
    auto edit = read_automation_edit(target);
    if (!matches_edit(edit, target)) return Status::TargetChanged;
    auto expected = target.value;
    const auto first = target.whole() ? 0 : target.first;
    const auto last = target.whole() ? expected.size() : target.last;
    expected.replace(first, last - first, text);
    if (expected.size() > value_limit) return Status::InvalidText;
    if (stop.stop_requested()) return Status::Canceled;
    if (expected == target.value) return Status::Complete;
    if (target.automation_multiline || (!target.whole() && is_chromium_or_electron_window(target))) {
        if (const auto pasted = paste_chromium_selection(target, text, expected, stop)) return *pasted;
        if (target.automation_multiline) return Status::Failed;
        edit = read_automation_edit(target);
        if (!matches_edit(edit, target)) return Status::TargetChanged;
    }
    if (!edit->writer) return Status::Failed;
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

std::optional<EditableSelection> editable_input(HWND foreground, HWND expected_control, bool* privacy_blocked) {
    if (privacy_blocked) *privacy_blocked = false;
    if (!foreground || GetForegroundWindow() != foreground) return {};
    EditableSelection target;
    target.window = foreground;
    target.thread = GetWindowThreadProcessId(foreground, &target.process);
    if (!target.thread || target.process == GetCurrentProcessId()) return {};
    if (!allows_external_text(target.process)) {
        if (privacy_blocked) *privacy_blocked = true;
        return {};
    }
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

RichEditUndoPlan rich_edit_undo_plan(HWND control, const std::wstring& replacement) {
    if (std::ranges::all_of(replacement, [](wchar_t c) { return c < 128; })) return RichEditUndoPlan::Replace;
    const auto style = edit_message(control, EM_GETEDITSTYLE);
    if (!style) return RichEditUndoPlan::Copy;
    if ((*style & SES_BIDI) || preserves_simple_rich_undo(control, replacement)) return RichEditUndoPlan::Replace;
    return rich_edit_has_empty_history(control) ? RichEditUndoPlan::EnableBidi : RichEditUndoPlan::Copy;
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
    if (!focused(selection) || !allows_external_text(selection.process)) return Status::TargetChanged;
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
    const auto plan = selection.rich ? rich_edit_undo_plan(selection.control, text) : RichEditUndoPlan::Replace;
    const auto unchanged = [&] {
        return focused(selection) && read_value(selection.control, selection.rich) == selection.value &&
               read_range(selection.control) == std::pair{selection.first, selection.last} && focused(selection);
    };
    if (!unchanged()) return Status::TargetChanged;
    if (stop.stop_requested()) return Status::Canceled;
    if (plan == RichEditUndoPlan::Copy) return Status::PreserveUndo;
    if (plan == RichEditUndoPlan::EnableBidi) {
        if (!rich_edit_has_empty_history(selection.control) || !edit_message(selection.control, EM_SETEDITSTYLE, SES_BIDI, SES_BIDI))
            return Status::PreserveUndo;
        const auto style = edit_message(selection.control, EM_GETEDITSTYLE);
        if (!style || !(*style & SES_BIDI)) return Status::PreserveUndo;
        if (!unchanged()) return Status::TargetChanged;
        if (stop.stop_requested()) return Status::Canceled;
    }
    if (selection.whole()) {
        if (!edit_message(selection.control, EM_SETSEL, first, last)) return Status::Failed;
        const auto active = read_range(selection.control);
        if (!active || active->first != first || active->second != last ||
            read_value(selection.control, selection.rich) != selection.value || !focused(selection)) return Status::TargetChanged;
        if (stop.stop_requested()) {
            edit_message(selection.control, EM_SETSEL, selection.first, selection.last);
            return Status::Canceled;
        }
    }
    if (!edit_message(selection.control, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(text.c_str()))) return Status::Failed;
    return read_value(selection.control, selection.rich) == expected ? Status::Complete : Status::Failed;
}

} // namespace wsnip::win
