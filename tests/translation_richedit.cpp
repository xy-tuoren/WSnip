#include "win/translation_selection.hpp"

#include <richedit.h>

#include <memory>
#include <stdexcept>
#include <type_traits>

namespace {
using namespace wsnip::win;
using Window = std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)>;
using Module = std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)>;

void check(bool success, const char* message) {
    if (!success) throw std::runtime_error(message);
}

Window field(const wchar_t* name) {
    Window control(CreateWindowExW(0, name, L"first", WS_CHILD | ES_MULTILINE, 0, 0, 160, 40,
                                   HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr), DestroyWindow);
    check(control != nullptr, "Create the system RichEdit control");
    return control;
}

std::wstring value(HWND field) {
    std::wstring text(static_cast<size_t>(GetWindowTextLengthW(field)) + 1, L'\0');
    text.resize(GetWindowTextW(field, text.data(), static_cast<int>(text.size())));
    return text;
}

void replace_all(HWND field, const std::wstring& text) {
    SendMessageW(field, EM_SETSEL, 0, -1);
    SendMessageW(field, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(text.c_str()));
}

void verify(const wchar_t* name, const std::wstring& translation) {
    // The two system classes and newer Windows versions need not switch engines for the same scripts.
    // Measure native undo and redo on a separate, disposable field before judging the plan.
    auto baseline = field(name);
    replace_all(baseline.get(), L"second");
    replace_all(baseline.get(), translation);
    const bool native_preserves_history = SendMessageW(baseline.get(), EM_UNDO, 0, 0) && value(baseline.get()) == L"second" &&
        SendMessageW(baseline.get(), EM_UNDO, 0, 0) && value(baseline.get()) == L"first";

    auto source = field(name);
    HWND input = source.get();
    const auto plan = rich_edit_undo_plan(input, translation);
    check(plan != RichEditUndoPlan::Copy, "An empty history permits an undoable replacement");
    if (plan == RichEditUndoPlan::EnableBidi) {
        SendMessageW(input, EM_SETEDITSTYLE, SES_BIDI, SES_BIDI);
        check(SendMessageW(input, EM_GETEDITSTYLE, 0, 0) & SES_BIDI, "Enable the shaping engine on the empty field");
        check(rich_edit_undo_plan(input, translation) == RichEditUndoPlan::Replace, "Reuse a prepared RichEdit layout");
    }
    replace_all(input, translation);
    check(SendMessageW(input, EM_CANUNDO, 0, 0) && SendMessageW(input, EM_UNDO, 0, 0) && value(input) == L"first",
          "A single native undo restores the complete original");

    source = field(name);
    input = source.get();
    replace_all(input, L"second");
    // Check both undo-only and redo-only states. Reading the plan must preserve both stacks and the live selection.
    for (const bool redo : {false, true}) {
        if (redo) check(SendMessageW(input, EM_UNDO, 0, 0) != 0, "Create a redo entry");
        const auto before = value(input);
        SendMessageW(input, EM_SETSEL, 1, 3);
        const auto selection = SendMessageW(input, EM_GETSEL, 0, 0);
        const auto style = SendMessageW(input, EM_GETEDITSTYLE, 0, 0);
        const auto expected = native_preserves_history ? RichEditUndoPlan::Replace : RichEditUndoPlan::Copy;
        check(rich_edit_undo_plan(input, translation) == expected, "Choose the result that preserves the existing history");
        check(before == value(input) && selection == SendMessageW(input, EM_GETSEL, 0, 0) && style == SendMessageW(input, EM_GETEDITSTYLE, 0, 0),
              "Leave the live field, selection and edit style intact");
    }
    check(SendMessageW(input, EM_REDO, 0, 0) && value(input) == L"second", "Restore the previous user edit with redo");
    check(SendMessageW(input, EM_UNDO, 0, 0) && value(input) == L"first", "Restore the previous original with undo");
}
} // namespace

void rich_edit_undo_tests() {
    const Module modern(LoadLibraryExW(L"msftedit.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), FreeLibrary);
    const Module legacy(LoadLibraryExW(L"riched20.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), FreeLibrary);
    check(modern && legacy, "Load the two Windows RichEdit controls");
    for (const auto name : {L"RICHEDIT50W", L"RichEdit20W"}) {
        for (const auto text : {L"Simple", L"中文", L"ありがとう", L"한글", L"Tiếng Việt", L"مرحبا\r\nأهلا", L"ภาษาไทย",
                                L"שלום", L"हिन्दी", L"বাংলা", L"ខ្មែរ", L"a\u0301", L"abc\u200f", L"\u064e", L"👩‍💻"})
            verify(name, text);
    }
}
