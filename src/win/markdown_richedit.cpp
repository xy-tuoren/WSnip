#include "win/markdown_richedit.hpp"

#include "core/markdown_runs.hpp"
#include "win/selection_view.hpp"

#include <commctrl.h>
#include <richedit.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <vector>

namespace wsnip::win {
namespace {

constexpr auto rich_font_prop = L"WSnip.RichFont";
constexpr UINT_PTR rich_font_subclass_id = 0x5246;

LRESULT CALLBACK rich_font_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    if (msg == WM_SETFONT) {
        SetPropW(hwnd, rich_font_prop, reinterpret_cast<HANDLE>(wp));
        return DefSubclassProc(hwnd, msg, wp, lp);
    }
    if (msg == WM_GETFONT) {
        if (const auto stored = reinterpret_cast<HFONT>(GetPropW(hwnd, rich_font_prop))) {
            return reinterpret_cast<LRESULT>(stored);
        }
    }
    if (msg == WM_NCDESTROY) {
        RemovePropW(hwnd, rich_font_prop);
        RemoveWindowSubclass(hwnd, rich_font_proc, id);
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

bool ensure_msftedit_loaded() {
    static const HMODULE module = LoadLibraryW(L"Msftedit.dll");
    return module != nullptr;
}

int base_twips_from_font(HWND control, int dpi) {
    int px = dip(15, dpi);
    if (const auto font = reinterpret_cast<HFONT>(SendMessageW(control, WM_GETFONT, 0, 0))) {
        LOGFONTW lf{};
        if (GetObjectW(font, sizeof(lf), &lf) == sizeof(lf) && lf.lfHeight != 0) {
            px = std::abs(lf.lfHeight);
        }
    }
    return std::max(140, MulDiv(px, 1440, std::max(96, dpi)));
}

struct FormatSpan {
    LONG start{};
    LONG end{};
    bool bold{};
    bool code{};
    bool heading{};
};

bool has_markdown_formatting(const std::vector<MarkdownLine>& lines) {
    for (const auto& line : lines) {
        if (line.kind == MarkdownLineKind::Heading ||
            line.kind == MarkdownLineKind::Bullet ||
            line.kind == MarkdownLineKind::CodeLine) {
            return true;
        }
        for (const auto& span : line.spans) {
            if (span.kind != MarkdownSpanKind::Plain) return true;
        }
    }
    return false;
}

} // namespace

const wchar_t* result_richedit_class() {
    return ensure_msftedit_loaded() ? MSFTEDIT_CLASS : L"EDIT";
}

bool is_result_richedit(HWND control) {
    if (!control) return false;
    wchar_t cls[48]{};
    GetClassNameW(control, cls, static_cast<int>(std::size(cls)));
    return _wcsicmp(cls, MSFTEDIT_CLASS) == 0 || _wcsicmp(cls, L"RICHEDIT50W") == 0;
}

void attach_result_richedit(HWND control) {
    if (!is_result_richedit(control)) return;
    SetWindowSubclass(control, rich_font_proc, rich_font_subclass_id, 0);
}

void style_result_richedit(HWND control, const UiTheme& theme, int dpi, bool on_card) {
    if (!is_result_richedit(control)) return;
    attach_result_richedit(control);
    const COLORREF bg = theme.contrast ? GetSysColor(COLOR_WINDOW) : to_colorref(on_card ? theme.card_bg : theme.input_bg);
    const COLORREF fg = theme.contrast ? GetSysColor(COLOR_WINDOWTEXT) : to_colorref(theme.ink_primary);
    SendMessageW(control, EM_SETBKGNDCOLOR, 0, static_cast<LPARAM>(bg));
    CHARFORMAT2W cf{};
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_COLOR | CFM_SIZE;
    cf.crTextColor = fg;
    cf.yHeight = base_twips_from_font(control, dpi);
    SendMessageW(control, EM_SETCHARFORMAT, SCF_DEFAULT, reinterpret_cast<LPARAM>(&cf));
    SendMessageW(control, EM_SETCHARFORMAT, SCF_ALL, reinterpret_cast<LPARAM>(&cf));
    const int margin = dip(6, dpi);
    SendMessageW(control, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(margin, margin));
}

void render_markdown_to_edit(HWND control, std::wstring_view raw_text, const UiTheme& theme, int dpi) {
    if (!control) return;
    if (!is_result_richedit(control)) {
        const std::wstring plain(raw_text);
        SetWindowTextW(control, plain.c_str());
        return;
    }

    const auto lines = parse_result_markdown(raw_text);
    const COLORREF fg = theme.contrast ? GetSysColor(COLOR_WINDOWTEXT) : to_colorref(theme.ink_primary);
    const COLORREF accent = theme.contrast ? GetSysColor(COLOR_HIGHLIGHT) : to_colorref(theme.accent);
    const COLORREF code_bg = theme.contrast ? GetSysColor(COLOR_WINDOW) : to_colorref(theme.card_bg);
    const int base_twips = base_twips_from_font(control, dpi);

    if (lines.empty() || !has_markdown_formatting(lines)) {
        const std::wstring plain(raw_text);
        SendMessageW(control, WM_SETREDRAW, FALSE, 0);
        SetWindowTextW(control, plain.c_str());
        CHARFORMAT2W cf{};
        cf.cbSize = sizeof(cf);
        cf.dwMask = CFM_COLOR | CFM_BOLD | CFM_FACE | CFM_SIZE | CFM_BACKCOLOR;
        cf.crTextColor = fg;
        cf.dwEffects = CFE_AUTOBACKCOLOR;
        cf.yHeight = base_twips;
        wcscpy_s(cf.szFaceName, L"Segoe UI");
        SendMessageW(control, EM_SETCHARFORMAT, SCF_ALL, reinterpret_cast<LPARAM>(&cf));
        SendMessageW(control, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(control, nullptr, FALSE);
        return;
    }

    // Build RichEdit-indexed string (single '\r' between lines so CHARRANGE indices match 1:1).
    std::wstring display;
    display.reserve(raw_text.size() + 32);
    std::vector<FormatSpan> spans;
    spans.reserve(lines.size() * 2);

    for (size_t i = 0; i < lines.size(); ++i) {
        if (i > 0) display.push_back(L'\r');
        const auto& line = lines[i];
        if (line.kind == MarkdownLineKind::Blank) continue;

        const LONG line_start = static_cast<LONG>(display.size());
        if (line.kind == MarkdownLineKind::CodeLine) {
            display += line.code;
            const LONG line_end = static_cast<LONG>(display.size());
            if (line_end > line_start) spans.push_back({line_start, line_end, false, true, false});
            continue;
        }
        if (line.kind == MarkdownLineKind::Bullet) {
            for (int k = 0; k < std::clamp(line.indent, 0, 2); ++k) display += L"  ";
            display += L"• ";
        }
        for (const auto& run : line.spans) {
            const LONG run_start = static_cast<LONG>(display.size());
            display += run.text;
            const LONG run_end = static_cast<LONG>(display.size());
            if (run_end > run_start && run.kind != MarkdownSpanKind::Plain) {
                spans.push_back({run_start, run_end, run.kind == MarkdownSpanKind::Bold,
                                 run.kind == MarkdownSpanKind::InlineCode, false});
            }
        }
        const LONG line_end = static_cast<LONG>(display.size());
        if (line_end > line_start && line.kind == MarkdownLineKind::Heading) {
            spans.push_back({line_start, line_end, true, false, true});
        }
    }

    SendMessageW(control, WM_SETREDRAW, FALSE, 0);
    SetWindowTextW(control, display.c_str());

    CHARFORMAT2W base_cf{};
    base_cf.cbSize = sizeof(base_cf);
    base_cf.dwMask = CFM_COLOR | CFM_BOLD | CFM_FACE | CFM_SIZE | CFM_BACKCOLOR;
    base_cf.crTextColor = fg;
    base_cf.dwEffects = CFE_AUTOBACKCOLOR;
    base_cf.yHeight = base_twips;
    wcscpy_s(base_cf.szFaceName, L"Segoe UI");
    SendMessageW(control, EM_SETCHARFORMAT, SCF_ALL, reinterpret_cast<LPARAM>(&base_cf));

    for (const auto& s : spans) {
        CHARRANGE cr{s.start, s.end};
        SendMessageW(control, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&cr));
        CHARFORMAT2W cf{};
        cf.cbSize = sizeof(cf);
        if (s.heading) {
            cf.dwMask = CFM_BOLD | CFM_SIZE | CFM_COLOR;
            cf.dwEffects = CFE_BOLD;
            cf.yHeight = base_twips + 40;
            cf.crTextColor = fg;
        } else if (s.code) {
            cf.dwMask = CFM_FACE | CFM_COLOR | CFM_BACKCOLOR | CFM_SIZE;
            wcscpy_s(cf.szFaceName, L"Consolas");
            cf.crTextColor = accent;
            cf.crBackColor = code_bg;
            cf.yHeight = std::max(140, base_twips - 15);
        } else if (s.bold) {
            cf.dwMask = CFM_BOLD;
            cf.dwEffects = CFE_BOLD;
        }
        SendMessageW(control, EM_SETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&cf));
    }

    CHARRANGE top{0, 0};
    SendMessageW(control, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&top));
    SendMessageW(control, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(control, nullptr, FALSE);
}

} // namespace wsnip::win
