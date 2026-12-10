#include "win/translation_selection.hpp"
#include "win/translation_selection_copy.hpp"

#include "win/graphics.hpp"
#include "win/translation_service.hpp"

#include <uiautomationclient.h>
#include <oleauto.h>

namespace wsnip::win {
namespace {

bool range_near(IUIAutomationTextRange& range, const RECT& area) {
    SAFEARRAY* bounds{};
    if (FAILED(range.GetBoundingRectangles(&bounds)) || !bounds) return false;
    struct Release { SAFEARRAY* array; ~Release() { SafeArrayDestroy(array); } } release{bounds};
    if (SafeArrayGetDim(bounds) != 1 || SafeArrayGetElemsize(bounds) != sizeof(double)) return false;
    LONG first{}, last{};
    if (FAILED(SafeArrayGetLBound(bounds, 1, &first)) || FAILED(SafeArrayGetUBound(bounds, 1, &last))) return false;
    const auto count = static_cast<int64_t>(last) - first + 1;
    if (count <= 0 || count % 4 || count > 16384) return false;
    void* raw{};
    if (FAILED(SafeArrayAccessData(bounds, &raw))) return false;
    const auto* pixels = static_cast<const double*>(raw);
    bool intersects = false;
    for (int64_t i = 0; pixels && i < count && !intersects; i += 4) {
        const auto x = pixels[i], y = pixels[i + 1], width = pixels[i + 2], height = pixels[i + 3];
        intersects = width > 0 && height > 0 && x < area.right && x + width > area.left && y < area.bottom && y + height > area.top;
    }
    SafeArrayUnaccessData(bounds);
    return intersects;
}

} // namespace

bool private_translation_image(std::wstring_view image_path) {
    const auto name = image_path.substr(image_path.find_last_of(L"\\/") + 1);
    constexpr std::wstring_view private_names[]{
        L"1Password.exe", L"AgileBits.OnePassword.Desktop.exe", L"Bitwarden.exe", L"Dashlane.exe",
        L"Enpass.exe", L"KeePass.exe", L"KeePassXC.exe", L"LastPass.exe", L"CredentialUIBroker.exe"
    };
    for (const auto candidate : private_names) {
        if (name.size() == candidate.size() && CompareStringOrdinal(name.data(), static_cast<int>(name.size()),
            candidate.data(), static_cast<int>(candidate.size()), TRUE) == CSTR_EQUAL) return true;
    }
    return false;
}

bool allows_external_text(DWORD process) {
    if (!process || process == GetCurrentProcessId()) return false;
    const auto handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process);
    if (!handle) return false;
    // A vault's visible notes and usernames are often reported as ordinary text controls.
    // Identify its owning executable before asking UI Automation or a native Edit for text.
    wchar_t path[32768];
    DWORD length = static_cast<DWORD>(std::size(path));
    const bool found = QueryFullProcessImageNameW(handle, 0, path, &length) != FALSE;
    CloseHandle(handle);
    return found && length && !private_translation_image({path, length});
}

HWND foreground_text_focus(HWND foreground) {
    if (!foreground || GetForegroundWindow() != foreground) return nullptr;
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    DWORD process{}, focused_process{};
    const auto thread = GetWindowThreadProcessId(foreground, &process);
    if (!thread || !GetGUIThreadInfo(thread, &info) || !info.hwndFocus || GetAncestor(info.hwndFocus, GA_ROOT) != foreground ||
        !GetWindowThreadProcessId(info.hwndFocus, &focused_process) || focused_process != process) return nullptr;
    return info.hwndFocus;
}

