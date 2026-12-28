#include "win/translation_selection_copy.hpp"
#include "core/selection_action_bar.hpp"
#include "win/translation_clipboard.hpp"
#include "win/translation_selection.hpp"
#include "win/translation_service.hpp"
#include "win/graphics.hpp"

#include <ole2.h>
#include <commctrl.h>
#include <uiautomationclient.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.applicationmodel.datatransfer.h>

#include <algorithm>
#include <cwchar>
#include <thread>

namespace wsnip::win {
namespace {
struct Command {
    HWND target{};
    UINT message{}, id{};
    bool operator==(const Command&) const = default;
};

std::optional<DWORD_PTR> query(HWND control, UINT message) {
    DWORD_PTR value{};
    if (!SendMessageTimeoutW(control, message, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT, 150, &value)) return {};
    return value;
}

// Look for the standard Edit → Copy item. Strip Win32 mnemonic markers and the display-only accelerator.
std::wstring menu_caption(std::wstring_view text) {
    std::wstring result(text.substr(0, text.find(L'\t')));
    const auto suffix = result.rfind(L"(&");
    if (suffix != result.npos && result.size() == suffix + 4 && result.back() == L')') result.resize(suffix);
    std::erase(result, L'&');
    while (!result.empty() && result.back() == L' ') result.pop_back();
    return result;
}

bool caption_is(std::wstring_view caption, std::initializer_list<std::wstring_view> choices) {
    return std::ranges::any_of(choices, [&](std::wstring_view choice) {
        return caption.size() == choice.size() && CompareStringOrdinal(caption.data(), static_cast<int>(caption.size()),
               choice.data(), static_cast<int>(choice.size()), TRUE) == CSTR_EQUAL;
    });
}

} // namespace

std::optional<UINT> edit_menu_copy_id(HMENU menu) {
    if (!menu) return {};
    // A disabled, ambiguous or position-dispatched Copy command is never synthesized as a keystroke.
    std::optional<UINT> found;
    const auto scan = [](HMENU m, int position, MENUITEMINFOW& item, wchar_t (&text)[96]) {
        item.cbSize = sizeof(item);
        item.fMask = MIIM_FTYPE | MIIM_STRING | MIIM_SUBMENU | MIIM_STATE | MIIM_ID;
        item.dwTypeData = text;
        item.cch = static_cast<UINT>(std::size(text));
        return GetMenuItemInfoW(m, position, TRUE, &item) && item.cch < std::size(text) - 1 &&
               !(item.fType & (MFT_SEPARATOR | MFT_OWNERDRAW | MFT_BITMAP));
    };
    const int top_count = GetMenuItemCount(menu);
    if (top_count < 0 || top_count > 32) return 0;
    for (int i = 0; i < top_count; ++i) {
        MENUITEMINFOW root{};
        wchar_t label[96]{};
        if (!scan(menu, i, root, label) || !root.hSubMenu ||
            !caption_is(menu_caption(label), {L"Edit", L"编辑", L"編輯", L"編集", L"Édition", L"Bearbeiten", L"Editar", L"Modifica", L"편집"})) continue;
        if (root.fState & MFS_DISABLED) return 0;
        const int count = GetMenuItemCount(root.hSubMenu);
        if (count < 0 || count > 256) return 0;
        for (int j = 0; j < count; ++j) {
            MENUITEMINFOW item{};
            if (!scan(root.hSubMenu, j, item, label) || item.hSubMenu ||
                !caption_is(menu_caption(label), {L"Copy", L"复制", L"複製", L"拷贝", L"拷貝", L"コピー", L"Copier", L"Kopieren", L"Copiar", L"Copia", L"복사"})) continue;
            MENUINFO style{};
            style.cbSize = sizeof(style);
            style.fMask = MIM_STYLE;
            if (found || (item.fState & MFS_DISABLED) || !item.wID || item.wID > 0xffff ||
                !GetMenuInfo(root.hSubMenu, &style) || (style.dwStyle & MNS_NOTIFYBYPOS)) return 0;
            found = item.wID;
        }
    }
    return found;
}

namespace {
Command copy_command(HWND foreground, HWND focus, IUIAutomation& automation, IUIAutomationElement& element, bool menu_only) {
    wchar_t name[80]{};
    if (!IsWindowVisible(focus) || !IsWindowEnabled(focus) || !GetClassNameW(focus, name, static_cast<int>(std::size(name)))) return {};
    if (!_wcsicmp(name, L"Scintilla")) {
        // SCI_GETSELECTIONEMPTY. Some editors map their Copy menu to Copy Line at an empty caret.
        if (menu_only || query(focus, 2650) != 0) return {};
        return {focus, WM_COPY};
    }
    const bool edit = !_wcsicmp(name, L"Edit") || !_wcsicmp(name, L"RichEdit20W") || !_wcsicmp(name, L"RICHEDIT50W");
    if (edit) {
        if ((GetWindowLongPtrW(focus, GWL_STYLE) & ES_PASSWORD) || query(focus, EM_GETPASSWORDCHAR) != 0) return {};
        const auto selection = query(focus, EM_GETSEL);
        if (!selection || *selection == MAXDWORD || LOWORD(*selection) == HIWORD(*selection)) return {};
    }
    if (!menu_copy_context(automation, element, foreground)) return {};
    if (const auto id = edit_menu_copy_id(GetMenu(foreground)))
        return *id ? Command{foreground, WM_COMMAND, *id} : Command{};
    if (menu_only) return {};
    if (edit) return {focus, WM_COPY};
    CONTROLTYPEID type{};
    if (FAILED(element.get_CurrentControlType(&type)) ||
        (type != UIA_DocumentControlTypeId && type != UIA_TextControlTypeId && type != UIA_EditControlTypeId)) return {};
    UIA_HWND handle{};
    if (FAILED(element.get_CurrentNativeWindowHandle(&handle)) || handle != focus) return {};
    return {focus, WM_COPY};
}

bool local_clipboard_in_sta() {
    // The source app owns Copy and cannot be told to exclude this one write from cloud sync.
    if (FAILED(RoInitialize(RO_INIT_SINGLETHREADED))) return false;
    struct Apartment { ~Apartment() { RoUninitialize(); } } apartment;
    constexpr wchar_t name[] = L"Windows.ApplicationModel.DataTransfer.Clipboard";
    HSTRING_HEADER header{};
    HSTRING string{};
    ComPtr<ABI::Windows::ApplicationModel::DataTransfer::IClipboardStatics2> clipboard;
    boolean roaming = true;
    return SUCCEEDED(WindowsCreateStringReference(name, static_cast<UINT32>(std::size(name) - 1), &header, &string)) &&
           SUCCEEDED(RoGetActivationFactory(string, IID_PPV_ARGS(&clipboard))) &&
           SUCCEEDED(clipboard->IsRoamingEnabled(&roaming)) && !roaming;
}

bool protected_clipboard() {
    for (auto name : {L"ExcludeClipboardContentFromMonitorProcessing", L"CanIncludeInClipboardHistory",
                      L"CanUploadToCloudClipboard", L"Clipboard Viewer Ignore", L"PasswordManager"}) {
        if (IsClipboardFormatAvailable(RegisterClipboardFormatW(name))) return true;
    }
    return false;
}

bool only_plain_text() {
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) return false;
    for (UINT previous = 0;;) {
        SetLastError(ERROR_SUCCESS);
        const auto format = EnumClipboardFormats(previous);
        if (!format) return GetLastError() == ERROR_SUCCESS;
        if (format != CF_UNICODETEXT && format != CF_LOCALE && format != CF_TEXT && format != CF_OEMTEXT) return false;
        previous = format;
    }
}

std::wstring borrowed_text(size_t limit) {
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) return {};
    const auto data = GetClipboardData(CF_UNICODETEXT);
    const auto capacity = std::min<size_t>(GlobalSize(data) / sizeof(wchar_t), limit + 1);
    if (!capacity) return {};
    const auto* text = static_cast<const wchar_t*>(GlobalLock(data));
    if (!text) return {};
    struct Unlock { HGLOBAL handle; ~Unlock() { GlobalUnlock(handle); } } unlock{data};
    const auto end = std::find(text, text + capacity, L'\0');
    if (end == text + capacity) return {};
    const std::wstring_view view(text, static_cast<size_t>(end - text));
    return view.find_first_not_of(L" \t\r\n") != view.npos ? std::wstring(view) : std::wstring{};
}

