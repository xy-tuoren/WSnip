#include "loopback_http.hpp"
#include "result_picker_layout.hpp"
#include "hosted-desktop/synthetic_view.hpp"

#include "win/messages.hpp"
#include "win/ocr_worker.hpp"
#include "win/annotation_view.hpp"
#include "win/brief_notice.hpp"
#include "win/ocr_window.hpp"
#include "win/screen.hpp"
#include "win/language_picker.hpp"
#include "win/selection_view.hpp"
#include "win/service_json.hpp"
#include "win/shelf_items.hpp"
#include "win/translation_direction.hpp"

#include <cstdio>
#include <future>
#include <oleacc.h>
#include <utility>

namespace {
using namespace wsnip;
using namespace wsnip::tests;
using namespace wsnip::win;
using namespace std::chrono_literals;

struct TestRegistry {
    std::wstring path = L"Software\\WSnip-OcrReviewTest-" + std::to_wstring(GetCurrentProcessId());
    HKEY key{};
    ~TestRegistry() {
        RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
        if (key) RegCloseKey(key);
        RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str());
    }
    void isolate() {
        check(RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &key, nullptr) == ERROR_SUCCESS &&
              RegOverridePredefKey(HKEY_CURRENT_USER, key) == ERROR_SUCCESS, "Isolate result-window preferences");
    }
};

bool wait_for(OcrWindow& panel, auto condition, unsigned ms = 4000, UINT defer = 0) {
    const auto until = GetTickCount64() + ms;
    do {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, defer ? defer - 1 : 0, PM_REMOVE) ||
               (defer && PeekMessageW(&message, nullptr, defer + 1, 0xffff, PM_REMOVE))) {
            if (panel.route(message)) continue;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (condition()) return true;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 16, QS_ALLINPUT);
    } while (GetTickCount64() < until);
    return false;
}

std::wstring caption(HWND control) {
    const int length = GetWindowTextLengthW(control);
    std::wstring value(static_cast<size_t>(length) + 1, L'\0');
    value.resize(static_cast<size_t>(GetWindowTextW(control, value.data(), length + 1)));
    return value;
}

HWND child(HWND window, const wchar_t* kind, const wchar_t* name = nullptr, HWND after = nullptr) {
    const auto control = FindWindowExW(window, after, kind, name);
    check(control != nullptr, "Find the expected review control");
    return control;
}

int font_height(HWND control) {
    LOGFONTW font{};
    const auto handle = reinterpret_cast<HFONT>(SendMessageW(control, WM_GETFONT, 0, 0));
    check(GetObjectW(handle, sizeof(font), &font) != 0, "Read the editor font");
    return -font.lfHeight;
}

void key(WORD code, WORD modifier = 0) {
    INPUT input[4]{};
    UINT size = 0;
    const auto add = [&](WORD vk, DWORD flags) {
        input[size].type = INPUT_KEYBOARD;
        input[size].ki.wVk = vk;
        input[size++].ki.dwFlags = flags;
    };
    if (modifier) add(modifier, 0);
    add(code, 0);
    add(code, KEYEVENTF_KEYUP);
    if (modifier) add(modifier, KEYEVENTF_KEYUP);
    check(SendInput(size, input, sizeof(INPUT)) == size, "Send keyboard input to the review fixture");
}

void name(HWND control, std::wstring_view expected) {
    ComPtr<IAccessible> accessible;
    check(SUCCEEDED(AccessibleObjectFromWindow(control, static_cast<DWORD>(OBJID_CLIENT), IID_IAccessible,
        reinterpret_cast<void**>(accessible.GetAddressOf()))), "Expose the control through MSAA");
    VARIANT self{};
    self.vt = VT_I4;
    self.lVal = CHILDID_SELF;
    BSTR label{};
    const bool matches = SUCCEEDED(accessible->get_accName(self, &label)) && label && expected == label;
    SysFreeString(label);
    check(matches, "Expose a localized accessible name");
}

void merge_state(HWND control, bool checked) {
    check(SendMessageW(control, BM_GETCHECK, 0, 0) == (checked ? BST_CHECKED : BST_UNCHECKED),
          "Reflect the selected paragraph layout on the native button");
    ComPtr<IAccessible> accessible;
    check(SUCCEEDED(AccessibleObjectFromWindow(control, static_cast<DWORD>(OBJID_CLIENT), IID_IAccessible,
        reinterpret_cast<void**>(accessible.GetAddressOf()))), "Expose the merge layout button through MSAA");
    VARIANT self{}, state{};
    self.vt = VT_I4;
    self.lVal = CHILDID_SELF;
    const bool matches = SUCCEEDED(accessible->get_accState(self, &state)) && state.vt == VT_I4 &&
        ((state.lVal & (STATE_SYSTEM_CHECKED | STATE_SYSTEM_PRESSED)) != 0) == checked;
    VariantClear(&state);
    check(matches, "Expose the paragraph layout state through MSAA");
}

Image sample(std::wstring text, std::wstring_view second = {}) {
    Image base(590, 250, 0xffffffffu);
    Graphics graphics;
    check(graphics.open(), "Create the OCR fixture image");
    Document marks;
    Mark mark;
    mark.tool = Tool::Text;
    mark.text = std::move(text);
    mark.from = mark.to = {40, 28};
    mark.size = 34;
    mark.color = 0xff141414u;
    marks.push(std::move(mark));
    if (!second.empty()) {
        Mark continuation;
        continuation.tool = Tool::Text;
        continuation.text = second;
        continuation.from = continuation.to = {40, 68};
        continuation.size = 34;
        continuation.color = 0xff141414u;
        marks.push(std::move(continuation));
    }
    return render_export(graphics, base, base.bounds(), marks);
}

Image wrapped_sample() {
    return sample(L"Windows keeps selected text", L"available during review.");
}

void set_text(HWND editor, std::wstring_view text) {
    SendMessageW(editor, EM_SETSEL, 0, -1);
    SendMessageW(editor, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(text.data()));
}

void verify_controls(OcrWindow& panel, bool chinese, int simulate_dpi = 0) {
    const auto window = panel.window();
    if (simulate_dpi) {
        const auto work = work_area(screen_cursor());
        const auto suggestion = native({work.left + 20, work.top + 20, work.left + 20 + dip(455, simulate_dpi),
                                      work.top + 20 + dip(470, simulate_dpi)});
        SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(simulate_dpi, simulate_dpi), reinterpret_cast<LPARAM>(&suggestion));
    }
    RECT bounds{};
    GetClientRect(window, &bounds);
    MapWindowPoints(window, nullptr, reinterpret_cast<POINT*>(&bounds), 2);
    std::vector<Rect> frames;
    for (auto control = GetWindow(window, GW_CHILD); control; control = GetWindow(control, GW_HWNDNEXT)) {
        if (!IsWindowVisible(control)) continue;
        RECT box{};
        GetWindowRect(control, &box);
        check(intersect(rect(bounds), rect(box)) == rect(box) && !rect(box).empty(), "Keep visible controls inside the client at each tested scale");
        for (const auto prior : frames)
            check(intersect(prior, rect(box)).empty(), "Keep every visible OCR command, edit and selector separate");
        frames.push_back(rect(box));
    }
    const auto source = child(window, L"Edit");
    const auto result = child(window, L"Edit", nullptr, source);
    const auto toggle = child(window, L"Button", chinese ? L"翻译对照" : L"Translation pane");
    const auto merge = child(window, L"Button", chinese ? L"合并段落" : L"Merge paragraphs");
    const auto pin_image = child(window, L"Button", chinese ? L"贴原图" : L"Pin image");
    const auto latex = child(window, L"Button", L"LaTeX…");
    RECT pin_box{}, latex_box{}, preview_box{};
    GetWindowRect(pin_image, &pin_box);
    GetWindowRect(latex, &latex_box);
    GetWindowRect(child(window, L"Static", chinese ? L"原图预览" : L"Source preview"), &preview_box);
    check(preview_box.bottom < pin_box.top && latex_box.bottom < preview_box.top,
          "Place the pin action below the preview and the LaTeX command in the top bar");
    RECT source_box{}, result_box{}, copy_box{}, close_box{};
    GetWindowRect(source, &source_box);
    GetWindowRect(result, &result_box);
    GetWindowRect(child(window, L"Button", chinese ? L"复制译文" : L"Copy translation"), &copy_box);
    GetWindowRect(child(window, L"Button", chinese ? L"关闭" : L"Close"), &close_box);
    check(preview_box.right < source_box.left && source_box.bottom < result_box.top &&
          result_box.bottom < copy_box.top && close_box.top == latex_box.top && copy_box.top == pin_box.top,
          "Keep the image on the left, translation below the source and both copy and pin actions in the footer");
    const auto from = child(window, L"ComboBox", nullptr, child(window, L"ComboBox"));
    const auto swap = child(window, L"Button", chinese ? L"互换语种" : L"Swap languages");
    const auto to = child(window, L"ComboBox", nullptr, from);
    const auto providers = child(window, L"ComboBox", nullptr, to);
    name(source, chinese ? L"识字结果" : L"Source text");
    name(result, chinese ? L"译文" : L"Translation");
    name(toggle, chinese ? L"翻译对照" : L"Translation pane");
    name(merge, chinese ? L"合并段落" : L"Merge paragraphs");
    name(providers, chinese ? L"服务" : L"Service");
    check(SendMessageW(toggle, BM_GETCHECK, 0, 0) == BST_CHECKED, "Expose an active translation pane toggle");
    const auto bounds_of = [](HWND control) { RECT box{}; GetWindowRect(control, &box); return rect(box); };
    const auto settings = child(window, L"Button", chinese ? L"设置…" : L"Settings…");
    const auto dark = child(window, L"Button", chinese ? L"深色外观" : L"Dark mode");
    name(settings, chinese ? L"设置…" : L"Settings…");
    name(dark, chinese ? L"深色外观" : L"Dark mode");
    check(bounds_of(settings).right < bounds_of(dark).left && bounds_of(dark).bottom < preview_box.top &&
          (high_contrast() || GetNextDlgTabItem(window, settings, FALSE) == dark),
          "Keep the review commands visible above the preview and in keyboard order");
    name(swap, chinese ? L"互换语种" : L"Swap languages");
    const auto swap_box = bounds_of(swap);
    check(GetNextDlgTabItem(window, from, FALSE) == swap && GetNextDlgTabItem(window, swap, FALSE) == to &&
          intersect(swap_box, bounds_of(from)).empty() && swap_box.right <= bounds_of(to).left,
          "Keep the language pickers and swap button visible in reading and keyboard order");
    const auto merge_box = bounds_of(merge);
    check(intersect(merge_box, bounds_of(toggle)).empty() && intersect(merge_box, bounds_of(source)).empty() &&
          intersect(merge_box, bounds_of(child(window, L"Static", chinese ? L"原文" : L"Source"))).empty(),
          "Fit both localized header buttons and the source label without overlap");
}

