#include "win/translation_selection.hpp"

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

std::wstring selected_text(HWND foreground, const RECT* required_area) {
    if (!foreground || foreground != GetForegroundWindow()) return {};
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
    if (FAILED(automation->GetFocusedElement(&element)) || !element) return {};
    BOOL secret = TRUE;
    int focused_process{};
    if (FAILED(element->get_CurrentIsPassword(&secret)) || secret ||
        FAILED(element->get_CurrentProcessId(&focused_process)) || static_cast<DWORD>(focused_process) != process) return {};
    ComPtr<IUIAutomationTextPattern> pattern;
    if (FAILED(element->GetCurrentPatternAs(UIA_TextPatternId, IID_PPV_ARGS(&pattern))) || !pattern) return {};
    ComPtr<IUIAutomationTextRangeArray> ranges;
    int count{};
    if (FAILED(pattern->GetSelection(&ranges)) || !ranges || FAILED(ranges->get_Length(&count)) || count <= 0) return {};
    std::wstring result;
    bool selection_near = !required_area;
    for (int i = 0; i < std::min(count, 16); ++i) {
        ComPtr<IUIAutomationTextRange> range;
        if (FAILED(ranges->GetElement(i, &range)) || !range) continue;
        BSTR text{};
        if (SUCCEEDED(range->GetText(translation_text_limit + 1 - static_cast<int>(result.size()), &text)) && text && SysStringLen(text)) {
            if (!selection_near && required_area) selection_near = range_near(*range.Get(), *required_area);
            if (!result.empty()) result += L"\r\n";
            result.append(text, SysStringLen(text));
        }
        SysFreeString(text);
        if (result.size() > translation_text_limit) return {};
    }
    if (!selection_near || foreground != GetForegroundWindow() || result.find_first_not_of(L" \t\r\n") == result.npos) return {};
    return result;
}

} // namespace wsnip::win