DWORD clipboard_process() {
    DWORD process{};
    if (const auto owner = GetClipboardOwner()) GetWindowThreadProcessId(owner, &process);
    return process;
}
} // namespace

bool selection_copy_stays_local() {
    // UI Automation runs in an MTA. The Windows Clipboard runtime class requires an STA.
    bool local = false;
    std::thread worker([&] { local = local_clipboard_in_sta(); });
    worker.join();
    return local;
}

bool menu_copy_context(IUIAutomation& automation, IUIAutomationElement& element, HWND foreground) {
    // A text run can be inside a password editor or a spreadsheet cell. Ask for metadata only,
    // in one request per level, and require an unbroken path back to this top-level window.
    DWORD process{};
    ComPtr<IUIAutomationTreeWalker> walker;
    ComPtr<IUIAutomationCacheRequest> cache;
    if (!foreground || !GetWindowThreadProcessId(foreground, &process) ||
        FAILED(automation.get_RawViewWalker(&walker)) || !walker ||
        FAILED(automation.CreateCacheRequest(&cache)) || !cache) return false;
    constexpr PROPERTYID grid_properties[]{UIA_IsGridItemPatternAvailablePropertyId, UIA_IsTableItemPatternAvailablePropertyId,
                                           UIA_IsGridPatternAvailablePropertyId, UIA_IsTablePatternAvailablePropertyId};
    for (auto id : {UIA_ProcessIdPropertyId, UIA_IsPasswordPropertyId, UIA_ControlTypePropertyId, UIA_NativeWindowHandlePropertyId})
        if (FAILED(cache->AddProperty(id))) return false;
    for (auto id : grid_properties) if (FAILED(cache->AddProperty(id))) return false;
    ComPtr<IUIAutomationElement> node;
    if (FAILED(element.BuildUpdatedCache(cache.Get(), &node))) return false;
    for (int depth = 0; node && depth < 20; ++depth) {
        int owner{};
        BOOL password = TRUE;
        CONTROLTYPEID type{};
        UIA_HWND native{};
        if (FAILED(node->get_CachedProcessId(&owner)) || static_cast<DWORD>(owner) != process ||
            FAILED(node->get_CachedIsPassword(&password)) || password ||
            FAILED(node->get_CachedControlType(&type)) || !type ||
            FAILED(node->get_CachedNativeWindowHandle(&native)) ||
            (native && GetAncestor(reinterpret_cast<HWND>(native), GA_ROOT) != foreground)) return false;
        if (!depth && type != UIA_DocumentControlTypeId && type != UIA_TextControlTypeId && type != UIA_EditControlTypeId &&
            type != UIA_CustomControlTypeId && type != UIA_PaneControlTypeId && type != UIA_WindowControlTypeId) return false;
        if (type == UIA_DataGridControlTypeId || type == UIA_TableControlTypeId || type == UIA_DataItemControlTypeId) return false;
        if (type == UIA_ListControlTypeId && native) {
            // The native report view can expose only List, even with columns and cell text.
            const auto list = reinterpret_cast<HWND>(native);
            wchar_t name[64]{};
            if (!GetClassNameW(list, name, static_cast<int>(std::size(name))) ||
                (!_wcsicmp(name, WC_LISTVIEWW) && (GetWindowLongPtrW(list, GWL_STYLE) & LVS_TYPEMASK) == LVS_REPORT)) return false;
        }
        for (auto id : grid_properties) {
            VARIANT value{};
            const auto status = node->GetCachedPropertyValue(id, &value);
            const bool safe = SUCCEEDED(status) && value.vt == VT_BOOL && value.boolVal == VARIANT_FALSE;
            VariantClear(&value);
            if (!safe) return false;
        }
        if (native == foreground) return true;
        ComPtr<IUIAutomationElement> parent;
        if (FAILED(walker->GetParentElementBuildCache(node.Get(), cache.Get(), &parent))) return false;
        node = std::move(parent);
    }
    return false;
}