void check_heading_width(HWND label) {
    const auto value = caption(label);
    auto dc = GetDC(label);
    check(dc != nullptr, "Measure the visible review heading");
    const auto old = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(label, WM_GETFONT, 0, 0)));
    SIZE size{};
    const auto measured = GetTextExtentPoint32W(dc, value.c_str(), static_cast<int>(value.size()), &size);
    if (old) SelectObject(dc, old);
    ReleaseDC(label, dc);
    RECT area{};
    check(measured && IsWindowVisible(label) && GetClientRect(label, &area) && area.right >= size.cx && area.bottom >= size.cy,
          "Show the full OCR heading and counts at the selected scale");
}

void review_header(HWND owner, Point anchor) {
    for (const bool zh : {false, true}) {
        Preferences prefs;
        prefs.language = zh ? Language::Chinese : Language::English;
        LoopbackHttp server([](SOCKET) {}, [](std::string_view) { return true; });
        auto& profile = prefs.translation_profiles.entries.front();
        profile.name = prefs.label(L"本地示例", L"Local sample");
        profile.connection = {true, server.origin() + L"/v1/chat/completions", L"fixture"};
        BriefNotice notice;
        OcrTextFlow flow = OcrTextFlow::Lines;
        OcrWindow panel(owner, prefs, notice, flow);
        const auto image = sample(L"Review sample");
        const OcrResult source{OcrStatus::Complete, {{image.bounds(), L"Review sample"}}};
        const ScreenshotTranslationReview cached{source, L"识字样例", profile.connection.credential_scope, profile.name, 0};
        check(panel.open_translation(image, anchor, cached), "Open a fixed review without sending a request");
        const auto window = panel.window();
        check_result_paint(window);
        const auto editor = child(window, L"Edit");
        const auto title = child(window, L"Static", zh ? L"原文" : L"Source");
        const auto engine = child(window, L"ComboBox");
        const auto from = child(window, L"ComboBox", nullptr, engine);
        const auto to = child(window, L"ComboBox", nullptr, from);
        const auto service = child(window, L"ComboBox", nullptr, to);
        const auto run = child(window, L"Button", zh ? L"重识" : L"Recognize again");
        const auto bounds = [](HWND control) { RECT r{}; GetWindowRect(control, &r); return rect(r); };
        const auto same_row = [&](HWND first, HWND second) {
            const auto a = bounds(first), b = bounds(second);
            return a.right <= b.left && a.top < b.bottom && b.top < a.bottom;
        };
        const auto work = work_area(anchor);
        const auto resize = [&](int width, int dpi) {
            const auto target = native({work.left, work.top, work.left + dip(width, dpi), work.top + dip(528, dpi)});
            SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&target));
        };
        bool tested_wide = false;
        for (int dpi : {96, 120, 144, 168, 192}) for (int width : {854, 900}) {
            resize(width, dpi);
            // Windows caps the actual client width on small screens. At
            // 200% on a 1024-pixel desktop even a 900 DIP request is narrow.
            RECT client{};
            GetClientRect(window, &client);
            const auto stacked = [&](HWND first, HWND second) { return bounds(first).bottom <= bounds(second).top; };
            check(same_row(from, to) && same_row(engine, run), "Keep paired controls together at every effective width");
            if (!high_contrast() && client.right >= dip(820, dpi)) {
                tested_wide = true;
                check(same_row(title, engine) && same_row(engine, run), "Keep the offline source header on one row");
                check(same_row(to, service), "Keep the measured language and service names on one row");
            } else {
                check((same_row(title, engine) || stacked(title, engine)) &&
                      (same_row(to, service) || stacked(to, service)), "Wrap the review rows without overlap");
                if (high_contrast() || client.right <= dip(560, dpi))
                    check(stacked(title, engine) && stacked(to, service), "Give narrow and labeled controls a second row");
            }
            for (auto combo : {engine, from, to, service}) check_picker_width(combo, dpi);
        }
        check(high_contrast() || tested_wide, "Exercise the full review header at least once");
        resize(854, 96);
        const auto stats = FindWindowExW(window, nullptr, L"Static", zh ? L"1 行 · 13 字" : L"1 line · 13 chars");
        check(stats && IsWindowVisible(stats) && same_row(title, stats), "Show a live source count beside the header");
        const auto hint = FindWindowExW(window, nullptr, L"Static", zh ? L"点选文字行后按 Ctrl+C 复制" : L"Click a line, then press Ctrl+C");
        check(hint && IsWindowVisible(hint), "Offer the line-copy hint for recognized image text");
        check_heading_width(hint);
        for (const auto dpi : {96, 144}) for (const auto width : {455, 620, 740, 854}) {
            resize(width, dpi);
            check_heading_width(title);
            check_heading_width(stats);
            for (auto combo : {engine, from, to, service}) check_picker_width(combo, dpi);
        }
        // On a 200% desktop a change to 96 DPI can retain a wide native
        // frame during layout. Exercise the resulting client widths even
        // on systems whose normal non-client frame is much thinner.
        resize(455, 96);
        const auto narrow = [](HWND w, UINT message, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) -> LRESULT {
            const auto result = DefSubclassProc(w, message, wp, lp);
            if (message == WM_GETMINMAXINFO) reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize.x = 1;
            return result;
        };
        RECT client{};
        const auto outer = bounds(window);
        check(GetClientRect(window, &client) && SetWindowSubclass(window, narrow, 1, 0), "Simulate a wide window frame");
        const auto frame_width = outer.width() - client.right;
        for (int width : {435, 431, 415}) {
            check(SetWindowPos(window, nullptr, 0, 0, width + frame_width, outer.height(),
                               SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER) &&
                  GetClientRect(window, &client) && client.right == width, "Set the review client width");
            for (auto combo : {engine, from, to, service}) check_picker_width(combo, 96);
            check(same_row(from, to) && same_row(service, child(window, L"Button", zh ? L"翻译" : L"Translate")),
                  "Keep service and translation controls separate at the narrowest width");
            if (high_contrast()) {
                const auto label = child(window, L"Static", zh ? L"服务" : L"Service");
                check_heading_width(label);
                check(intersect(bounds(label), bounds(service)).empty() && intersect(bounds(label), bounds(from)).empty(),
                      "Keep the high-contrast service label visible beside or above the picker");
            }
        }
        RemoveWindowSubclass(window, narrow, 1);
        // Check the text-to-image association with enough room for the hint
        // even on systems that capped the preceding 150% resize.
        resize(854, 96);
        check(IsWindowVisible(hint), "Restore the line-copy hint after widening the image pane");
        set_text(editor, L"A\r\n\r\ne\u0301 \U0001f600\U0001f1e8\U0001f1f3\U0001f469\u200d\U0001f4bb");
        check(wait_for(panel, [&] { return caption(stats) == (zh ? L"2 行 · 8 字" : L"2 lines · 8 chars"); }),
              "Count nonempty lines, CRLF, combining marks, flags and joined emoji as displayed");
        check(!IsWindowVisible(hint), "Hide the line-copy hint once edits invalidate image positions");
        set_text(editor, L"");
        check(wait_for(panel, [&] { return caption(stats) == (zh ? L"0 行 · 0 字" : L"0 lines · 0 chars"); }),
              "Clear source counts on an empty edit");
        set_text(editor, L"Review sample");
        check(wait_for(panel, [&] { return IsWindowVisible(hint); }), "Restore the hint with the recognized source");
        check(panel.open_translation(image, anchor, cached), "Restore the cached translation before a full replacement");
        const auto result = child(window, L"Edit", nullptr, editor);
        const auto copy = child(window, L"Button", zh ? L"复制译文" : L"Copy translation");
        check(IsWindowEnabled(copy) && caption(result) == cached.translated, "Cache is available for copying");
        SetWindowTextW(editor, L"Replacement");
        check(!IsWindowEnabled(copy) && !GetWindowTextLengthW(result) && !IsWindowVisible(hint),
              "A full source replacement must invalidate the previous translation and image mapping");
        check(wait_for(panel, [&] { return caption(stats) == (zh ? L"1 行 · 11 字" : L"1 line · 11 chars"); }),
              "Refresh counts after a full replacement");
        resize(455, 144);
        check(!IsWindowVisible(hint) && bounds(from).bottom <= bounds(service).top,
              "Wrap selectors and remove a cramped preview hint in compact review");
        const auto toggle = child(window, L"Button", zh ? L"翻译对照" : L"Translation pane");
        SendMessageW(toggle, BM_CLICK, 0, 0);
        const auto read = FindWindowExW(window, nullptr, L"Button", zh ? L"朗读原文" : L"Read source");
        check(read && IsWindowVisible(read) && IsWindowEnabled(read), "Read the source without expanding translation");
        const auto excerpt = child(window, L"Button", zh ? L"复制识别原文" : L"Copy recognized text");
        check(IsWindowVisible(excerpt) && IsWindowEnabled(excerpt) && same_row(read, excerpt),
              "Keep source reading and copying together on the card");
        set_text(editor, L"");
        check(!IsWindowEnabled(read) && !IsWindowEnabled(excerpt), "Disable both actions for an empty source");
        set_text(editor, L"Selectable text");
        check(IsWindowEnabled(read) && IsWindowEnabled(excerpt), "Reenable both actions on editing without translation");
        check(!server.request_count(), "Editing the count and resizing never submit text or images");
        SendMessageW(window, WM_CLOSE, 0, 0);
    }
}