namespace {
bool public_element(IUIAutomationElement& element, DWORD process) {
    BOOL secret = TRUE;
    int owner{};
    return SUCCEEDED(element.get_CurrentProcessId(&owner)) && static_cast<DWORD>(owner) == process &&
           SUCCEEDED(element.get_CurrentIsPassword(&secret)) && !secret;
}

// A value (including empty) means the provider answered. Missing means selection support was unavailable.
std::optional<std::wstring> automation_selection(IUIAutomationElement& element, const RECT* required_area) {
    ComPtr<IUIAutomationTextPattern> pattern;
    if (FAILED(element.GetCurrentPatternAs(UIA_TextPatternId, IID_PPV_ARGS(&pattern))) || !pattern) return {};
    ComPtr<IUIAutomationTextRangeArray> ranges;
    int count{};
    if (FAILED(pattern->GetSelection(&ranges)) || !ranges || FAILED(ranges->get_Length(&count)) || count <= 0) return {};
    if (count > 16) return std::wstring{};
    std::wstring result;
    bool selection_near = !required_area;
    for (int i = 0; i < count; ++i) {
        ComPtr<IUIAutomationTextRange> range;
        if (FAILED(ranges->GetElement(i, &range)) || !range) return {};
        BSTR text{};
        if (FAILED(range->GetText(translation_text_limit + 1 - static_cast<int>(result.size()), &text))) {
            SysFreeString(text);
            return {};
        }
        if (text && SysStringLen(text)) {
            if (!selection_near && required_area) selection_near = range_near(*range.Get(), *required_area);
            if (!result.empty()) result += L"\r\n";
            result.append(text, SysStringLen(text));
        }
        SysFreeString(text);
        if (result.size() > translation_text_limit) return std::wstring{};
    }
    if (!selection_near || result.find_first_not_of(L" \t\r\n") == result.npos || result.find(L'\0') != result.npos) return std::wstring{};
    return result;
}

std::wstring read_selection(HWND foreground, HWND focus, const RECT* required_area, bool allow_copy, std::stop_token stop) {
    if (stop.stop_requested() || !foreground || GetForegroundWindow() != foreground ||
        (focus && focus != foreground_text_focus(foreground))) return {};
    DWORD process{};
    GetWindowThreadProcessId(foreground, &process);
    if (!allows_external_text(process) || FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return {};
    struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
    constexpr GUID automation_class{0xe22ad333, 0xb25f, 0x460c, {0x83, 0xd0, 0x05, 0x81, 0x10, 0x73, 0x95, 0xc9}};
    ComPtr<IUIAutomation2> automation;
    if (FAILED(CoCreateInstance(automation_class, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&automation)))) return {};
    automation->put_ConnectionTimeout(160);
    automation->put_TransactionTimeout(260);
    ComPtr<IUIAutomationElement> element;
    if (FAILED(automation->GetFocusedElement(&element)) || !element || !public_element(*element.Get(), process)) return {};
    auto result = automation_selection(*element.Get(), required_area);
    if (allow_copy && focus && (!result || result->empty()) && !stop.stop_requested() && foreground_text_focus(foreground) == focus &&
        same_text_element(*automation.Get(), *element.Get(), process)) {
        if (auto text = scintilla_selection(foreground, focus, stop)) result = std::move(text);
    }
    if (!result && allow_copy && focus) result = copy_focused_selection(foreground, focus, process, *automation.Get(), *element.Get(), stop);
    if (!result || result->empty() || stop.stop_requested() || !same_text_element(*automation.Get(), *element.Get(), process) ||
        GetForegroundWindow() != foreground || (focus && foreground_text_focus(foreground) != focus)) return {};
    return std::move(*result);
}
} // namespace

bool same_text_element(IUIAutomation& automation, IUIAutomationElement& initial, DWORD process) {
    ComPtr<IUIAutomationElement> current;
    BOOL same = FALSE;
    return SUCCEEDED(automation.GetFocusedElement(&current)) && current && public_element(*current.Get(), process) &&
           SUCCEEDED(automation.CompareElements(&initial, current.Get(), &same)) && same;
}

std::wstring selected_text(HWND foreground, const RECT* required_area) {
    return read_selection(foreground, foreground_text_focus(foreground), required_area, false, {});
}

std::wstring explicit_selected_text(HWND foreground, HWND focus, std::stop_token stop) {
    return read_selection(foreground, focus, nullptr, true, stop);
}

} // namespace wsnip::win
