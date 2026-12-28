#include "win/translation_selection.hpp"
#include "win/translation_selection_copy.hpp"

#include "win/graphics.hpp"
#include "win/clipboard_target.hpp"
#include "core/selection_action_bar.hpp"

#include <cmath>
#include <memory>
#include "win/translation_service.hpp"

#include <uiautomationclient.h>
#include <uiautomationcoreapi.h>
#include <oleauto.h>

namespace wsnip::win {
namespace {

bool range_near(IUIAutomationTextRange& range, const RECT* area, std::vector<double>& geometry) {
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
        intersects = width > 0 && height > 0 && (!area || (x < area->right && x + width > area->left &&
                     y < area->bottom && y + height > area->top));
    }
    struct Unlock { SAFEARRAY* array; ~Unlock() { SafeArrayUnaccessData(array); } } unlock{bounds};
    if (intersects) geometry.assign(pixels, pixels + count);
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

std::vector<int> selection_runtime_id(IUIAutomationElement& element) {
    SAFEARRAY* raw{};
    const auto result = element.GetRuntimeId(&raw);
    std::unique_ptr<SAFEARRAY, decltype(&SafeArrayDestroy)> array(raw, SafeArrayDestroy);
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

namespace {
bool public_element(IUIAutomationElement& element, DWORD process) {
    BOOL secret = TRUE;
    int owner{};
    return SUCCEEDED(element.get_CurrentProcessId(&owner)) && static_cast<DWORD>(owner) == process &&
           SUCCEEDED(element.get_CurrentIsPassword(&secret)) && !secret;
}

struct Apartment {
    bool initialized{SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))};
    ~Apartment() { if (initialized) CoUninitialize(); }
};

ComPtr<IUIAutomation2> create_reader() {
    constexpr GUID automation_class{0xe22ad333, 0xb25f, 0x460c, {0x83, 0xd0, 0x05, 0x81, 0x10, 0x73, 0x95, 0xc9}};
    ComPtr<IUIAutomation2> automation;
    if (FAILED(CoCreateInstance(automation_class, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&automation)))) return {};
    automation->put_ConnectionTimeout(160);
    automation->put_TransactionTimeout(260);
    return automation;
}

SelectionReading automation_selection(IUIAutomationElement& element, const RECT* required_area, SelectionSample& sample) {
    ComPtr<IUIAutomationTextPattern> pattern;
    const auto status = element.GetCurrentPatternAs(UIA_TextPatternId, IID_PPV_ARGS(&pattern));
    if (status == E_NOINTERFACE || status == static_cast<HRESULT>(UIA_E_NOTSUPPORTED) || status == E_NOTIMPL ||
        (SUCCEEDED(status) && !pattern)) return SelectionReading::Unavailable;
    if (FAILED(status)) return SelectionReading::Blocked;
    ComPtr<IUIAutomationTextRangeArray> ranges;
    int count{};
    if (FAILED(pattern->GetSelection(&ranges)) || !ranges || FAILED(ranges->get_Length(&count)))
        return SelectionReading::Blocked;
    if (count == 0) return SelectionReading::Empty;
    if (count != 1) return SelectionReading::Blocked;
    ComPtr<IUIAutomationTextRange> range;
    if (FAILED(ranges->GetElement(0, &range)) || !range) return SelectionReading::Blocked;
    const int limit = required_area ? 16000 : translation_text_limit;
    BSTR text{};
    const auto read = range->GetText(limit + 1, &text);
    struct Release { BSTR value; ~Release() { SysFreeString(value); } } release{text};
    if (FAILED(read)) return SelectionReading::Blocked;
    if (!text || !SysStringLen(text)) return SelectionReading::Empty;
    const std::wstring_view value(text, SysStringLen(text));
    if (value.size() > static_cast<size_t>(limit) || value.find(L'\0') != value.npos) return SelectionReading::Blocked;
    if (value.find_first_not_of(L" \t\r\n") == value.npos) return SelectionReading::Empty;
    if (!range_near(*range.Get(), required_area, sample.bounds) && required_area) return SelectionReading::Empty;
    sample.text.assign(value);
    return SelectionReading::Text;
}

MenuHit public_hit(IUIAutomation& automation, const SelectionGesture& gesture, POINT point) {
    ComPtr<IUIAutomationElement> hit;
    const auto status = automation.ElementFromPoint(point, &hit);
    // Only a provider explicitly lacking hit-testing may fall back to verified Win32 window geometry.
    if (status == E_NOTIMPL || status == static_cast<HRESULT>(UIA_E_NOTSUPPORTED)) {
        const auto window = WindowFromPoint(point);
        if (!window || !IsWindowEnabled(window) || GetAncestor(window, GA_ROOT) != gesture.window ||
            FAILED(automation.ElementFromHandle(window, hit.ReleaseAndGetAddressOf())) || !hit ||
            !menu_copy_context(automation, *hit.Get(), gesture.window)) return MenuHit::None;
        return MenuHit::Native;
    }
    return SUCCEEDED(status) && hit && menu_copy_context(automation, *hit.Get(), gesture.window)
        ? MenuHit::Automation : MenuHit::None;
}

bool same_menu_target(IUIAutomation& automation, IUIAutomationElement& element, const SelectionGesture& gesture,
                      const SelectionSample& before) {
    if (!before.menu_app || !gesture.allow_clipboard || !current_selection_window(gesture) || before.element.empty() ||
        selection_rule(*before.menu_app) != SelectionRule::Enabled || before.menu_hit == MenuHit::None ||
        !menu_copy_context(automation, element, gesture.window) ||
        selection_runtime_id(element) != before.element) return false;
    if (public_hit(automation, gesture, gesture.start) != before.menu_hit ||
        public_hit(automation, gesture, gesture.end) != before.menu_hit) return false;
    return same_text_element(automation, element, gesture.process) && current_selection_window(gesture);
}

std::wstring read_selection(HWND foreground, HWND focus, const RECT* required_area, bool allow_copy, std::stop_token stop,
                            bool* restored_menu_text, std::optional<ShortcutCopy> user_copy = {}) {
    if (restored_menu_text) *restored_menu_text = false;
    if (stop.stop_requested() || !foreground || GetForegroundWindow() != foreground ||
        (focus && focus != foreground_text_focus(foreground)) ||
        (user_copy && (user_copy->window != foreground || user_copy->focus != focus))) return {};
    DWORD process{};
    GetWindowThreadProcessId(foreground, &process);
    Apartment apartment;
    if (!apartment.initialized || !allows_external_text(process)) return {};
    const auto automation = create_reader();
    ComPtr<IUIAutomationElement> element;
    if (!automation || FAILED(automation->GetFocusedElement(&element)) || !element || !public_element(*element.Get(), process)) return {};
    SelectionSample result;
    const auto reading = automation_selection(*element.Get(), required_area, result);
    if (reading == SelectionReading::Blocked) return {};
    bool menu_text = false;
    if (allow_copy && focus && result.text.empty() && !stop.stop_requested() &&
        foreground_text_focus(foreground) == focus && same_text_element(*automation.Get(), *element.Get(), process)) {
        if (auto text = scintilla_selection(foreground, focus, stop)) result.text = std::move(*text);
        else if (user_copy) {
            if (menu_copy_context(*automation.Get(), *element.Get(), foreground))
                result.text = passive_copied_text(foreground, process, user_copy->before, user_copy->after, stop, false);
        } else if (reading == SelectionReading::Unavailable && clipboard_target(foreground, process) != ClipboardTarget::Terminal) {
            auto copied = copy_focused_selection(foreground, focus, process, *automation.Get(), *element.Get(), stop);
            result.text = std::move(copied.text);
            menu_text = copied.restored_menu_text;
        }
    }
    if (result.text.empty() || stop.stop_requested() || !same_text_element(*automation.Get(), *element.Get(), process) ||
        GetForegroundWindow() != foreground || (focus && foreground_text_focus(foreground) != focus)) return {};
    if (restored_menu_text) *restored_menu_text = menu_text;
    return std::move(result.text);
}
} // namespace