void review_language_layout(HWND owner, Point anchor) {
    for (bool zh : {false, true}) {
        Preferences prefs;
        prefs.language = zh ? Language::Chinese : Language::English;
        prefs.translation_profiles.entries.front().connection.enabled = false;
        BriefNotice notice;
        OcrTextFlow flow = OcrTextFlow::Lines;
        OcrWindow panel(owner, prefs, notice, flow);
        const auto image = sample(L"Review sample");
        const OcrResult source{OcrStatus::Complete, {{image.bounds(), L"Review sample"}}};
        const ScreenshotTranslationReview cached{source, L"识字样例", {}, L"Fixture", 0};
        check(panel.open_translation(image, anchor, cached), "Open cached review for the language width check");
        const auto window = panel.window();
        const auto from = child(window, L"ComboBox", nullptr, child(window, L"ComboBox"));
        const auto to = child(window, L"ComboBox", nullptr, from);
        const auto swap = child(window, L"Button", zh ? L"互换语种" : L"Swap languages");
        for (int dpi : {96, 120, 144, 192}) for (int width : {530, 455}) {
            const auto work = work_area(anchor);
            const auto target = native({work.left, work.top, work.left + dip(width, dpi), work.top + dip(528, dpi)});
            check(panel.open_translation(image, anchor, cached), "Reuse the review with the original direction");
            SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&target));
            for (bool reverse : {false, true}) {
                if (reverse) SendMessageW(swap, BM_CLICK, 0, 0);
                check(reverse ? language_choice(from) == 1 : language_choice(to) == 0,
                      "Put Simplified Chinese in the expected picker");
                for (auto combo : {from, to}) check_picker_width(combo, dpi);
            }
        }
        const auto service = child(window, L"ComboBox", nullptr, to);
        for (auto combo : {from, to, service}) check_picker_tip(window, combo);
        const auto row = SendMessageW(service, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(L"Localization and editorial review for international projects (fixture)"));
        check(row >= 0 && SendMessageW(service, CB_SETCURSEL, row, 0) == row, "Choose a long review service name");
        check_picker_tip(window, service);
    }
}

void hosted_ocr_views(HWND owner, Point anchor) {
    check(desktop_test::hosted_view_desktop() && SetCursorPos(2, 2), "Require the hosted review fixture desktop");
    const auto image = wrapped_sample();
    const auto recognized = std::async(std::launch::async, [&] { return recognize_text(image); }).get();
    const auto original = join_ocr_lines(recognized.lines);
    check(!original.empty(), "Recognize the synthetic review sample offline");
    for (bool chinese : {true, false}) {
        Preferences prefs;
        prefs.language = chinese ? Language::Chinese : Language::English;
        prefs.appearance = chinese ? Appearance::Dark : Appearance::Light;
        prefs.surface_style = SurfaceStyle::Classic;
        prefs.ocr_presentation = OcrPresentation::Review;
        prefs.ocr_language = OcrLanguage::Profile;
        LoopbackHttp server([](SOCKET) {}, [](std::string_view) { return true; });
        auto& service = prefs.translation_profiles.entries.front();
        service.name = prefs.label(L"本地示例", L"Local sample");
        service.connection = {true, server.origin() + L"/v1/chat/completions", L"fixture"};
        BriefNotice notice;
        OcrTextFlow flow = OcrTextFlow::Lines;
        OcrWindow panel(owner, prefs, notice, flow);
        check(panel.open(image, anchor, false), "Open offline review");
        const auto window = panel.window();
        const auto editor = child(window, L"Edit");
        desktop_test::size_view(window, 854, 528);
        check(wait_for(panel, [&] { return caption(editor) == original && GetForegroundWindow() == window; }, 8000),
              "Wait for live offline OCR before inspecting the window");
        const std::wstring prefix = chinese ? L"zh-dark-" : L"en-light-";
        desktop_test::save_view(window, prefix + L"regular-review");
        constexpr auto translated = L"核对时，Windows 会保留选中的文本。";
        constexpr int simplified_chinese = 0; // Target choices use zero-based catalog indices.
        ScreenshotTranslationReview cached{recognized, translated, service.connection.credential_scope, service.name,
                                            simplified_chinese};
        check(panel.open_translation(image, anchor, std::move(cached)) && panel.window() == window,
              "Reuse the OCR review with a cached translation");
        const auto result = child(window, L"Edit", nullptr, editor);
        const auto engine = child(window, L"ComboBox");
        const auto from = child(window, L"ComboBox", nullptr, engine);
        const auto to = child(window, L"ComboBox", nullptr, from);
        for (bool narrow : {false, true}) {
            desktop_test::size_view(window, narrow ? 530 : 854, narrow ? 570 : 528);
            const auto after = GetTickCount64() + 250;
            check(wait_for(panel, [&] { return GetTickCount64() > after && caption(result) == translated; }) &&
                  language_choice(to) == simplified_chinese && !server.request_count(),
                  "Review the cached result and its target language without uploading the sample");
            for (auto control : {from, to}) check_picker_width(control, static_cast<int>(GetDpiForWindow(window)));
            desktop_test::save_view(window, prefix + (narrow ? L"compact-review" : L"translated-review"));
        }
        SendMessageW(window, WM_CLOSE, 0, 0);
    }
}

