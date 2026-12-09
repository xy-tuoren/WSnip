#include "win/translation_selection.hpp"

#include "win/graphics.hpp"
#include "win/translation_service.hpp"

#include <uiautomationclient.h>
#include <oleauto.h>

namespace wsnip::win {

std::wstring selected_text(HWND foreground) {
    if (!foreground || foreground != GetForegroundWindow()) return {};
    DWORD process{};
    GetWindowThreadProcessId(foreground, &process);
    if (!process || process == GetCurrentProcessId() || FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return {};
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
    for (int i = 0; i < std::min(count, 16); ++i) {
        ComPtr<IUIAutomationTextRange> range;
        if (FAILED(ranges->GetElement(i, &range)) || !range) continue;
        BSTR text{};
        if (SUCCEEDED(range->GetText(translation_text_limit + 1 - static_cast<int>(result.size()), &text)) && text && SysStringLen(text)) {
            if (!result.empty()) result += L"\r\n";
            result.append(text, SysStringLen(text));
        }
        SysFreeString(text);
        if (result.size() > translation_text_limit) return {};
    }
    if (foreground != GetForegroundWindow() || result.find_first_not_of(L" \t\r\n") == result.npos) return {};
    return result;
}

} // namespace wsnip::win