bool same_text_element(IUIAutomation& automation, IUIAutomationElement& initial, DWORD process) {
    ComPtr<IUIAutomationElement> current;
    BOOL same = FALSE;
    return SUCCEEDED(automation.GetFocusedElement(&current)) && current && public_element(*current.Get(), process) &&
           SUCCEEDED(automation.CompareElements(&initial, current.Get(), &same)) && same;
}

std::wstring selected_text(HWND foreground, const RECT* required_area) {
    return read_selection(foreground, foreground_text_focus(foreground), required_area, false, {}, nullptr);
}

std::wstring explicit_selected_text(HWND foreground, HWND focus, std::stop_token stop, bool* restored_menu_text,
                                    std::optional<ShortcutCopy> user_copy) {
    return read_selection(foreground, focus, nullptr, true, stop, restored_menu_text, user_copy);
}

bool current_selection_window(const SelectionGesture& gesture) {
    RECT frame{};
    DWORD process{};
    return gesture.window && gesture.focus && gesture.process &&
        GetWindowThreadProcessId(gesture.window, &process) && process == gesture.process &&
        foreground_text_focus(gesture.window) == gesture.focus &&
        GetWindowRect(gesture.window, &frame) && EqualRect(&frame, &gesture.bounds) &&
        GetAncestor(WindowFromPoint(gesture.start), GA_ROOT) == gesture.window &&
        GetAncestor(WindowFromPoint(gesture.end), GA_ROOT) == gesture.window;
}