void review(HWND owner, Point anchor, bool chinese) {
    const auto language = [chinese](const wchar_t* zh, const wchar_t* en) { return chinese ? zh : en; };
    auto first = wrapped_sample();
    auto replacement = sample(L"DESKTOP TOOLS");
    const auto fixture_ocr = [](const Image& image) {
        return std::async(std::launch::async, [&] { return recognize_text(image); }).get();
    };
    const auto first_result = fixture_ocr(first);
    const auto first_text = join_ocr_lines(first_result.lines), replacement_text = join_ocr_lines(fixture_ocr(replacement).lines);
    std::vector<size_t> merged_offsets;
    const auto merged_text = join_ocr_lines(first_result.lines, OcrTextFlow::Paragraphs, &merged_offsets);
    check(first_result.lines.size() == 2 && !first_result.table && first_text != merged_text &&
          merged_text.find(L'\n') == merged_text.npos && !replacement_text.empty(), "Recognize two adjacent lines as wrapped prose");
    std::atomic<int> release{};
    const auto chunk = [](SOCKET socket, std::string_view content) {
        return write_all(socket, "data: {\"choices\":[{\"delta\":{\"content\":" + quote_json_utf8(content) + "}}]}\n\n");
    };
    std::vector<LoopbackHttp::Exchange> exchanges;
    for (int i = 1; i <= 3; ++i) exchanges.push_back({[&, i](SOCKET socket) {
        if (!write_all(socket, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n") ||
            !chunk(socket, "First line")) return;
        for (int wait = 0; wait < 400 && release < i; ++wait) std::this_thread::sleep_for(10ms);
        chunk(socket, "\nSecond line");
        write_all(socket, "data: [DONE]\n\n");
    }, [](std::string_view request) { return request.find("Edited draft") != request.npos; }});
    if (!chinese) exchanges.push_back({[&](SOCKET socket) {
        if (write_all(socket, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n") &&
            chunk(socket, "Cloud recognition wraps\nthis source line.")) write_all(socket, "data: [DONE]\n\n");
    }, [](std::string_view request) { return request.find("data:image/png;base64,") != request.npos; }});
    LoopbackHttp server(std::move(exchanges));
    Preferences prefs;
    prefs.language = chinese ? Language::Chinese : Language::English;
    prefs.ocr_language = OcrLanguage::Profile;
    prefs.ocr_presentation = OcrPresentation::Review;
    auto& service = prefs.translation_profiles.entries.front();
    service.name = L"Fixture";
    service.connection.enabled = true;
    service.connection.endpoint = server.origin() + L"/v1";
    service.connection.model = L"fixture";
    BriefNotice notice;
    OcrTextFlow preferred_flow = OcrTextFlow::Lines;
    OcrWindow panel(owner, prefs, notice, preferred_flow);
    check(panel.open(std::move(first), anchor, false), "Open normal OCR review");
    const auto window = panel.window();
    const auto editor = child(window, L"Edit");
    const auto merge = child(window, L"Button", language(L"合并段落", L"Merge paragraphs"));
    const auto toggle = child(window, L"Button", language(L"翻译对照", L"Translation pane"));
    const auto recognized = [&] { return caption(editor) == first_text && !(GetWindowLongPtrW(editor, GWL_STYLE) & ES_READONLY); };
    SetForegroundWindow(window);
    if (GetForegroundWindow() != window) {
        POINT cursor{};
        GetCursorPos(&cursor);
        RECT frame{};
        GetWindowRect(window, &frame);
        SetCursorPos(frame.left + 70, frame.top + 12);
        INPUT click[2]{};
        click[0].type = click[1].type = INPUT_MOUSE;
        click[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
        click[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
        SendInput(2, click, sizeof(INPUT));
        check(wait_for(panel, [&] { return GetForegroundWindow() == window; }), "Activate the review on the test desktop");
        SetCursorPos(cursor.x, cursor.y);
    }
    check(wait_for(panel, recognized), "Offline OCR produces an editable source");
    check(!FindWindowExW(window, editor, L"Edit", nullptr), "Allocate the translation editor on demand");
    const int dpi = monitor_dpi(anchor);
    const auto preview = child(window, L"Static", language(L"原图预览", L"Source preview"));
    RECT frame{};
    GetClientRect(preview, &frame);
    const auto image = aspect_fit_rect(rect(frame).inflated(-dip(5, dpi)), {590, 250});
    const auto select_line = [&](size_t index) {
        const auto line = handle_point(first_result.lines[index].bounds, Handle::None);
        SendMessageW(editor, EM_SETSEL, 0, 0);
        SendMessageW(preview, WM_LBUTTONUP, 0, MAKELPARAM(image.left + line.x * image.width() / 590,
                                                        image.top + line.y * image.height() / 250));
        DWORD start{}, end{};
        SendMessageW(editor, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
        return std::pair{start, end};
    };
    const auto click_line = [&] { const auto [start, end] = select_line(0); return end - start; };
    check(click_line() == first_result.lines.front().text.size(), "Link the recognized line to the source preview");
    merge_state(merge, false);
    SetFocus(toggle);
    key(VK_TAB, VK_SHIFT);
    check(wait_for(panel, [&] { return GetFocus() == merge; }), "Reach the paragraph button from the native Tab order");
    key(VK_SPACE);
    check(wait_for(panel, [&] { return caption(editor) == merged_text; }) && preferred_flow == OcrTextFlow::Paragraphs,
          "Merge a wrapped OCR result by keyboard and remember the selected layout");
    merge_state(merge, true);
    const auto preview_follows = [&](size_t second_offset) {
        select_line(0);
        ValidateRect(preview, nullptr);
        SendMessageW(editor, EM_SETSEL, second_offset, second_offset);
        SendMessageW(editor, WM_KEYUP, VK_RIGHT, 0);
        return GetUpdateRect(preview, nullptr, FALSE) != FALSE;
    };
    check(preview_follows(merged_offsets[1]), "Moving the caret to the merged second line refreshes the original-image outline");
    const auto [merged_start, merged_end] = select_line(1);
    check(merged_start == merged_offsets[1] && merged_end - merged_start == first_result.lines[1].text.size(),
          "Select exactly the clicked source line inside the merged paragraph");
    SendMessageW(merge, BM_CLICK, 0, 0);
    const auto [restored_start, restored_end] = select_line(1);
    check(recognized() && restored_start == first_result.lines[0].text.size() + 2 &&
          restored_end - restored_start == first_result.lines[1].text.size() && preferred_flow == OcrTextFlow::Lines,
          "Restore the original line breaks and matching offsets from the cache");
    check(preview_follows(restored_start), "Restore text-to-image highlighting in the original line layout");
    merge_state(merge, false);
    auto edited_line = first_text;
    edited_line.front() = edited_line.front() == L'X' ? L'Y' : L'X';
    set_text(editor, edited_line);
    check(click_line() == 0 && !IsWindowEnabled(merge) && caption(editor) == edited_line,
          "Keep the edited source and suspend image offsets and reflow");
    const auto original_height = font_height(editor);
    SendMessageW(editor, EM_SETSEL, 3, 9);
    key(VK_OEM_PLUS, VK_CONTROL);
    check(wait_for(panel, [&] { return font_height(editor) > original_height; }) &&
          result_editor_font_size(ResultWindowKind::Ocr) == default_result_editor_size + 1,
          "Enlarge recognition text and save the font size by keyboard");
    DWORD zoom_start{}, zoom_end{};
    SendMessageW(editor, EM_GETSEL, reinterpret_cast<WPARAM>(&zoom_start), reinterpret_cast<LPARAM>(&zoom_end));
    check(zoom_start == 3 && zoom_end == 9 && caption(editor) == edited_line && GetFocus() == editor,
          "Preserve the edited text, selection and focus when changing size");
    key('Z', VK_CONTROL);
    check(wait_for(panel, recognized) && IsWindowEnabled(merge) && click_line() == first_result.lines.front().text.size(),
          "Undo restores recognition alignment and the paragraph control");
    SetFocus(editor);
    set_text(editor, L"Edited draft");
    check(caption(editor) == L"Edited draft", "Use the live edited text");
    const auto source_action = child(window, L"Button", language(L"复制识别原文", L"Copy recognized text"));
    check(IsWindowVisible(source_action) && IsWindowEnabled(source_action), "Expose source controls before first translation");
    name(source_action, language(L"复制识别原文", L"Copy recognized text"));
    SendMessageW(editor, EM_SETSEL, 7, 12);
    SetFocus(source_action);
    key(VK_SPACE);
    check(wait_for(panel, [&] { return clipboard_text(window) == L"draft"; }), "Copy only the selected source by keyboard");
    SendMessageW(child(window, L"Button", language(L"复制全文", L"Copy all")), BM_CLICK, 0, 0);
    check(clipboard_text(window) == L"Edited draft", "Copy the edited source");
    SetFocus(editor);
    key('Z', VK_CONTROL);
    check(wait_for(panel, recognized), "Use native Ctrl+Z to undo OCR text edits");
    set_text(editor, L"Edited draft");
    SetWindowPos(window, nullptr, 0, 0, dip(455, dpi), dip(300, dpi), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    SetFocus(toggle);
    key(VK_SPACE);
    check(wait_for(panel, [&] { return SendMessageW(toggle, BM_GETCHECK, 0, 0) == BST_CHECKED; }), "Expand translation by keyboard");
    verify_controls(panel, chinese);
    verify_controls(panel, chinese, 144);
    const auto result = child(window, L"Edit", nullptr, editor);
    check(font_height(editor) == dip(default_result_editor_size + 1, 144) && font_height(result) == font_height(editor),
          "Apply the saved size to a newly opened translation pane at 150 percent DPI");
    key('0', VK_CONTROL);
    check(wait_for(panel, [&] { return font_height(result) == dip(default_result_editor_size, 144); }) &&
          font_height(editor) == font_height(result), "Reset both panes without changing the window layout");
    const auto submit = child(window, L"Button", language(L"翻译", L"Translate"));
    const auto copy = child(window, L"Button", language(L"复制译文", L"Copy translation"));
    check(caption(editor) == L"Edited draft" && server.request_count() == 0, "Expanding keeps the text and waits for explicit submission");
    SetFocus(editor);
    for (const auto expected : {language(L"源语种", L"From"), language(L"互换语种", L"Swap languages"),
                                language(L"目标语种", L"To"), language(L"服务", L"Service"),
                                language(L"翻译", L"Translate")}) {
        const auto previous = GetFocus();
        key(VK_TAB);
        check(wait_for(panel, [&] { return GetFocus() != previous; }), "Navigate the new controls by Tab");
        name(GetFocus(), expected);
    }
    key(VK_SPACE);
    check(wait_for(panel, [&] { return caption(result) == L"First line"; }), "Display the first streamed piece before completion");
    const auto result_action = child(window, L"Button", language(L"复制此条译文", L"Copy this translation"));
    name(result_action, language(L"复制此条译文", L"Copy this translation"));
    check(!IsWindowEnabled(copy) && !IsWindowEnabled(result_action), "Disable copy while a translation is partial");
    if (!high_contrast()) {
        const auto dark = child(window, L"Button", language(L"深色外观", L"Dark mode"));
        SendMessageW(editor, EM_SETSEL, 2, 8);
        SetFocus(child(window, L"Button", language(L"设置…", L"Settings…")));
        key(VK_TAB);
        check(wait_for(panel, [&] { return GetFocus() == dark; }), "Tab to appearance from review settings");
        const auto expected = dark_appearance(prefs.appearance) ? Appearance::Light : Appearance::Dark;
        key(VK_SPACE);
        MSG request{};
        check(wait_for(panel, [&] {
            return PeekMessageW(&request, owner, appearance_changed, appearance_changed, PM_REMOVE) != FALSE;
        }, 2000, appearance_changed), "Space persists the appearance and notifies the app");
        SendMessageW(window, appearance_changed, 0, 0);
        DWORD start{}, end{};
        SendMessageW(editor, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
        Preferences saved;
        saved.load();
        check(saved.appearance == expected && prefs.appearance == expected && GetFocus() == dark &&
              SendMessageW(dark, BM_GETCHECK, 0, 0) == (expected == Appearance::Dark ? BST_CHECKED : BST_UNCHECKED) &&
              caption(editor) == L"Edited draft" && start == 2 && end == 8 &&
              caption(result) == L"First line" && !IsWindowEnabled(copy) && server.request_count() == 1,
              "Repaint the same review without disturbing the editor, selection or active translation");
    }
    SendMessageW(result, EM_SETSEL, 0, -1);
    SendMessageW(result, WM_COPY, 0, 0);
    check(clipboard_text(window) == L"Edited draft", "Keep a partial translation out of the clipboard");
    release = 1;
    check(wait_for(panel, [&] { return IsWindowEnabled(copy); }) && caption(result) == L"First line\r\nSecond line", "Finish streaming with native line breaks");
    SendMessageW(copy, BM_CLICK, 0, 0);
    check(clipboard_text(window) == L"First line\r\nSecond line", "Copy completed translation");
    check(IsWindowEnabled(result_action) && IsWindowVisible(result_action), "Enable the completed result action");
    SendMessageW(result, EM_SETSEL, 12, 18);
    SendMessageW(result_action, BM_CLICK, 0, 0);
    check(clipboard_text(window) == L"Second", "Copy the selected part of a translated result from the card");
    SendMessageW(submit, BM_CLICK, 0, 0);
    check(wait_for(panel, [&] { return caption(result) == L"First line"; }), "Start a second streaming request");
    set_text(editor, L"Changed during translation");
    check(!IsWindowEnabled(copy) && caption(result).empty(), "An edit instantly invalidates an in-flight result");
    release = 2;
    check(wait_for(panel, [&] { return IsWindowEnabled(submit); }) && caption(result).empty(), "An edited source rejects the old completion");
    set_text(editor, L"Edited draft");
    SendMessageW(submit, BM_CLICK, 0, 0);
    check(wait_for(panel, [&] { return caption(result) == L"First line"; }), "Start the request for the current capture");
    check(panel.open(std::move(replacement), anchor, false), "Replace the screenshot during translation");
    release = 3;
    check(wait_for(panel, [&] { return IsWindowEnabled(submit) && caption(editor) == replacement_text; }) &&
          panel.window() == window && caption(result).empty() && !IsWindowEnabled(copy) && server.request_count() == 3,
          "Reuse the window and discard translation from a replaced screenshot");
    SendMessageW(toggle, BM_CLICK, 0, 0);
    check(!IsWindowVisible(result) && caption(editor) == replacement_text, "Collapse the translation pane without losing the source");
    if (!chinese) {
        const auto engine = child(window, L"ComboBox");
        check(SendMessageW(engine, CB_SETCURSEL, 1, 0) == 1, "Select the loopback image recognition model");
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(engine), CBN_SELCHANGE), reinterpret_cast<LPARAM>(engine));
        const auto upload = child(window, L"Button", L"Send image");
        check_heading_width(upload);
        SendMessageW(upload, BM_CLICK, 0, 0);
        constexpr auto transcript = L"Cloud recognition wraps\r\nthis source line.";
        check(wait_for(panel, [&] { return caption(editor) == transcript; }), "Display the cloud OCR transcript as original lines");
        SendMessageW(merge, BM_CLICK, 0, 0);
        check(caption(editor) == L"Cloud recognition wraps this source line.", "Merge cached cloud OCR without line geometry");
        SendMessageW(merge, BM_CLICK, 0, 0);
        check(caption(editor) == transcript && server.request_count() == 4, "Restore the cached cloud OCR without uploading again");
    }
}

void screenshot_translation_review(HWND owner, Point anchor) {
    Preferences prefs;
    prefs.language = Language::English;
    prefs.ocr_presentation = OcrPresentation::Copy;
    auto image = sample(L"DESKTOP TOOLS");
    auto replacement = sample(L"CAPTURE APP");
    const auto recognized_text = [](const Image& sample) {
        return join_ocr_lines(std::async(std::launch::async, [&] { return recognize_text(sample); }).get().lines);
    };
    const auto expected_ocr = recognized_text(image);
    const auto replacement_text = recognized_text(replacement);
    check(!expected_ocr.empty() && !replacement_text.empty() && expected_ocr != replacement_text,
          "Require distinct recognition results in the fixture images");
    std::atomic<int> released_requests{};
    constexpr auto header = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n";
    constexpr auto first = "data: {\"choices\":[{\"delta\":{\"content\":\"First result\"}}]}\n\n";
    constexpr auto partial = "data: {\"choices\":[{\"delta\":{\"content\":\"Partial result\"}}]}\n\n";
    constexpr auto late = "data: {\"choices\":[{\"delta\":{\"content\":\"Late result\"}}]}\n\n";
    constexpr auto refreshed = "data: {\"choices\":[{\"delta\":{\"content\":\"Replacement result\"}}]}\n\n";
    const auto expect = [](std::wstring_view text, std::string target) {
        return [source = quote_json_utf8(utf8_from_wide(text)), target = std::move(target)](std::string_view request) {
            return request.find(source) != request.npos && request.find("into " + target + ".") != request.npos &&
                   request.find("The source language is ") == request.npos;
        };
    };
    const auto respond = [](const char* response) {
        return [response](SOCKET socket) {
            if (write_all(socket, header) && write_all(socket, response)) write_all(socket, "data: [DONE]\n\n");
        };
    };
    LoopbackHttp primary(std::vector<LoopbackHttp::Exchange>{
        {respond(first), expect(expected_ocr, "Simplified Chinese")},
        {respond(first), expect(L"Reviewed screenshot source", "French")},
        {respond(refreshed), expect(replacement_text, "French")},
        {respond(late), {}},
    });
    const auto delayed = [&](int request) {
        return [&, request](SOCKET socket) {
            if (!write_all(socket, header) || !write_all(socket, partial)) return;
            for (int i = 0; i < 400 && released_requests < request; ++i) std::this_thread::sleep_for(10ms);
            if (write_all(socket, late)) write_all(socket, "data: [DONE]\n\n");
        };
    };
    LoopbackHttp secondary(std::vector<LoopbackHttp::Exchange>{
        {delayed(1), expect(L"Reviewed screenshot source", "French")},
        {delayed(2), expect(L"Reviewed screenshot source", "French")},
        {respond(late), {}},
    });
    prefs.translation_profiles.entries = {
        {L"Primary fixture", {true, primary.origin() + L"/v1", L"fixture", TranslationProtocol::ChatCompletions, {1, 0, 0, {}}}},
        {L"Secondary fixture", {true, secondary.origin() + L"/v1", L"fixture", TranslationProtocol::ChatCompletions, {2, 0, 0, {}}}}};
    prefs.translation_profiles.backup = prefs.translation_profiles.entries[1].connection.credential_scope;
    BriefNotice notice;
    OcrTextFlow preferred_flow = OcrTextFlow::Lines;
    OcrWindow panel(owner, prefs, notice, preferred_flow);
    check(panel.open_translation(image, anchor), "Open screenshot translation while ordinary OCR is set to silent");
    const auto window = panel.window();
    const auto source = child(window, L"Edit");
    const auto result = child(window, L"Edit", nullptr, source);
    const auto compare = child(window, L"Edit", nullptr, result);
    const auto submit = child(window, L"Button", L"Translate");
    const auto copy = child(window, L"Button", L"Copy translation");
    const auto read_source = child(window, L"Button", L"Read source");
    const auto read_result = child(window, L"Button", L"Read result");
    if (!wait_for(panel, [&] { return IsWindowEnabled(submit) && caption(source) == expected_ocr &&
                                    IsWindowEnabled(copy) && caption(result) == L"First result"; })) {
        std::fprintf(stderr, "Review title [%ls], source [%ls], expected [%ls], submit enabled %d\n", caption(window).c_str(),
                     caption(source).c_str(), expected_ocr.c_str(), IsWindowEnabled(submit));
        check(false, "Screenshot translation opens editable offline recognition and automatically translates it");
    }
    check(IsWindowVisible(result) && IsWindowEnabled(read_source) && primary.request_count() == 1 && secondary.request_count() == 0,
          "Automatically send exactly one request to the valid default service");

    prefs.ocr_presentation = OcrPresentation::Review;
    check(panel.open(image, anchor, false) && panel.window() == window &&
          wait_for(panel, [&] { return caption(source) == expected_ocr; }) && !IsWindowVisible(result),
          "Ordinary OCR starts with the translation pane closed");
    const auto toggle = child(window, L"Button", L"Translation pane");
    SendMessageW(toggle, BM_CLICK, 0, 0);
    check(IsWindowEnabled(submit) && caption(result).empty() && primary.request_count() == 1 && secondary.request_count() == 0,
          "Ordinary OCR and opening its translation pane await a user submission");
    const auto dpi = monitor_dpi(anchor);
    const auto area = work_area(anchor);
    SetWindowPos(window, nullptr, area.left, area.top, std::min(dip(980, dpi), area.width()), std::min(dip(640, dpi), area.height()),
                 SWP_NOACTIVATE | SWP_NOZORDER);
    const auto engine = child(window, L"ComboBox");
    const auto from = child(window, L"ComboBox", nullptr, engine);
    const auto to = child(window, L"ComboBox", nullptr, from);
    const auto service = child(window, L"ComboBox", nullptr, to);
    const auto result_service = child(window, L"ComboBox", nullptr, service);
    const auto choose = [&](HWND control, WPARAM index) {
        SendMessageW(control, CB_SETCURSEL, index, 0);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(control), CBN_SELCHANGE), reinterpret_cast<LPARAM>(control));
    };
    check(SendMessageW(service, CB_GETCOUNT, 0, 0) == 4, "Offer each service and explicit parallel translation");
    set_text(source, L"Reviewed screenshot source");
    choose(to, 5);
    choose(service, 3);
    SendMessageW(submit, BM_CLICK, 0, 0);
    check(wait_for(panel, [&] { return caption(result) == L"First result" && IsWindowEnabled(copy) && secondary.request_received(); }),
          "Make a complete service result available while another service is running");
    check(IsWindowEnabled(read_result) && IsWindowVisible(result_service), "Expose reading and service selection for finished results");
    if (IsWindowVisible(compare)) {
        check(wait_for(panel, [&] { return caption(compare) == L"Partial result"; }), "Stream both providers in the wide review");
        name(compare, L"Comparison text");
    }
    SendMessageW(copy, BM_CLICK, 0, 0);
    choose(result_service, 1);
    check(wait_for(panel, [&] { return caption(result) == L"Partial result"; }) && !IsWindowEnabled(copy) && !IsWindowEnabled(read_result),
          "Keep a selected result partial until its own service finishes");

    ScreenshotTranslationReview seed{{OcrStatus::Complete, {{{40, 28, 300, 72}, L"Original in-place text"}}},
        L"Completed in place\nSecond paragraph", prefs.translation_profiles.entries[1].connection.credential_scope, L"Secondary fixture", automatic_translation_target};
    check(panel.open_translation(image, anchor, std::move(seed)) && panel.window() == window, "Reuse the OCR window for the completed in-place translation");
    released_requests = 1;
    check(wait_for(panel, [&] { return IsWindowEnabled(submit) && IsWindowEnabled(copy); }) &&
          caption(source) == L"Original in-place text" && caption(result) == L"Completed in place\r\nSecond paragraph" &&
          language_choice(to) == automatic_translation_target && prefs.translation_target_choice() == 5 && SendMessageW(service, CB_GETCURSEL, 0, 0) == 2,
          "Use the cached OCR and translation with the original language and service, rejecting the old completion");
    check(primary.request_count() == 2 && secondary.request_count() == 1, "Reviewing a completed in-place translation sends no additional requests");
    set_text(source, L"Edited cached source");
    check(caption(result).empty() && !IsWindowEnabled(copy), "Changing a seeded source invalidates its translation");

    choose(to, 5);
    set_text(source, L"Reviewed screenshot source");
    SendMessageW(submit, BM_CLICK, 0, 0);
    check(wait_for(panel, [&] { return caption(result) == L"Partial result" && secondary.request_count() == 2; }),
          "Keep a secondary-service worker active while replacing the screenshot");
    check(panel.open_translation(sample(L"SUPERSEDED IMAGE"), anchor) &&
          panel.open_translation(std::move(replacement), anchor) && panel.window() == window,
          "Queue two captures before dispatching recognition completion");
    // Deliver OCR first even if WinHTTP has already acknowledged cancellation.
    const auto replacement_ready = wait_for(panel, [&] { return caption(source) == replacement_text; }, 4000, ocr_translation_done);
    const bool waited_for_worker = primary.request_count() == 2 && caption(result).empty();
    released_requests = 2;
    check(replacement_ready && waited_for_worker &&
          wait_for(panel, [&] { return IsWindowEnabled(submit) && IsWindowEnabled(copy) && caption(result) == L"Replacement result"; }) &&
          primary.request_count() == 3 && secondary.request_count() == 2 &&
          SendMessageW(service, CB_GETCURSEL, 0, 0) == 1 && SendMessageW(to, CB_GETCURSEL, 0, 0) == 5,
          "Translate only the latest capture with the default service once the stale worker drains");

    auto& profile = prefs.translation_profiles.entries[0].connection;
    profile.enabled = false;
    panel.reload_translation_services();
    check(panel.open_translation(image, anchor) && wait_for(panel, [&] { return caption(source) == expected_ocr; }) &&
          IsWindowEnabled(submit) && caption(result).empty() && SendMessageW(service, CB_GETCURSEL, 0, 0) == 0,
          "Show OCR for a disabled default and leave the other service available for manual selection");
    profile.enabled = true;
    profile.endpoint = L"invalid";
    panel.reload_translation_services();
    check(panel.open_translation(image, anchor) && wait_for(panel, [&] { return caption(source) == expected_ocr; }) &&
          IsWindowEnabled(submit) && caption(result).empty() && SendMessageW(service, CB_GETCURSEL, 0, 0) == 0,
          "Show OCR for an invalid default without falling back to another service");
    profile.endpoint = primary.origin() + L"/v1";
    panel.reload_translation_services();
    check(panel.open_translation(std::move(image), anchor), "Queue OCR before closing the review");
    SendMessageW(window, WM_CLOSE, 0, 0);
    check(wait_for(panel, [&] { return panel.ready_to_release(); }) && !IsWindowVisible(window) &&
          primary.request_count() == 3 && secondary.request_count() == 2,
          "Disabled, invalid, and closed reviews send no automatic requests");
}

void reflow_translation(HWND owner, Point anchor, bool keyboard) {
    const auto image = wrapped_sample();
    const auto ocr = std::async(std::launch::async, [&] { return recognize_text(image); }).get();
    const auto original = join_ocr_lines(ocr.lines);
    const auto merged = join_ocr_lines(ocr.lines, OcrTextFlow::Paragraphs);
    check(!original.empty() && merged != original, "Provide two distinct source layouts for translation");

    std::atomic<bool> release{};
    const auto answer = [](SOCKET socket, std::string_view text) {
        return write_all(socket, "data: {\"choices\":[{\"delta\":{\"content\":" + quote_json_utf8(text) + "}}]}\n\n");
    };
    const auto response = [&](std::wstring_view source, const char* result, bool pause = false,
                              std::string from = {}, std::string to = {}) {
        return LoopbackHttp::Exchange{[&, result, pause](SOCKET socket) {
            if (!write_all(socket, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n") ||
                !answer(socket, result)) return;
            if (pause) {
                for (int i = 0; i < 400 && !release; ++i) std::this_thread::sleep_for(10ms);
                answer(socket, "Stale completion");
            }
            write_all(socket, "data: [DONE]\n\n");
        }, [content = quote_json_utf8(utf8_from_wide(source)), from, to](std::string_view request) {
            return request.find(content) != request.npos && (from.empty() ||
                   (request.find("The source language is " + from + ".") != request.npos &&
                    request.find("into " + to + ".") != request.npos));
        }};
    };
    // Each new OCR window runs recognition before it can reach the test server.
    // The second also checks manual mode and loads a cached review. Keep the listeners
    // alive through setup without changing the UI response deadlines.
    auto initial = response(merged, "Merged result");
    auto preserved = response(original, "Preserved result");
    initial.accept_timeout = 30s;
    preserved.accept_timeout = 30s;
    LoopbackHttp server(std::vector<LoopbackHttp::Exchange>{
        std::move(initial), response(original, "Old layout", true),
        response(merged, "Current layout"), std::move(preserved),
        response(original, "Reversed result", false, "English", "Simplified Chinese"),
        response(L"Corrected draft", "Old direction", true, "Simplified Chinese", "English"),
        response(L"Corrected draft", "Current direction", false, "English", "Simplified Chinese"),
    });
    Preferences prefs;
    prefs.language = Language::English;
    prefs.ocr_presentation = OcrPresentation::Review;
    prefs.ocr_language = OcrLanguage::Profile;
    auto& profile = prefs.translation_profiles.entries.front().connection;
    profile.enabled = true;
    profile.endpoint = server.origin() + L"/v1";
    profile.model = L"fixture";
    BriefNotice notice;
    OcrTextFlow preferred_flow = OcrTextFlow::Lines;

    {
        OcrWindow panel(owner, prefs, notice, preferred_flow);
        check(panel.open_translation(image, anchor), "Open dedicated translation with a multi-line source");
        const auto window = panel.window();
        const auto source = child(window, L"Edit");
        const auto result = child(window, L"Edit", nullptr, source);
        const auto copy = child(window, L"Button", L"Copy translation");
        const auto flow = child(window, L"Button", L"Merge paragraphs");
        const auto complete = [&](std::wstring_view text) { return IsWindowEnabled(copy) && caption(result) == text; };
        if (!wait_for(panel, [&] { return complete(L"Merged result"); }) || caption(source) != merged ||
            preferred_flow != OcrTextFlow::Lines) {
            std::fprintf(stderr, "Paragraph review source [%ls], expected [%ls], result [%ls], requests %zu\n",
                         caption(source).c_str(), merged.c_str(), caption(result).c_str(), server.request_count());
            check(false, "Dedicate a merged layout to screenshot translation without altering the OCR preference");
        }
        merge_state(flow, true);
        SendMessageW(flow, BM_CLICK, 0, 0);
        check(wait_for(panel, [&] { return caption(result) == L"Old layout"; }) && caption(source) == original &&
              !IsWindowEnabled(copy), "Submit the original line layout to the existing service");
        // Hold completion so three quick changes can only submit once, using the latest layout.
        for (int i = 0; i < 3; ++i) SendMessageW(flow, BM_CLICK, 0, 0);
        const bool waited = caption(source) == merged && caption(result).empty() && server.request_count() == 2;
        release = true;
        check(waited && wait_for(panel, [&] { return complete(L"Current layout"); }) && server.request_count() == 3,
              "Ignore the canceled result and submit only the latest layout after the previous worker joins");
    }

    OcrWindow ordinary(owner, prefs, notice, preferred_flow);
    check(ordinary.open(image, anchor, false), "Reopen ordinary OCR");
    const auto window = ordinary.window();
    const auto source = child(window, L"Edit");
    const auto flow = child(window, L"Button", L"Merge paragraphs");
    check(wait_for(ordinary, [&] { return caption(source) == merged; }) && preferred_flow == OcrTextFlow::Paragraphs,
          "Remember the layout across OCR windows");
    SendMessageW(child(window, L"Button", L"Translation pane"), BM_CLICK, 0, 0);
    SendMessageW(flow, BM_CLICK, 0, 0);
    const auto result = child(window, L"Edit", nullptr, source);
    check(caption(source) == original && caption(result).empty() &&
          !wait_for(ordinary, [&] { return server.request_count() > 3; }, 200),
          "Keep ordinary OCR manual when the layout changes before the first translation");

    ScreenshotTranslationReview seed{ocr, L"Cached in-place translation", profile.credential_scope, L"Fixture", 1};
    check(ordinary.open_translation(image, anchor, std::move(seed)) && caption(source) == merged &&
          caption(result) == L"Cached in-place translation" && server.request_count() == 3,
          "Use cached OCR lines and the completed in-place translation on entry");
    SendMessageW(flow, BM_CLICK, 0, 0);
    check(wait_for(ordinary, [&] { return caption(result) == L"Preserved result"; }) && caption(source) == original &&
          server.request_count() == 4, "Retranslate the preserved line layout only after an explicit switch in the seeded review");

    const auto swap = child(window, L"Button", L"Swap languages");
    const auto from = child(window, L"ComboBox", nullptr, child(window, L"ComboBox"));
    const auto to = child(window, L"ComboBox", nullptr, from);
    const auto copy = child(window, L"Button", L"Copy translation");
    const auto selected = [](HWND combo) { return SendMessageW(combo, CB_GETCURSEL, 0, 0); };
    check(SendMessageW(from, CB_FINDSTRINGEXACT, static_cast<WPARAM>(-1), reinterpret_cast<LPARAM>(L"Vietnamese")) == 14 &&
          SendMessageW(to, CB_FINDSTRINGEXACT, static_cast<WPARAM>(-1), reinterpret_cast<LPARAM>(L"Thai")) == 14,
          "Populate both OCR review pickers with the additional common languages");
    const auto click_swap = [&] { SendMessageW(swap, BM_CLICK, 0, 0); };
    if (keyboard) {
        SetFocus(from);
        key(VK_TAB);
        check(wait_for(ordinary, [&] { return GetFocus() == swap; }), "Tab from source language to Swap languages");
        key(VK_SPACE);
    } else click_swap();
    check(wait_for(ordinary, [&] { return caption(result) == L"Reversed result" && IsWindowEnabled(copy); }) &&
          caption(source) == original && selected(from) == 2 && selected(to) == 0 && server.request_count() == 5,
          "Reverse a cached pair and retranslate the recognized source even when the previous result is complete");
    set_text(source, L"Corrected draft");
    SendMessageW(source, EM_SETSEL, 1, 7);
    release = false;
    click_swap();
    check(wait_for(ordinary, [&] { return caption(result) == L"Old direction"; }), "Start translating the corrected OCR text");
    click_swap(); click_swap(); click_swap();
    check(caption(result).empty() && !IsWindowEnabled(copy), "Withdraw the old stream before submitting the final direction");
    release = true;
    check(wait_for(ordinary, [&] { return caption(result) == L"Current direction" && IsWindowEnabled(copy); }) &&
          server.request_count() == 7 && caption(source) == L"Corrected draft" && selected(from) == 2 && selected(to) == 0 &&
          prefs.translation_target_choice() == automatic_translation_target,
          "Coalesce rapid reversals, keep the edited source and leave the shared target on automatic");
    DWORD start{}, end{};
    SendMessageW(source, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    check(start == 1 && end == 7 && SendMessageW(source, EM_UNDO, 0, 0) && caption(source) == original,
          "Preserve the OCR selection and native undo history across retranslation");
    const std::wstring oversized(translation_text_limit + 1, L'a');
    set_text(source, oversized);
    click_swap();
    check(selected(from) == 2 && selected(to) == 0 && caption(source) == oversized && !IsWindowEnabled(copy) &&
          child(window, L"Static", L"Source exceeds 12,000 characters. Try a shorter passage."),
          "Explain the length limit before changing the direction of an oversized OCR draft");
}

void backup_translation_review(HWND owner, Point anchor) {
    const auto image = sample(L"BACKUP ROUTE");
    constexpr auto header = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n";
    const auto delta = [](SOCKET socket, std::string_view text) {
        return write_all(socket, "data: {\"choices\":[{\"delta\":{\"content\":" + quote_json_utf8(text) + "}}]}\n\n");
    };
    const auto expect = [](std::string_view request) {
        return request.find("BACKUP ROUTE") != request.npos && request.find("Simplified Chinese") != request.npos;
    };
    // Keep the first stream open until the UI has actually observed the
    // partial result. OCR startup and stream delivery have separate deadlines.
    std::promise<void> allow_fallback;
    const auto inspected = allow_fallback.get_future();
    std::atomic<bool> primary_sent{};
    LoopbackHttp primary(std::vector<LoopbackHttp::Exchange>{
        {[&](SOCKET socket) {
            if (write_all(socket, header) && delta(socket, "Incomplete primary")) {
                primary_sent = true;
                inspected.wait_for(12s);
            }
        }, expect},
        {[&](SOCKET socket) { if (write_all(socket, header)) delta(socket, R"({"0":"Old"})"); }, expect},
    });
    LoopbackHttp backup(std::vector<LoopbackHttp::Exchange>{
        {[&](SOCKET socket) {
            if (write_all(socket, header) && delta(socket, "Backup result")) write_all(socket, "data: [DONE]\n\n");
        }, expect},
        {[&](SOCKET socket) {
            if (write_all(socket, header) && delta(socket, R"({"0":"New"})")) write_all(socket, "data: [DONE]\n\n");
        }, expect},
    });
    Preferences prefs;
    prefs.language = Language::English;
    auto& profiles = prefs.translation_profiles;
    profiles.entries = {
        {L"Primary fixture", {true, primary.origin() + L"/v1", L"fixture", TranslationProtocol::ChatCompletions, {1, 0, 0, {}}}},
        {L"Backup fixture", {true, backup.origin() + L"/v1", L"fixture", TranslationProtocol::ChatCompletions, {2, 0, 0, {}}}}};
    profiles.backup = profiles.entries[1].connection.credential_scope;
    BriefNotice notice;
    OcrTextFlow flow = OcrTextFlow::Lines;
    OcrWindow panel(owner, prefs, notice, flow);
    check(panel.open_translation(image, anchor), "Open the screenshot translation backup fixture");
    const auto window = panel.window();
    const auto source = child(window, L"Edit");
    const auto result = child(window, L"Edit", nullptr, source);
    const auto copy = child(window, L"Button", L"Copy translation");
    const bool recognized = wait_for(panel, [&] { return !caption(source).empty(); }, 5000);
    const bool sent = recognized && wait_for(panel, [&] { return primary_sent || backup.request_received(); });
    const bool partial = sent && primary_sent && wait_for(panel, [&] { return caption(result) == L"Incomplete primary"; });
    const bool blocked = !IsWindowEnabled(copy);
    const bool premature = backup.request_received();
    allow_fallback.set_value();
    if (!recognized || !partial || !blocked || premature)
        std::fprintf(stderr, "Backup review: source ready %d, primary requests %zu, sent %d, partial %d, copy blocked %d, early backup %d\n",
                     recognized, primary.request_count(), int(primary_sent.load()), partial, blocked, premature);
    check(recognized, "Complete local OCR before waiting for the primary service");
    check(sent && primary_sent, "Deliver the first partial response after validating the primary request");
    check(partial && blocked && !premature, "Show the attempted primary stream while its result remains unavailable to copy");
    check(wait_for(panel, [&] { return caption(result) == L"Backup result" && IsWindowEnabled(copy); }) &&
          primary.request_count() == 1 && backup.request_count() == 1, "Replace visible partial output after switching services");

    std::vector<std::pair<size_t, bool>> progress;
    const auto translated = std::async(std::launch::async, [&] {
        return translate_screenshot(image, profiles.default_service(), profiles.backup_for(profiles.default_service()), {},
            automatic_translation_target, {}, [&](ScreenshotTranslationProgress update) { progress.emplace_back(update.completed, update.reset); });
    }).get();
    if (primary.request_count() != 2 || backup.request_count() != 2)
        std::fprintf(stderr, "In-place OCR %d, translation %d, blocks %zu, requests %zu / %zu\n", static_cast<int>(translated.ocr),
                     static_cast<int>(translated.service.status), translated.block_count, primary.request_count(), backup.request_count());
    check(primary.request_count() == 2 && backup.request_count() == 2, "Send the OCR blocks to both in-place attempts");
    check(translated.used_backup && translated.service.status == TranslateStatus::Complete && translated.text == L"New" &&
          !translated.source.lines.empty(), "Keep the OCR and completed result of the in-place backup");
    check(translated.patches.size() == 1, "Render the final in-place patch");
    if (progress != std::vector<std::pair<size_t, bool>>{{1, false}, {0, true}, {1, false}}) {
        for (const auto& [completed, reset] : progress) std::fprintf(stderr, "In-place progress %zu, reset %d\n", completed, reset);
        check(false, "Reset primary in-place patches before adding backup patches");
    }
}
void automatic_review_rules(HWND owner, Point anchor) {
    const auto image = sample(L"DESKTOP TOOLS");
    const auto recognized = std::async(std::launch::async, [&] { return recognize_text(image); }).get();
    const auto expected = join_ocr_lines(recognized.lines);
    check(recognized.status == OcrStatus::Complete && !expected.empty(), "Recognize the automatic OCR sample with an installed language");
    struct Case { int char_limit; bool scrolling, alternate, promote, force_copy{}; };
    const std::array cases{Case{1, false, false, true}, Case{0, false, false, false}, Case{1, true, true, false},
                           Case{1, false, false, false, true}};
    for (const auto [char_limit, scrolling, alternate, promote, force_copy] : cases) {
        Preferences prefs;
        prefs.language = Language::English;
        prefs.ocr_auto_review = {0, char_limit, false, true};
        if (force_copy) {
            prefs.ocr_presentation = OcrPresentation::Review;
            check(OcrWindow::presentation(prefs, image, anchor, true, OcrMode::Text, monitor_dpi(anchor), scrolling, true).opens_review,
                  "Alt can still open the review panel from the forced copy entry point");
        }
        BriefNotice notice;
        auto layout = OcrTextFlow::Lines;
        bool opened_review = false;
        const auto clipboard = GetClipboardSequenceNumber();
        const auto copied = [&] { return GetClipboardSequenceNumber() != clipboard && clipboard_text(owner) == expected; };
        OcrWindow panel(owner, prefs, notice, layout, OcrMode::Text, [&](OcrWindow& compact) -> OcrWindow& {
            check(copied(), "Copy the recognized text before opening review");
            opened_review = true;
            compact.show_review();
            return compact;
        });
        check(panel.open(image, anchor, alternate, monitor_dpi(anchor), scrolling, force_copy), "Start the automatic OCR workflow");
        const auto window = panel.window();
        check((GetWindowLongPtrW(window, GWL_STYLE) & WS_THICKFRAME) == 0, "Start as a compact OCR notice");
        check(!panel.dismiss_copy_notice() && IsWindowVisible(window), "A new capture must not cancel OCR in progress");
        check(wait_for(panel, copied, 8000), "Copy successful OCR results in automatic and forced silent modes");
        check(opened_review == promote && ((GetWindowLongPtrW(window, GWL_STYLE) & WS_THICKFRAME) != 0) == promote,
              "Promote only when an enabled threshold is exceeded in automatic mode");
        check(panel.dismiss_copy_notice() == !promote && !!IsWindowVisible(window) == promote &&
              !panel.dismiss_copy_notice() && copied(), "Dismiss only finished copy notices and preserve the clipboard and review");
    }
}

void default_cloud_ocr(HWND owner, Point anchor, bool desktop) {
    const auto image = sample(L"DESKTOP TOOLS");
    const auto offline = join_ocr_lines(std::async(std::launch::async, [&] { return recognize_text(image); }).get().lines);
    check(!offline.empty(), "Find an installed offline OCR language for fallback");
    const auto request = [](std::string_view raw) {
        return raw.starts_with("POST /default-ocr HTTP/") && raw.find(R"({"base64":"iVBORw0KGgo)") != raw.npos;
    };
    const auto reply = [](SOCKET socket) {
        write_all(socket, "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\nConnection: close\r\n\r\nCloud alpha\nCloud beta");
    };
    std::atomic<bool> release{};
    std::vector<LoopbackHttp::Exchange> exchanges{{reply, request}};
    if (desktop) exchanges.push_back({reply, request});
    exchanges.push_back({[](SOCKET socket) {
        write_all(socket, "HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    }, request});
    if (desktop) exchanges.push_back({[&](SOCKET socket) {
        const auto end = GetTickCount64() + 4000;
        while (!release && GetTickCount64() < end) Sleep(5);
        reply(socket);
    }, request});
    LoopbackHttp server(std::move(exchanges));
    OcrServiceConfig config;
    config.endpoint = server.origin() + L"/default-ocr";
    check(save_ocr_service_config(OcrService::Custom, config), "Store the isolated default cloud OCR service");
    Preferences prefs;
    prefs.language = Language::English;
    prefs.ocr_presentation = OcrPresentation::Review;
    prefs.default_ocr_engine = L"custom";
    BriefNotice notice;
    auto layout = OcrTextFlow::Lines;
    OcrWindow panel(owner, prefs, notice, layout);
    check(panel.open(image, anchor, false), "Open direct review with the default OCR engine");
    const auto editor = child(panel.window(), L"Edit");
    constexpr std::wstring_view cloud = L"Cloud alpha\r\nCloud beta";
    check(wait_for(panel, [&] { return caption(editor) == cloud; }) && server.request_count() == 1,
          "Recognize the image once using the cloud default");
    check(panel.open_translation(image, anchor) && wait_for(panel, [&] { return caption(editor) == offline; }) && server.request_count() == 1,
          "Screenshot translation keeps image recognition local with a cloud OCR default");

    if (desktop) {
        prefs.ocr_presentation = OcrPresentation::Automatic;
        prefs.ocr_auto_review = {1, 0, false, false};
        bool review = false;
        const auto sequence = GetClipboardSequenceNumber();
        OcrWindow compact(owner, prefs, notice, layout, OcrMode::Text, [&](OcrWindow& source) -> OcrWindow& {
            check(GetClipboardSequenceNumber() != sequence && clipboard_text(owner) == cloud, "Copy cloud text before promoting to review");
            panel.review_from(source);
            review = true;
            return panel;
        });
        check(compact.open(image, anchor, false) && wait_for(compact, [&] { return review && caption(editor) == cloud; }) &&
              server.request_count() == 2, "Open the existing review with cached cloud text and no second request");
    }

    prefs.ocr_presentation = OcrPresentation::Review;
    size_t completed_requests = desktop ? 3 : 2;
    check(panel.open(image, anchor, false) && wait_for(panel, [&] { return caption(editor) == offline; }) &&
          server.request_count() == completed_requests, "Fall back to offline OCR after the default cloud engine fails");

    if (desktop) {
        prefs.ocr_presentation = OcrPresentation::Copy;
        const auto sequence = GetClipboardSequenceNumber();
        OcrWindow compact(owner, prefs, notice, layout, OcrMode::Text, [&](OcrWindow& source) -> OcrWindow& {
            panel.review_from(source);
            return panel;
        });
        check(compact.open(image, anchor, false) && wait_for(compact, [&] { return server.request_count() == completed_requests + 1; }),
              "Start a cloud request before asking to open review");
        const auto review = child(compact.window(), L"Button", L"Open review");
        SendMessageW(review, BM_CLICK, 0, 0);
        check(!IsWindowEnabled(review), "Queue review without sending the image again");
        release = true;
        check(wait_for(compact, [&] { return caption(editor) == cloud; }) && server.request_count() == ++completed_requests &&
              GetClipboardSequenceNumber() == sequence, "Move in-flight OCR into review without copying or repeating the request");
    }
    server.join();
    prefs.ocr_presentation = OcrPresentation::Review;
    check(clear_ocr_service_config(OcrService::Custom) && panel.open(image, anchor, false) &&
          wait_for(panel, [&] { return caption(editor) == offline; }) && server.request_count() == completed_requests,
          "A removed default engine uses offline OCR");
}

void default_formula_recognition(HWND owner, Point anchor, bool desktop) {
    const auto image = sample(L"12 + 34 = 46");
    const auto offline = formula_latex(join_ocr_lines(std::async(std::launch::async, [&] { return recognize_formula(image); }).get().lines));
    check(!offline.empty(), "Recognize a local equation for the formula fallback fixture");
    const auto request = [](std::string_view raw) {
        return raw.starts_with("POST /default-formula HTTP/") && raw.find("Transcribe the visible mathematical notation") != raw.npos &&
               raw.find("data:image/png;base64,") != raw.npos;
    };
    LoopbackHttp server(std::vector<LoopbackHttp::Exchange>{
        {[](SOCKET socket) {
            write_all(socket, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n");
            write_all(socket, R"({"choices":[{"message":{"content":"$$ x^{2} + y^{2} = z^{2} $$"},"finish_reason":"stop"}]})");
        }, request},
        {[](SOCKET socket) {
            write_all(socket, "HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        }, request},
    });
    Preferences prefs;
    prefs.language = Language::English;
    prefs.formula_wrap = FormulaWrap::InlineDollar;
    auto& model = prefs.translation_profiles.entries.front().connection;
    model = {true, server.origin() + L"/default-formula", L"formula-fixture"};
    check(SUCCEEDED(CoCreateGuid(&model.credential_scope)), "Assign the loopback model its own credential scope");
    wchar_t model_key[39]{};
    check(StringFromGUID2(model.credential_scope, model_key, 39) == 39, "Format the loopback formula model ID");
    BriefNotice notice;
    auto flow = OcrTextFlow::Lines;
    OcrWindow panel(owner, prefs, notice, flow, OcrMode::Formula);
    check(panel.open(image, anchor, false), "Open formula review before opting into a remote default");
    const auto window = panel.window();
    const auto editor = child(window, L"Edit");
    const auto engine = child(window, L"ComboBox");
    const auto format = child(window, L"ComboBox", nullptr, engine);
    check(wait_for(panel, [&] { return caption(editor) == offline; }) && server.request_count() == 0 &&
          SendMessageW(format, CB_GETCURSEL, 0, 0) == 1, "Use local formula recognition and honor the preferred copy format");
    prefs.default_formula_engine = model_key;
    constexpr std::wstring_view cloud = L"x^{2} + y^{2} = z^{2}";
    check(panel.open(image, anchor, false) && wait_for(panel, [&] { return caption(editor) == cloud; }) &&
          server.request_count() == 1 && SendMessageW(engine, CB_GETCURSEL, 0, 0) == 1, "Automatically recognize with the opted-in formula model");
    check(panel.open(image, anchor, false) && wait_for(panel, [&] { return caption(editor) == offline; }) &&
          server.request_count() == 2 && SendMessageW(engine, CB_GETCURSEL, 0, 0) == 0, "Fall back after the default formula model fails");
    server.join();
    model.enabled = false;
    check(panel.open(image, anchor, false) && wait_for(panel, [&] { return caption(editor) == offline; }) &&
          server.request_count() == 2 && SendMessageW(engine, CB_GETCURSEL, 0, 0) == 0, "Stay offline if the preferred formula model is disabled");
    if (!desktop) return;
    set_text(editor, cloud);
    SendMessageW(format, CB_SETCURSEL, 3, 0);
    const auto copy = child(window, L"Button", L"Copy LaTeX");
    const auto sequence = GetClipboardSequenceNumber();
    SendMessageW(copy, BM_CLICK, 0, 0);
    Preferences reloaded;
    reloaded.load();
    check(GetClipboardSequenceNumber() != sequence && clipboard_text(owner) == wrap_formula(cloud, FormulaWrap::DisplayBrackets) &&
          panel.ready_to_release() && reloaded.formula_wrap == FormulaWrap::DisplayBrackets,
          "Copy using LaTeX display brackets, close the formula panel and remember the format");
}

void original_image_actions(HWND owner, Point anchor, bool desktop) {
    Preferences prefs;
    prefs.language = Language::English;
    prefs.ocr_presentation = OcrPresentation::Copy;
    BriefNotice notice;
    auto flow = OcrTextFlow::Lines;
    OcrWindow compact(owner, prefs, notice, flow);
    OcrWindow review(owner, prefs, notice, flow);
    check(review.open(sample(L"PREVIOUS CAPTURE"), anchor, true), "Open the existing review before a silent capture");
    check(review.original_image() && review.original_image()->dpi == monitor_dpi(anchor),
          "Use the source monitor DPI if an image has no capture DPI");
    const auto image = std::make_shared<const Image>(sample(L"12 + 34 = 46"));
    check(compact.open(image, anchor, false, 144), "Open isolated silent recognition with a 150% source");
    check(!compact.original_image() && !IsWindowVisible(child(compact.window(), L"Button", L"Pin image")) &&
          !IsWindowVisible(child(compact.window(), L"Button", L"LaTeX…")), "Keep source actions in the full review");
    review.review_from(compact);
    const auto original = review.original_image();
    check(original && original->pixels == image && original->dpi == 144 && original->anchor == anchor,
          "Retain the exact source image and capture DPI when moving from silent OCR to review");

    const auto expect_action = [&](OcrWindow& window, HWND button, OcrImageAction action) {
        check(IsWindowVisible(button) && IsWindowEnabled(button) && (GetWindowLongPtrW(button, GWL_STYLE) & WS_TABSTOP),
              "Offer the source action as an enabled, keyboard-accessible button");
        if (desktop) {
            SetActiveWindow(window.window());
            SetFocus(button);
            check(GetFocus() == button, "Focus the source action in the review window");
            key(VK_SPACE);
        } else {
            SendMessageW(window.window(), WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(button), BN_CLICKED), reinterpret_cast<LPARAM>(button));
        }
        MSG dispatched{};
        check(wait_for(window, [&] {
            return PeekMessageW(&dispatched, owner, ocr_original_image_action, ocr_original_image_action, PM_REMOVE) != FALSE;
        }, 2000, ocr_original_image_action) && dispatched.wParam == static_cast<WPARAM>(action) &&
              dispatched.lParam == reinterpret_cast<LPARAM>(window.window()), "Route the chosen action to the correct review window");
    };
    const auto pin = child(review.window(), L"Button", L"Pin image");
    const auto latex = child(review.window(), L"Button", L"LaTeX…");
    name(pin, L"Pin image");
    name(latex, L"LaTeX…");
    check(GetNextDlgTabItem(review.window(), pin, FALSE) == latex, "Reach the consecutive source actions with Tab");
    expect_action(review, pin, OcrImageAction::Pin);
    expect_action(review, latex, OcrImageAction::Formula);

    prefs.language = Language::Chinese;
    check(set_result_editor_font_size(ResultWindowKind::Formula, 18), "Save a different size for the formula review");
    OcrWindow formula(owner, prefs, notice, flow, OcrMode::Formula);
    check(formula.open(original->pixels, original->anchor, false, original->dpi), "Open formula recognition from the original image");
    const auto formula_source = formula.original_image();
    check(formula_source && formula_source->pixels == image && formula_source->dpi == 144 &&
          !FindWindowExW(formula.window(), nullptr, L"Button", L"LaTeX…"), "Share original pixels with the formula window");
    const auto expect_settings = [&](OcrWindow& window, const wchar_t* label, UINT target) {
        const auto button = child(window.window(), L"Button", label);
        name(button, label);
        check(IsWindowVisible(button), "Show direct settings in the full review");
        SendMessageW(window.window(), WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(button), BN_CLICKED), reinterpret_cast<LPARAM>(button));
        MSG dispatched{};
        check(wait_for(window, [&] {
            return PeekMessageW(&dispatched, owner, target, target, PM_REMOVE) != FALSE;
        }, 2000, target), "Route the review settings action to the requested tab");
    };
    expect_settings(review, L"Settings…", recognition_settings);
    expect_settings(formula, L"设置…", recognition_settings);
    name(child(formula.window(), L"Button", L"深色外观"), L"深色外观");
    check(font_height(child(formula.window(), L"Edit")) == dip(18, monitor_dpi(original->anchor)),
          "Restore the LaTeX source size separately from normal OCR");
    const auto formula_pin = child(formula.window(), L"Button", L"贴原图");
    name(formula_pin, L"贴原图");
    expect_action(formula, formula_pin, OcrImageAction::Pin);

    prefs.language = Language::English;
    for (auto& service : prefs.translation_profiles.entries) service.connection.enabled = false;
    const auto translated = std::make_shared<const Image>(sample(L"TRANSLATE THIS CAPTURE"));
    check(review.open_translation(translated, anchor, {}, 120), "Reuse the review for a screenshot translation");
    const auto translation_source = review.original_image();
    check(translation_source && translation_source->pixels == translated && translation_source->dpi == 120,
          "Use the current screenshot for the translation review's original image actions");
    expect_settings(review, L"Settings…", translation_settings);
    expect_action(review, pin, OcrImageAction::Pin);
    expect_action(review, latex, OcrImageAction::Formula);

    SendMessageW(review.window(), WM_CLOSE, 0, 0);
    check(!review.original_image() && formula.original_image()->pixels == image, "Closing OCR preserves the open formula source");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 3) return run_ocr_worker(std::wstring(argv[1]) + L" " + argv[2]).value_or(2);
    enable_ocr_worker();
    const bool messages_only = argc == 2 && std::wstring_view(argv[1]) == L"--messages-only";
    const bool views = argc == 2 && std::wstring_view(argv[1]) == L"--hosted-views";
    if (views && !desktop_test::hosted_view_desktop()) return 77;
    if (!messages_only && !views && !GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0)) return 77;
    if (!messages_only && !AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(), DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
        std::fputs("The test manifest must enable per-monitor DPI awareness V2\n", stderr);
        return 1;
    }
    const auto initialized = OleInitialize(nullptr);
    if (FAILED(initialized)) {
        std::fprintf(stderr, "Couldn't initialize OLE (0x%08lX)\n", static_cast<unsigned long>(initialized));
        return 1;
    }
    struct Ole { ~Ole() { OleUninitialize(); } } ole;
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return 1;
    struct Network { ~Network() { WSACleanup(); } } network;
    try {
        TestRegistry registry;
        registry.isolate();
        const auto owner = CreateWindowExW(0, L"STATIC", L"WSnip OCR review test", WS_OVERLAPPED, 0, 0, 1, 1,
                                          nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        check(owner != nullptr, "Create the test owner window");
        const auto anchor = handle_point(work_area(screen_cursor()), Handle::None);
        check(set_result_window_pinned(ResultWindowKind::Ocr, true), "Keep the test review open when copying");
        if (views) {
            hosted_ocr_views(owner, anchor);
            DestroyWindow(owner);
            return 0;
        }
        if (!messages_only) {
            review(owner, anchor, false);
            review(owner, anchor, true);
            screenshot_translation_review(owner, anchor);
            automatic_review_rules(owner, anchor);
        }
        review_header(owner, anchor);
        review_language_layout(owner, anchor);
        reflow_translation(owner, anchor, !messages_only);
        backup_translation_review(owner, anchor);
        default_cloud_ocr(owner, anchor, !messages_only);
        default_formula_recognition(owner, anchor, !messages_only);
        original_image_actions(owner, anchor, !messages_only);
        DestroyWindow(owner);
        std::puts(messages_only ? "OCR review passed layout, streaming, automatic translation, backup and cached handoff via window messages"
                               : "OCR review passed layout, editing, keyboard, MSAA, streaming, parallel results, automatic translation, backup, cancellation and cached handoff");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
