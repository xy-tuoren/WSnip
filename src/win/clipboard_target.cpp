#include "win/clipboard_target.hpp"
#include "win/graphics.hpp"

#include <oleauto.h>
#include <uiautomationclient.h>

namespace wsnip::win {
namespace {

bool one_of(std::wstring_view value, std::initializer_list<std::wstring_view> choices) {
    if (value.empty()) return false;
    return std::ranges::any_of(choices, [&](std::wstring_view choice) {
        return CompareStringOrdinal(value.data(), static_cast<int>(value.size()),
                                    choice.data(), static_cast<int>(choice.size()), TRUE) == CSTR_EQUAL;
    });
}

std::wstring_view view(BSTR value) { return value ? std::wstring_view(value, SysStringLen(value)) : std::wstring_view{}; }

} // namespace

ClipboardTarget classify_clipboard_target(std::wstring_view executable, std::wstring_view window_class) {
    if (one_of(window_class, {L"ConsoleWindowClass", L"CASCADIA_HOSTING_WINDOW_CLASS"}) ||
        one_of(executable, {L"WindowsTerminal.exe", L"wezterm-gui.exe", L"alacritty.exe", L"mintty.exe", L"rio.exe"}))
        return ClipboardTarget::Terminal;
    if (one_of(executable, {L"Code.exe", L"Code - Insiders.exe", L"VSCodium.exe", L"Cursor.exe", L"Windsurf.exe"}))
        return ClipboardTarget::Editor;
    return ClipboardTarget::Image;
}

ClipboardTarget clipboard_target(HWND window, DWORD process) {
    if (!window || !process || process == GetCurrentProcessId()) return ClipboardTarget::Image;
    wchar_t window_class[128]{};
    const auto length = GetClassNameW(window, window_class, static_cast<int>(std::size(window_class)));
    const std::wstring_view name(window_class, static_cast<size_t>(length));
    if (classify_clipboard_target({}, name) == ClipboardTarget::Terminal) return ClipboardTarget::Terminal;
    if (const auto handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process)) {
        wchar_t path[1024];
        DWORD size = static_cast<DWORD>(std::size(path));
        const auto ok = QueryFullProcessImageNameW(handle, 0, path, &size);
        CloseHandle(handle);
        if (ok) {
            const std::wstring_view full(path, size);
            const auto separator = full.find_last_of(L"\\/");
            return classify_clipboard_target(separator == full.npos ? full : full.substr(separator + 1), name);
        }
    }
    return ClipboardTarget::Image;
}

bool is_terminal_input(std::wstring_view class_name, std::wstring_view automation_id) {
    constexpr auto input = L"xterm-helper-textarea";
    if (automation_id == input) return true;
    while (!class_name.empty()) {
        const auto end = class_name.find(L' ');
        if (class_name.substr(0, end) == input) return true;
        if (end == class_name.npos) return false;
        class_name.remove_prefix(end + 1);
    }
    return false;
}

bool focused_terminal_input(HWND foreground, DWORD process) {
    if (foreground != GetForegroundWindow() || FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return false;
    struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
    constexpr GUID automation_class{0xe22ad333, 0xb25f, 0x460c, {0x83, 0xd0, 0x05, 0x81, 0x10, 0x73, 0x95, 0xc9}};
    ComPtr<IUIAutomation2> automation;
    if (FAILED(CoCreateInstance(automation_class, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&automation)))) return false;
    automation->put_ConnectionTimeout(160);
    automation->put_TransactionTimeout(210);
    ComPtr<IUIAutomationCacheRequest> cache;
    if (FAILED(automation->CreateCacheRequest(&cache)) ||
        FAILED(cache->put_AutomationElementMode(AutomationElementMode_None))) return false;
    for (auto property : {UIA_ProcessIdPropertyId, UIA_ClassNamePropertyId, UIA_AutomationIdPropertyId,
                          UIA_IsPasswordPropertyId, UIA_ControlTypePropertyId}) {
        if (FAILED(cache->AddProperty(property))) return false;
    }
    ComPtr<IUIAutomationElement> element;
    if (FAILED(automation->GetFocusedElementBuildCache(cache.Get(), &element)) || !element) return false;
    BOOL secret = TRUE;
    int focused_process{};
    CONTROLTYPEID type{};
    if (FAILED(element->get_CachedProcessId(&focused_process)) || static_cast<DWORD>(focused_process) != process ||
        FAILED(element->get_CachedIsPassword(&secret)) || secret || FAILED(element->get_CachedControlType(&type)) ||
        type != UIA_EditControlTypeId || foreground != GetForegroundWindow()) return false;
    BSTR class_name{}, automation_id{};
    element->get_CachedClassName(&class_name);
    element->get_CachedAutomationId(&automation_id);
    const bool terminal = is_terminal_input(view(class_name), view(automation_id));
    SysFreeString(class_name);
    SysFreeString(automation_id);
    return terminal;
}

} // namespace wsnip::win
