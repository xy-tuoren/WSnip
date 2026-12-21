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

bool contains_ci(std::wstring_view haystack, std::wstring_view needle) {
    if (needle.empty() || haystack.size() < needle.size()) return false;
    for (size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
        if (CompareStringOrdinal(haystack.data() + i, static_cast<int>(needle.size()),
                                 needle.data(), static_cast<int>(needle.size()), TRUE) == CSTR_EQUAL)
            return true;
    }
    return false;
}

bool matches_any_token_ci(std::wstring_view value, std::initializer_list<std::wstring_view> tokens) {
    if (value.empty()) return false;
    for (const auto token : tokens) {
        if (contains_ci(value, token)) return true;
    }
    return false;
}

std::wstring_view view(BSTR value) { return value ? std::wstring_view(value, SysStringLen(value)) : std::wstring_view{}; }

} // namespace

ClipboardTarget classify_clipboard_target(std::wstring_view executable, std::wstring_view window_class) {
    if (one_of(window_class, {L"ConsoleWindowClass", L"CASCADIA_HOSTING_WINDOW_CLASS", L"VirtualConsoleClass", L"mintty"}) ||
        one_of(executable, {
            L"WindowsTerminal.exe", L"wt.exe", L"wezterm-gui.exe", L"alacritty.exe", L"mintty.exe", L"rio.exe",
            L"Hyper.exe", L"Tabby.exe", L"Wave.exe", L"WaveTerm.exe", L"warp.exe", L"electerm.exe",
            L"WindTerm.exe", L"Termius.exe", L"MobaXterm.exe", L"putty.exe", L"Cmder.exe",
            L"ConEmu.exe", L"ConEmu64.exe", L"kitty.exe", L"ghostty.exe", L"cmd.exe", L"powershell.exe", L"pwsh.exe"
        }))
        return ClipboardTarget::Terminal;
    if (one_of(executable, {
            L"Code.exe", L"Code - Insiders.exe", L"VSCodium.exe", L"Cursor.exe", L"Windsurf.exe",
            L"Trae.exe", L"Kiro.exe", L"Antigravity.exe", L"Positron.exe", L"Void.exe", L"Zed.exe",
            L"devenv.exe", L"idea64.exe", L"pycharm64.exe", L"clion64.exe", L"webstorm64.exe",
            L"goland64.exe", L"rider64.exe", L"rubymine64.exe", L"phpstorm64.exe", L"datagrip64.exe",
            L"studio64.exe", L"fleet.exe", L"sublime_text.exe", L"neovide.exe", L"emacs.exe"
        }))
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
    if (matches_any_token_ci(class_name, {L"monaco-editor", L"chat-input", L"composer-input", L"quick-input", L"search-input"}) ||
        matches_any_token_ci(automation_id, {L"monaco-editor", L"chat-input", L"composer-input"}))
        return false;
    return matches_any_token_ci(automation_id, {L"xterm-helper-textarea", L"xterm", L"terminal", L"jediterm", L"conpty"}) ||
           matches_any_token_ci(class_name, {L"xterm-helper-textarea", L"xterm", L"integrated-terminal", L"terminal-wrapper",
                                             L"terminal-container", L"jediterm", L"TermView"});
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
                          UIA_NamePropertyId, UIA_IsPasswordPropertyId, UIA_ControlTypePropertyId}) {
        if (FAILED(cache->AddProperty(property))) return false;
    }
    ComPtr<IUIAutomationElement> element;
    if (FAILED(automation->GetFocusedElementBuildCache(cache.Get(), &element)) || !element) return false;
    BOOL secret = TRUE;
    int focused_process{};
    if (FAILED(element->get_CachedProcessId(&focused_process)) || static_cast<DWORD>(focused_process) != process ||
        FAILED(element->get_CachedIsPassword(&secret)) || secret || foreground != GetForegroundWindow()) return false;

    const auto inspect_element = [](IUIAutomationElement* node, bool allow_name_hint) -> int {
        // Returns +1 for terminal, -1 for non-terminal editor/chat, 0 for unknown.
        BSTR class_name{}, automation_id{}, name{};
        node->get_CachedClassName(&class_name);
        node->get_CachedAutomationId(&automation_id);
        node->get_CachedName(&name);
        const auto cls = view(class_name);
        const auto aid = view(automation_id);
        const auto nm = view(name);
        int verdict = 0;
        if (matches_any_token_ci(cls, {L"monaco-editor", L"chat-input", L"composer-input", L"quick-input", L"search-input"}) ||
            matches_any_token_ci(aid, {L"monaco-editor", L"chat-input", L"composer-input"})) {
            verdict = -1;
        } else if (is_terminal_input(cls, aid) ||
                   (allow_name_hint && matches_any_token_ci(nm, {L"Terminal", L"终端", L"PowerShell", L"Command Prompt", L"bash", L"zsh"}))) {
            verdict = 1;
        }
        SysFreeString(class_name);
        SysFreeString(automation_id);
        SysFreeString(name);
        return verdict;
    };

    if (const int direct = inspect_element(element.Get(), true); direct != 0) return direct > 0;

    // Walk up to 8 UIA ancestor levels to catch JetBrains JediTerm, Visual Studio Terminal,
    // Electron/Chromium wrapped xterm containers, and custom terminal canvases.
    ComPtr<IUIAutomationTreeWalker> walker;
    if (FAILED(automation->get_RawViewWalker(&walker)) || !walker) return false;
    ComPtr<IUIAutomationElement> current = element;
    for (int depth = 0; depth < 8 && current; ++depth) {
        if (foreground != GetForegroundWindow()) return false;
        ComPtr<IUIAutomationElement> parent;
        if (FAILED(walker->GetParentElementBuildCache(current.Get(), cache.Get(), &parent)) || !parent) break;
        int parent_pid{};
        if (FAILED(parent->get_CachedProcessId(&parent_pid)) || static_cast<DWORD>(parent_pid) != process) break;
        if (const int v = inspect_element(parent.Get(), depth < 3); v != 0) return v > 0;
        current = std::move(parent);
    }
    return false;
}

} // namespace wsnip::win