SelectionSample selection_before_gesture(const SelectionGesture& gesture, std::stop_token stop) {
    if (stop.stop_requested() || !current_selection_window(gesture) || !allows_external_text(gesture.process)) return {};
    Apartment apartment;
    if (!apartment.initialized) return {};
    const auto automation = create_reader();
    ComPtr<IUIAutomationElement> element;
    if (!automation || FAILED(automation->GetFocusedElement(&element)) || !element ||
        !public_element(*element.Get(), gesture.process) || stop.stop_requested()) return {};
    SelectionSample sample;
    sample.element = selection_runtime_id(*element.Get());
    sample.reading = automation_selection(*element.Get(), nullptr, sample);
    sample.completed = GetTickCount64();
    if (gesture.allow_clipboard && sample.reading == SelectionReading::Unavailable && !sample.element.empty() &&
        gesture.clipboard_sequence && clipboard_target(gesture.window, gesture.process) == ClipboardTarget::Image &&
        !stop.stop_requested()) {
        auto app = selection_app(gesture.process);
        if (app && selection_rule(*app) == SelectionRule::Enabled &&
            menu_copy_context(*automation.Get(), *element.Get(), gesture.window)) {
            sample.menu_hit = public_hit(*automation.Get(), gesture, gesture.start);
            if (sample.menu_hit != MenuHit::None) sample.menu_app = std::move(app);
        }
    }
    if (stop.stop_requested() || !current_selection_window(gesture)) return {};
    return sample;
}

GestureSelection selection_after_gesture(const SelectionGesture& gesture, const SelectionSample* before,
                                          std::stop_token stop) {
    if (stop.stop_requested() || !current_selection_window(gesture) || !allows_external_text(gesture.process) ||
        (before && before->reading == SelectionReading::Blocked)) return {};
    Apartment apartment;
    if (!apartment.initialized) return {};
    const auto automation = create_reader();
    if (!automation) return {};
    const auto target = clipboard_target(gesture.window, gesture.process);
    const bool terminal = target == ClipboardTarget::Terminal ||
        (target == ClipboardTarget::Editor && focused_terminal_input(gesture.window, gesture.process));
    const bool observe = before && gesture.allow_clipboard && gesture.clipboard_sequence && gesture.release_sequence;
    const bool menu = observe && before->menu_app && target == ClipboardTarget::Image &&
                      gesture.clipboard_sequence == gesture.release_sequence;
    SelectionInspection policy(before ? before->reading : SelectionReading::Unavailable, terminal && observe, menu);
    DWORD terminal_version = gesture.release_sequence != gesture.clipboard_sequence ? gesture.release_sequence : 0;
    for (const auto delay : SelectionInspection::delays_ms) {
        const auto due = gesture.released + delay;
        while (!stop.stop_requested() && GetTickCount64() < due) Sleep(5);
        if (stop.stop_requested() || !current_selection_window(gesture)) return {};
        ComPtr<IUIAutomationElement> element;
        if (FAILED(automation->GetFocusedElement(&element)) || !element || !public_element(*element.Get(), gesture.process))
            return {};
        SelectionSample sample;
        sample.reading = automation_selection(*element.Get(), &gesture.area, sample);
        if (stop.stop_requested() || !current_selection_window(gesture) ||
            !same_text_element(*automation.Get(), *element.Get(), gesture.process)) return {};
        const auto sequence = GetClipboardSequenceNumber();
        if (terminal && observe && sequence != gesture.clipboard_sequence) {
            if (terminal_version && sequence != terminal_version) return {};
            terminal_version = sequence;
        }
        const bool stale = before && before->completed < gesture.released && !gesture.multi_click &&
            before->reading == SelectionReading::Text && before->text == sample.text &&
            before->bounds == sample.bounds && before->element == selection_runtime_id(*element.Get());
        const bool menu_safe = menu && sample.reading == SelectionReading::Unavailable && gesture.clipboard_sequence == sequence &&
            same_menu_target(*automation.Get(), *element.Get(), gesture, *before);
        const auto step = policy.step(sample.reading, stale, delay == SelectionInspection::delays_ms.back(), menu_safe);
        switch (step) {
        case SelectionStep::Retry: continue;
        case SelectionStep::Stop: return {};
        case SelectionStep::Show:
            if (terminal) sample.text = trim_terminal_selection_lines(sample.text);
            return {std::move(sample.text), 0};
        case SelectionStep::Terminal: {
            if (!terminal_version || (target == ClipboardTarget::Editor && !focused_terminal_input(gesture.window, gesture.process))) return {};
            auto text = passive_copied_text(gesture.window, gesture.process, gesture.clipboard_sequence, terminal_version, stop, true);
            return {std::move(text), terminal_version};
        }
        case SelectionStep::MenuCopy: {
            const MenuCopyRequest request{gesture.clipboard_sequence, [&] {
                if (stop.stop_requested() || !same_menu_target(*automation.Get(), *element.Get(), gesture, *before)) return false;
                SelectionSample recheck;
                return automation_selection(*element.Get(), &gesture.area, recheck) == SelectionReading::Unavailable &&
                       current_selection_window(gesture);
            }};
            auto result = copy_focused_selection(gesture.window, gesture.focus, gesture.process, *automation.Get(),
                                                 *element.Get(), stop, &request);
            if (!result.restored_menu_text || !current_selection_window(gesture)) return {};
            return {std::move(result.text), result.restored_sequence};
        }
        }
    }
    return {};
}

} // namespace wsnip::win