std::wstring passive_copied_text(HWND source, DWORD process, DWORD original_sequence, DWORD current_sequence,
                                 std::stop_token stop, bool terminal) {
    if (!original_sequence || !current_sequence || original_sequence == current_sequence || stop.stop_requested() ||
        !allows_external_text(process) || GetForegroundWindow() != source) return {};
    const std::unique_lock serial(translation_clipboard_mutex(), std::try_to_lock);
    if (!serial.owns_lock()) return {};
    OpenedClipboard lock(nullptr);
    if (!lock.open || GetClipboardSequenceNumber() != current_sequence || clipboard_process() != process ||
        !only_plain_text() || stop.stop_requested()) return {};
    auto text = borrowed_text(terminal ? 16000 : translation_text_limit);
    if (GetClipboardSequenceNumber() != current_sequence || GetForegroundWindow() != source) return {};
    return terminal ? trim_terminal_selection_lines(text) : std::move(text);
}

BorrowedSelection copy_focused_selection(HWND foreground, HWND focus, DWORD process, IUIAutomation& automation,
                                         IUIAutomationElement& element, std::stop_token stop,
                                         const MenuCopyRequest* menu_only) {
    const auto source_current = [&] {
        return focus && foreground_text_focus(foreground) == focus && same_text_element(automation, element, process) &&
            (!menu_only || (menu_only->still_allowed && menu_only->still_allowed()));
    };
    if (stop.stop_requested() || !source_current()) return {};
    const auto command = copy_command(foreground, focus, automation, element, menu_only != nullptr);
    if (!command.target || (menu_only && command.message != WM_COMMAND) || !selection_copy_stays_local()) return {};
    const std::unique_lock serial(translation_clipboard_mutex(), std::try_to_lock);
    if (!serial.owns_lock()) return {};
    const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> owner{
        CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr), DestroyWindow};
    if (!owner) return {};
    TextClipboardSnapshot original;
    DWORD before{};
    const auto previous = GetClipboardOwner();
    if (previous && !query(previous, WM_NULL)) return {};
    {
        OpenedClipboard lock(owner.get());
        if (!lock.open || previous != GetClipboardOwner() || protected_clipboard() ||
            (menu_only && GetClipboardSequenceNumber() != menu_only->clipboard_sequence) ||
            !original.capture(16 * 1024 * 1024)) return {};
        before = GetClipboardSequenceNumber();
    }
    if (!before || (menu_only && before != menu_only->clipboard_sequence) || stop.stop_requested() || !source_current() ||
        copy_command(foreground, focus, automation, element, menu_only != nullptr) != command ||
        foreground_text_focus(foreground) != focus || GetClipboardSequenceNumber() != before) return {};
    LASTINPUTINFO input{sizeof(input), 0};
    if (!GetLastInputInfo(&input) || stop.stop_requested() || GetClipboardSequenceNumber() != before) return {};
    const auto start = GetTickCount64();
    DWORD_PTR ignored{};
    // EmptyClipboard can synchronously notify a previous owner on this very thread.
    SendMessageTimeoutW(command.target, command.message, command.id, 0, SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT, 200, &ignored);
    // A timed-out receiver may still complete Copy. Observe that one dispatch, never issue a second one.
    const auto delivered = GetClipboardSequenceNumber();
    while (GetTickCount64() - start <= 1500) {
        MSG pending{};
        PeekMessageW(&pending, nullptr, 0, 0, PM_NOREMOVE);
        if (GetClipboardSequenceNumber() != before) {
            // Never wait on UI Automation between a clipboard write and restoration.
            const bool accept = !stop.stop_requested() && GetTickCount64() - start <= 500;
            BorrowedSelection result;
            {
                OpenedClipboard lock(owner.get());
                if (lock.open) {
                    const auto sequence = GetClipboardSequenceNumber();
                    LASTINPUTINFO current{sizeof(current), 0};
                    if (clipboard_process() != process || (delivered != before && sequence != delivered) ||
                        (delivered == before && (!GetLastInputInfo(&current) || current.dwTime != input.dwTime))) return {};
                    // Hold the lock through the owner/sequence check, the read and restoration. Anything copied
                    // by a different application stays in place. A late write is restored but never translated.
                    if (accept && !stop.stop_requested() && foreground_text_focus(foreground) == focus) {
                        try {
                            const bool plain = only_plain_text();
                            if (plain || (!menu_only && !protected_clipboard() && !IsClipboardFormatAvailable(CF_HDROP) &&
                                !IsClipboardFormatAvailable(CF_DIB) && !IsClipboardFormatAvailable(CF_BITMAP) &&
                                !IsClipboardFormatAvailable(RegisterClipboardFormatW(L"PNG")))) {
                                result.text = borrowed_text(menu_only ? 16000 : translation_text_limit);
                                result.restored_menu_text = plain && command.message == WM_COMMAND &&
                                    is_valid_bubble_selection(result.text);
                            }
                        } catch (...) { original.restore(); throw; }
                    }
                    if (!original.restore()) return {};
                    result.restored_sequence = GetClipboardSequenceNumber();
                }
            }
            if (result.restored_sequence) {
                if (stop.stop_requested() || result.text.empty() || !source_current() ||
                    GetClipboardSequenceNumber() != result.restored_sequence || (menu_only && !result.restored_menu_text)) return {};
                return result;
            }
        }
        Sleep(10);
    }
    return {};
}

} // namespace wsnip::win
