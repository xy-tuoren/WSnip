#include "loopback_http.hpp"
#include "hosted-desktop/environment.hpp"
#include "hosted-desktop/menu_input.hpp"
#include "win/overlay.hpp"
#include "win/image_io.hpp"

#include <dwmapi.h>
#include <oleacc.h>

#include <future>
#include <iostream>
#include <stdexcept>

namespace {
using namespace wsnip;
using namespace wsnip::win;

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct TestRegistry {
    std::wstring subkey;
    HKEY key{};
    bool active{};
    void open() {
        GUID guid{};
        wchar_t id[40]{};
        check(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid, id, 40), "Name the annotation fixture");
        subkey = L"Software\\WSnip-test-" + std::wstring(id);
        check(RegCreateKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, nullptr, 0,
                              KEY_ALL_ACCESS, nullptr, &key, nullptr) == ERROR_SUCCESS, "Open a private registry");
        active = RegOverridePredefKey(HKEY_CURRENT_USER, key) == ERROR_SUCCESS;
        check(active, "Isolate annotation preferences");
    }
    ~TestRegistry() {
        if (active) RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
        if (key) {
            RegCloseKey(key);
            RegDeleteTreeW(HKEY_CURRENT_USER, subkey.c_str());
        }
    }
};

// Exercise the actual editor without sending input to the user's desktop or using the clipboard.
struct CanvasInput {
    HWND window{};
    void key(UINT code, bool control = false, bool shift = false, bool repeated = false) const {
        std::array<BYTE, 256> previous{}, current{};
        check(GetKeyboardState(previous.data()), "Read fixture keyboard state");
        current[VK_CONTROL] = control ? 0x80 : 0;
        current[VK_SHIFT] = shift ? 0x80 : 0;
        check(SetKeyboardState(current.data()), "Set fixture keyboard state");
        SendMessageW(window, WM_KEYDOWN, code, repeated ? (1LL << 30) | 1 : 1);
        SetKeyboardState(previous.data());
    }
    void mouse(UINT message, Point p) const {
        SendMessageW(window, message, message == WM_LBUTTONDOWN ? MK_LBUTTON : 0, MAKELPARAM(p.x, p.y));
    }
    void click(Point p) const {
        mouse(WM_LBUTTONDOWN, p);
        mouse(WM_LBUTTONUP, p);
    }
    void drag(Point from, Point to) const {
        mouse(WM_LBUTTONDOWN, from);
        mouse(WM_MOUSEMOVE, to);
        mouse(WM_LBUTTONUP, to);
    }
};

struct Editor : CanvasInput {
    Overlay overlay;
    Rect client{}, image{};
    int dpi{};

    Editor(HWND parent, Preferences& prefs, AnnotationCanvas canvas)
        : overlay(parent, prefs, canvas) {
        check(overlay.open(canvas.region, {parent, true, canvas.transformed}), "Open the inline editor");
        window = overlay.window();
        dpi = static_cast<int>(GetDpiForWindow(window));
        RECT bounds{};
        GetClientRect(parent, &bounds);
        client = rect(bounds);
        image = aspect_fit_rect({dip(20, dpi), dip(20, dpi), client.right - dip(47, dpi), client.bottom - dip(103, dpi)},
                                {canvas.base->width(), canvas.base->height()});
    }
    HWND edit(Point at) const {
        mouse(WM_LBUTTONDBLCLK, at);
        mouse(WM_LBUTTONUP, at);
        const auto child = FindWindowExW(window, nullptr, L"EDIT", nullptr);
        check(child != nullptr, "Open an existing annotation in the native editor");
        return child;
    }
    void commit(HWND editor, UINT key_code = VK_RETURN) const {
        SendMessageW(editor, WM_KEYDOWN, key_code, 1);
        MSG message{};
        while (IsWindow(editor) && PeekMessageW(&message, window, WM_APP, 0xbfff, PM_REMOVE))
            DispatchMessageW(&message);
        check(!IsWindow(editor), "Close the inline text control");
    }
    void button(Tool tool, Item item) const {
        const auto bar = layout_toolbar(image, client, dpi, tool, false, ToolbarUse::CollageSource);
        const auto frame = bar.frame(item);
        check(!frame.empty(), "Find style button");
        click(handle_point(frame, Handle::None));
    }
    AnnotationCanvas apply() {
        key(VK_RETURN);
        auto edit = overlay.take_edit();
        check(edit && edit->action == Output::Apply, "Apply the whole editor document");
        return std::move(edit->canvas);
    }
};

void exercise(HWND host) {
    Preferences prefs;
    prefs.language = Language::English;
    auto base = std::make_shared<Image>(760, 400, 0xffecf1f5);
    AnnotationCanvas canvas{base, base->bounds(), {}, 0, {}};
    const int margin = dip(20, static_cast<int>(GetDpiForWindow(host)));
    const auto at = [margin](int x, int y) { return Point{x + margin, y + margin}; };
    {
        Editor editor(host, prefs, canvas);
        editor.button(Tool::Arrow, Item::PolylineMode);
        check(prefs.annotations.stroke.polyline, "Enable angular lines in the arrow subbar");
        editor.click(at(50, 60));
        editor.click(at(180, 60));
        editor.click(at(180, 120));
        editor.key('Z', true);
        editor.click(at(180, 155));
        editor.key(VK_DELETE);
        editor.click(at(180, 185));
        editor.mouse(WM_MOUSEMOVE, at(390, 255));
        editor.key(VK_RETURN);
        SendMessageW(editor.window, WM_KEYDOWN, VK_RETURN, 1 | (1L << 30));
        check(!editor.overlay.take_edit(), "First Enter completes the line without closing the editor");
        editor.button(Tool::Arrow, Item::DashedLine);
        canvas = editor.apply();
        check(canvas.document.marks().size() == 1, "A multi-click arrow is one object");
        const auto& arrow = *canvas.document.marks().front();
        check(arrow.tool == Tool::Arrow && arrow.polyline && arrow.dashed &&
              arrow.from == Point{50,60} && arrow.to == Point{180,185} &&
              arrow.anchors == std::vector<Point>{{180,60}}, "Undo, delete and hover preserve only confirmed vertices");
        canvas.document.undo();
        check(!canvas.document.marks().front()->dashed, "One undo removes the style change");
        canvas.document.undo();
        check(canvas.document.marks().empty(), "The next undo removes the entire polyline");
        canvas.document.redo();
        canvas.document.redo();
    }
    {
        Editor editor(host, prefs, canvas);
        editor.key('4');
        editor.click(at(265, 45));
        editor.click(at(265, 210));
        editor.mouse(WM_LBUTTONDBLCLK, at(266, 210));
        editor.mouse(WM_LBUTTONUP, at(266, 210));
        editor.click(at(325, 45));
        editor.click(at(325, 210));
        editor.key(VK_ESCAPE);
        editor.mouse(WM_LBUTTONDOWN, at(410, 45));
        editor.mouse(WM_LBUTTONUP, at(410, 210));
        editor.click(at(530, 45));
        editor.click(at(530, 210));
        editor.mouse(WM_MOUSEMOVE, at(655, 305));
        editor.key('7');
        editor.key(VK_UP);
        editor.key(VK_OEM_PLUS);
        editor.key('M');
        editor.key(VK_OEM_MINUS);
        canvas = editor.apply();
        const auto& marks = canvas.document.marks();
        check(marks.size() == 4 && marks[1]->anchors.empty() && marks[1]->to == Point{265,210} &&
              marks[2]->from == Point{410,45} && marks[2]->to == Point{410,210} && marks[3]->to == Point{530,210},
              "Double-click never adds an extra vertex, Escape cancels, dragging and tool switches have clean ends");
        check(prefs.annotations.mask_step == 2 && prefs.annotations.text_step == 5 &&
              prefs.annotations.stroke.thickness == 3 && prefs.annotations.brush == Tool::Line,
              "Keyboard steps and the last brush are shared independently");
    }
    {
        Preferences loaded;
        loaded.load();
        check(loaded.annotations == prefs.annotations, "Reopening restores the editor defaults");
        canvas.transformed = true;
        Mark older;
        older.tool = Tool::Arrow;
        older.from = {90, 310};
        older.to = {300, 310};
        older.color = 0xffdd539a;
        older.size = 8;
        canvas.document.push(older);
        Editor editor(host, loaded, canvas);
        editor.click(at(140, 310));
        editor.button(Tool::Arrow, Item::Color4);
        auto changed = editor.apply();
        const auto& mark = *changed.document.marks().back();
        check(mark.color == annotation_colors[4] && mark.size == 8 && !mark.polyline && !mark.dashed &&
              loaded.annotations.stroke.selected_color == annotation_colors[4] &&
              loaded.annotations.stroke.thickness == 3 && loaded.annotations.stroke.polyline && loaded.annotations.stroke.dashed &&
              loaded.annotations.last_tool == Tool::Mosaic, "Selecting an old arrow changes only the explicitly edited field");
    }
    {
        AnnotationCanvas elbows{base, base->bounds(), {}, 0, {}};
        Mark bent;
        bent.tool = Tool::Line;
        bent.polyline = true;
        bent.from = {45, 70};
        bent.anchors = {{49, 70}, {49, 250}};
        bent.to = {355, 250};
        bent.size = 3;
        elbows.document.push(bent);
        Editor editor(host, prefs, elbows);
        editor.key('0');
        editor.click(at(150, 250));
        editor.drag(at(49, 70), at(120, 70));
        editor.drag(at(202, 250), at(202, 320));
        editor.mouse(WM_LBUTTONDBLCLK, at(49, 250));
        editor.mouse(WM_LBUTTONUP, at(49, 250));
        auto result = editor.apply();
        check(result.document.marks().size() == 1 && result.document.marks().front()->from == bent.from &&
              result.document.marks().front()->anchors == std::vector<Point>{{120, 70}, {202, 320}},
              "Pick a close vertex without moving the endpoint, insert a midpoint and remove another vertex");
        result.document.undo();
        check(result.document.marks().front()->anchors == std::vector<Point>{{120, 70}, {49, 250}, {202, 320}},
              "A double click removes exactly one vertex in its own undo step");
    }
    {
        AnnotationCanvas text{base, base->bounds(), {}, 0, {}};
        Mark note;
        note.tool = Tool::Text;
        note.from = {100, 130};
        note.color = 0xffba2636;
        note.size = 27;
        note.capsule = true;
        note.text = L"note";
        note.callout_tail = {35, 265};
        text.document.push(note);
        const auto point = at(111, 141);
        const auto previous = prefs.annotations;
        Editor editor(host, prefs, text);
        auto input = editor.edit(point);
        SetWindowTextW(input, L"  第一行\r\nsecond line  ");
        editor.commit(input);
        editor.key(VK_ESCAPE);
        input = editor.edit(point);
        SetWindowTextW(input, L"discarded changes");
        editor.commit(input, VK_ESCAPE);
        input = editor.edit(point);
        editor.commit(input); // unchanged
        input = editor.edit(point);
        SetWindowTextW(input, L" \t\u3000 ");
        editor.commit(input);
        auto result = editor.apply();
        check(result.document.marks().empty(), "Committing an empty existing label removes it");
        result.document.undo();
        const auto& restored = *result.document.marks().front();
        check(restored.callout_tail == note.callout_tail && restored.text == L"第一行\r\nsecond line" &&
              restored.capsule && restored.color == note.color && restored.size == note.size &&
              restored.measured_text.y > 27 && previous == prefs.annotations,
              "Re-editing preserves the callout and its style without replacing the defaults");
        result.document.undo();
        check(result.document.marks().front()->text == note.text, "Cancel and unchanged edits add no undo steps");
    }
    {
        Preferences size_prefs;
        size_prefs.annotations.select(Tool::Arrow);
        size_prefs.annotations.stroke.thickness = 3;
        AnnotationCanvas edit{base, base->bounds(), {}, 0, {}};
        Mark arrow;
        arrow.tool = Tool::Arrow;
        arrow.from = {90, 310};
        arrow.to = {300, 310};
        arrow.size = 8;
        edit.document.push(arrow);
        Editor editor(host, size_prefs, edit);
        editor.click(at(140, 310));
        const auto slider = layout_toolbar(editor.image, editor.client, editor.dpi, Tool::Arrow, false,
                                           ToolbarUse::CollageSource).frame(Item::Thickness);
        check(!slider.empty(), "Reach the embedded size slider");
        const auto point = [&](int step) {
            return Point{slider_thumb(slider, editor.dpi, Tool::Arrow, step), (slider.top + slider.bottom) / 2};
        };
        editor.mouse(WM_LBUTTONDOWN, point(2));
        editor.mouse(WM_MOUSEMOVE, point(14));
        editor.key(VK_ESCAPE);
        editor.mouse(WM_LBUTTONUP, point(14));
        check(size_prefs.annotations.stroke.thickness == 3, "Escape discards the live preview without saving a default");
        editor.mouse(WM_LBUTTONDOWN, point(7));
        SendMessageW(editor.window, WM_CANCELMODE, 0, 0);
        check(size_prefs.annotations.stroke.thickness == 3, "Lost capture cancels a slider gesture");
        editor.mouse(WM_LBUTTONDOWN, point(2));
        for (int size : {4, 8, 12, 20, 16}) editor.mouse(WM_MOUSEMOVE, point(size));
        editor.key(VK_RETURN);
        check(!editor.overlay.take_edit() && size_prefs.annotations.stroke.thickness == 3,
              "Neither export nor persist an intermediate slider position");
        editor.mouse(WM_LBUTTONUP, point(10));
        check(size_prefs.annotations.stroke.thickness == 10, "Commit the release position once");
        auto result = editor.apply();
        const auto released_size = static_cast<float>(dip(10, editor.dpi));
        check(result.document.marks().size() == 1 && result.document.marks().front()->size == released_size,
              "A slider edits the selected arrow without adding a mark");
        result.document.undo();
        check(result.document.marks().size() == 1 && result.document.marks().front()->size == 8,
              "One undo restores the entire drag");
        result.document.redo();
        check(result.document.marks().front()->size == released_size, "Redo restores the released size");
    }
    {
        Preferences eraser_prefs;
        eraser_prefs.annotations.select(Tool::Eraser);
        eraser_prefs.annotations.stroke.thickness = 3;
        AnnotationCanvas drawing{base, base->bounds(), {}, 0, {}};
        Mark stroke;
        stroke.tool = Tool::Pen;
        stroke.from = {70, 70};
        stroke.to = {250, 70};
        stroke.path = {stroke.from, stroke.to};
        stroke.size = 2;
        drawing.document.push(stroke);
        stroke.from.y = stroke.to.y = 120;
        stroke.path = {stroke.from, stroke.to};
        drawing.document.push(stroke);
        const auto original = drawing.document.marks();
        {
            Editor precise(host, eraser_prefs, drawing);
            precise.click(at(150, 70 + dip(13, precise.dpi)));
            auto untouched = precise.apply();
            check(untouched.document.marks() == original, "An eraser of radius nine leaves a stroke thirteen units away");
        }
        {
            Editor precise(host, eraser_prefs, drawing);
            precise.click(at(150, 70));
            auto split = precise.apply();
            check(split.document.marks().size() == 3 && !split.document.hit({150, 70}, 0) &&
                  split.document.hit({150, 120}, 0).has_value(), "Only erase the touched segment");
            split.document.undo();
            check(split.document.marks() == original, "Restore both strokes after a partial erase");
        }
        Editor editor(host, eraser_prefs, drawing);
        editor.button(Tool::Eraser, Item::ClearAnnotations);
        editor.key('Z', true);
        auto result = editor.apply();
        check(result.document.marks() == original, "One undo restores all marks cleared by the eraser button");
        result.document.redo();
        check(result.document.marks().empty(), "The clear button produces exactly one undoable edit");
    }
    {
        Preferences mask_prefs;
        mask_prefs.language = Language::English;
        mask_prefs.capture_tool_id = 1;
        mask_prefs.annotations.select(Tool::Mosaic);
        Editor editor(host, mask_prefs, {base, base->bounds(), {}, 0, {}});
        editor.button(Tool::Mosaic, Item::SolidRedaction);
        editor.button(Tool::SolidRedaction, Item::Color4);
        editor.drag(at(69, 80), at(375, 169));
        editor.button(Tool::SolidRedaction, Item::Black);
        auto result = editor.apply();
        check(result.document.marks().size() == 1 &&
              result.document.marks().front()->tool == Tool::SolidRedaction &&
              result.document.marks().front()->color == 0xff000000u &&
              mask_prefs.annotations.redaction_color == 0xff000000u &&
              mask_prefs.annotations.stroke == AnnotationStyle{} && mask_prefs.capture_tool_id == 1,
              "Edit the masking color without affecting ink, or applying the capture default in another editor");
        result.document.undo();
        check(result.document.marks().front()->color == annotation_colors[4], "Undo a solid masking color edit");
    }
}

std::wstring accessible_text(HWND window, bool description) {
    ComPtr<IAccessible> control;
    check(SUCCEEDED(AccessibleObjectFromWindow(window, static_cast<DWORD>(OBJID_CLIENT), IID_IAccessible,
        reinterpret_cast<void**>(control.GetAddressOf()))), "Read the screenshot selection through MSAA");
    VARIANT self{};
    self.vt = VT_I4;
    self.lVal = CHILDID_SELF;
    BSTR text{};
    if (description) control->get_accDescription(self, &text);
    else control->get_accName(self, &text);
    const std::wstring value = text ? text : L"";
    SysFreeString(text);
    return value;
}

bool await_description(HWND window, std::wstring_view part, int timeout_ms = 5000) {
    const auto deadline = GetTickCount64() + timeout_ms;
    while (GetTickCount64() < deadline) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (accessible_text(window, true).find(part) != std::wstring::npos) return true;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 20, QS_ALLINPUT);
    }
    return false;
}

void with_test_image(const Image& panel, const auto& exercise_window) {
    const auto work = work_area(screen_cursor());
    const auto frame = panel.bounds().offset(work.left + (work.width() - panel.width()) / 2,
                                             work.top + (work.height() - panel.height()) / 2);
    check(intersect(frame, work) == frame, "Fit the chart on the test desktop");
    struct Source {
        HBITMAP image{};
        HWND window{};
        ~Source() {
            if (window) DestroyWindow(window);
            if (image) DeleteObject(image);
        }
    } source;
    source.image = create_clipboard_bitmap(panel);
    source.window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP | SS_BITMAP,
        frame.left, frame.top, frame.width(), frame.height(), nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(source.image && source.window, "Create the test chart window");
    SendMessageW(source.window, STM_SETIMAGE, IMAGE_BITMAP, reinterpret_cast<LPARAM>(source.image));
    ShowWindow(source.window, SW_SHOWNOACTIVATE);
    UpdateWindow(source.window);

    exercise_window(frame);
}

void test_masks(HWND host, Rect frame) {
    for (const auto [preset, tool] : {CaptureToolChoice{12, Tool::SolidRedaction}, {8, Tool::Mosaic}, {9, Tool::Blur}}) {
        DwmFlush();
        Preferences prefs;
        prefs.auto_snap_mode = AutoSnapMode::Off;
        prefs.language = Language::English;
        prefs.capture_tool_id = preset;
        Overlay overlay(host, frame, {}, prefs, false);
        check(overlay.open_capture() == Overlay::CaptureResult::Ready, "Start a regular screenshot");
        const CanvasInput input{overlay.window()};
        input.drag({57, 41}, {782, 490});
        check(prefs.annotations.last_tool == Tool::Select, "Preselection alone leaves the last tool unchanged");
        const auto has_code = [&] { return accessible_text(input.window, true).find(L"Codes found") != std::wstring::npos; };
        check(await_description(input.window, L"Codes found"), "The unmasked QR offers actions");
        if (tool == Tool::SolidRedaction) {
            const auto toolbar = layout_toolbar({57, 41, 782, 490}, {0, 0, frame.width(), frame.height()},
                static_cast<int>(GetDpiForWindow(input.window)), tool, false, ToolbarUse::Capture,
                false, {}, !prefs.shelf_includes_recent);
            const auto scan = toolbar.frame(Item::Redact);
            check(!scan.empty(), "Find automatic redaction");
            input.click(handle_point(scan, Handle::None));
            check(accessible_text(input.window, true).find(L"Scanning") != std::wstring::npos, "Start the offline scan");
            input.key(VK_RETURN);
            check(!overlay.take_result(), "Never output the pre-scan image while the mask job is pending");
            input.key(VK_ESCAPE);
        }
        input.mouse(WM_LBUTTONDOWN, {212, 87});
        input.mouse(WM_MOUSEMOVE, {570, 408});
        for (UINT key : {VK_RETURN, int('C'), int('S'), int('P'), int('T'), int('Y')}) {
            input.key(key);
            check(!overlay.take_result(), "Do not submit an uncommitted mask");
        }
        input.mouse(WM_LBUTTONUP, {570, 408});
        check(prefs.annotations.last_tool == tool && !has_code(), "A mask hides the original code and records the tool");
        input.key(VK_TAB, false, true);
        check(accessible_text(input.window, false).find(L"Hide code") == std::wstring::npos,
              "Shift+Tab must not reach a masked code");
        input.key('Z', true);
        check(has_code(), "Undo restores the QR actions");
        input.key('Y', true);
        check(!has_code(), "Redo hides the QR actions");
        input.key('T');
        auto result = overlay.take_result();
        check(result && result->action == Output::Ocr && result->image.bounds() == Rect{0, 0, 725, 449},
              "Pass the selected physical pixels to recognition");
        if (tool == Tool::SolidRedaction) {
            for (int y = 46; y < 367; ++y) {
                const auto row = result->image.row(y);
                check(std::all_of(row + 155, row + 513, [](uint32_t pixel) { return pixel == 0xff000000; }),
                      "The recognition image includes every masked pixel");
            }
        }
    }
}

void test_translated_keys(HWND host, Rect frame) {
    WSADATA data{};
    check(WSAStartup(MAKEWORD(2, 2), &data) == 0, "Start the local test service");
    struct Network { ~Network() { WSACleanup(); } } network;
    const auto respond = [](SOCKET socket) {
        tests::write_all(socket, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n"
            R"(data: {"choices":[{"delta":{"content":"{\"0\":\"Test\"}"}}]})" "\n\ndata: [DONE]\n\n");
    };
    using tests::LoopbackHttp;
    LoopbackHttp server(std::vector<LoopbackHttp::Exchange>(3,
        LoopbackHttp::Exchange{respond, {}, std::chrono::seconds(8)}));
    Preferences prefs;
    prefs.auto_snap_mode = AutoSnapMode::Off;
    prefs.language = Language::English;
    prefs.screenshot_translation_review = false;
    prefs.translation_profiles.entries = {
        {L"Test", {true, server.origin() + L"/v1", L"fixture", TranslationProtocol::ChatCompletions, {1, 0, 0, {}}}}};
    bind_canvas_key(prefs.canvas_keys, CanvasAction::Copy, 'R');
    bind_canvas_key(prefs.canvas_keys, CanvasAction::Pin, 'A');
    bind_canvas_key(prefs.canvas_keys, CanvasAction::Save, 'D');
    struct Shortcut { UINT original, current; Output expected; };
    for (const auto command : {Shortcut{'C', 'R', Output::Copy}, {'P', 'A', Output::Pin}, {'S', 'D', Output::Save}}) {
        DwmFlush();
        Overlay overlay(host, frame, {}, prefs, false);
        check(overlay.open_capture() == Overlay::CaptureResult::Ready, "Freeze the text chart");
        const CanvasInput input{overlay.window()};
        input.drag({57, 41}, {782, 490});
        input.key('Y');
        check(await_description(input.window, L"Hold to compare", 8000), "Complete an in-place translation");
        input.key(command.original);
        check(!overlay.take_result(), "An old binding must not export a translated screenshot");
        input.key(command.current);
        auto result = overlay.take_result();
        check(result && result->action == command.expected && !result->image.empty(),
              "Translated images follow the same copy, pin and save keys as regular screenshots");
    }
}

// Only the disposable input desktop exercises the physical cursor and
// compositor. The ordinary fixture still checks state and output pixels.
void inspect_guide_pixels(const CanvasInput& input, Rect frame, bool views) {
    check(GetForegroundWindow() == input.window, "The test canvas has the foreground");
    check(SetWindowDisplayAffinity(input.window, WDA_NONE) != FALSE, "Inspect this synthetic overlay");
    const auto rendered = [&] {
        UpdateWindow(input.window);
        DwmFlush();
        auto view = capture_screen(frame);
        check(view.width() == frame.width() && view.height() == frame.height(), "Read the test chart");
        return view;
    };
    const auto view = [&](const wchar_t* name) {
        if (!views) return;
        const auto window = input.window;
        DWORD pid{};
        GetWindowThreadProcessId(window, &pid);
        const auto image = rendered();
        check(pid == GetCurrentProcessId() && GetForegroundWindow() == window && desktop_test::hosted_view_desktop(),
              "Only retain our own foreground test window");
        check(save_image(image, ImageFormat::PNG, std::wstring(L"window-views\\en-light-") + name + L".png"),
              "Save a synthetic guide test view");
    };
    const auto verify = [&](Point p) {
        const auto image = rendered();
        const auto line = image.row(p.y)[4];
        const int right = image.width() - 5, bottom = image.height() - 5;
        check(line == image.row(p.y)[right] && line == image.row(4)[p.x] && line == image.row(bottom)[p.x] &&
              line != image.row(p.y - 1)[4] && line != image.row(p.y + 1)[4] &&
              line != image.row(4)[p.x - 1] && line != image.row(4)[p.x + 1],
              "A single physical pixel reaches each edge of the current screen");
        return line;
    };
    check(SetCursorPos(frame.left + 294, frame.top + 240) != FALSE, "Position the guest cursor over the chart");
    input.mouse(WM_MOUSEMOVE, {294, 240});
    const auto ink = verify({294, 240});
    input.key(VK_RIGHT);
    input.key(VK_DOWN, false, true);
    check(client_cursor(input.window) == Point{295, 245} && verify({295, 245}) == ink,
          "Arrows advance by one pixel and Shift+arrow by five pixels");
    view(L"guides");
    input.mouse(WM_LBUTTONDOWN, {60, 35});
    input.mouse(WM_MOUSEMOVE, {640, 375});
    check(verify({640, 375}) == ink, "The guides follow a new selection while dragging");
    view(L"drag");
    input.mouse(WM_LBUTTONUP, {640, 375});
    const auto end = rendered();
    check(end.row(245)[4] != ink && end.row(4)[295] != ink, "Clear both old guide bands");
    input.drag({60, 35}, {40, 15});
    input.drag({333, 211}, {383, 251});
    input.mouse(WM_MOUSEMOVE, {295, 245});
    view(L"toolbar");
}

void test_crosshair(HWND host, Rect frame, const Image& panel, bool views) {
    Preferences prefs;
    prefs.language = Language::English;
    prefs.auto_snap_mode = AutoSnapMode::Off;
    prefs.hints = false;
    const auto original = prefs.inspection_color_format;
    struct Shortcut { UINT key; Output output; };
    for (const auto test : {Shortcut{'C', Output::Copy}, {'P', Output::Pin}, {'S', Output::Save}, {'T', Output::Ocr}}) {
        const bool first = test.output == Output::Copy;
        if (!first) bind_canvas_key(prefs.canvas_keys, CanvasAction::Caliper, 'K');
        const auto key = first ? 'Z' : 'K';
        DwmFlush();
        Overlay overlay(host, frame, {}, prefs, false);
        check(overlay.open_capture() == Overlay::CaptureResult::Ready, "Freeze the crosshair chart");
        const CanvasInput input{overlay.window()};
        const auto describes = [&](const wchar_t* text) { return accessible_text(input.window, true).find(text) != std::wstring::npos; };
        input.mouse(WM_MOUSEMOVE, {310, 122});
        check(!describes(L"Crosshair on"), "A new selection starts without alignment guides");
        input.key(VK_SHIFT);
        input.key(key, false, true);
        SendMessageW(input.window, WM_KEYUP, VK_SHIFT, 1);
        check(describes(L"Crosshair on") && describes(first ? L"Shift+Z" : L"Shift+K") && !describes(L"caliper on"),
              "The current Shift+caliper key enables only the full crosshair");
        input.key(key, false, true, true);
        input.key('Z', true, true);
        check(describes(L"Crosshair on") && prefs.inspection_color_format == original,
              "Auto-repeat, Ctrl+Shift+Z and the Shift release leave guides and color format intact");
        input.key(key);
        check(!describes(L"Crosshair on") && describes(L"caliper on"), "Switch back to measuring edges");
        input.key(key, false, true);
        check(describes(L"Crosshair on") && !describes(L"caliper on"), "Switch from measuring to alignment");
        input.key(key, false, true);
        check(!describes(L"Crosshair on") && !describes(L"caliper on"), "Toggle alignment off");
        input.key(key, false, true);
        if (first && desktop_test::hosted()) inspect_guide_pixels(input, frame, views);
        else {
            input.drag({60, 35}, {640, 375});
            input.drag({60, 35}, {40, 15});
            input.drag({333, 211}, {383, 251});
        }
        input.mouse(WM_MOUSEMOVE, {320, 170});
        check(describes(L"Crosshair on"), "Alignment stays enabled after dragging a selection");
        input.key(test.key);
        const auto result = overlay.take_result();
        const auto clean = panel.crop({90, 55, 690, 415});
        check(result && result->action == test.output && result->image.bounds() == clean.bounds() &&
              std::ranges::equal(result->image.pixels(), clean.pixels()),
              "Copy, pin, save and OCR use only the original physical pixels");
    }
}

// These captures contain only the private overlay, the fixed chart and its own
// popup. Do not collect a desktop or any fixture outside the hosted runner.
bool save_toolbar_view(HWND window, Rect frame, const wchar_t* name, HWND popup = nullptr) {
    const auto owns_view = [&] {
        DWORD process{};
        GetWindowThreadProcessId(window, &process);
        RECT client{};
        if (!desktop_test::hosted_view_desktop() || process != GetCurrentProcessId() ||
            GetForegroundWindow() != window || !GetClientRect(window, &client)) return false;
        MapWindowPoints(window, nullptr, reinterpret_cast<POINT*>(&client), 2);
        if (rect(client) != frame) return false;
        if (popup) {
            RECT bounds{};
            GetWindowThreadProcessId(popup, &process);
            if (process != GetCurrentProcessId() || !IsWindowVisible(popup) || !GetWindowRect(popup, &bounds) ||
                intersect(frame, rect(bounds)) != rect(bounds)) return false;
        }
        for (int y : {frame.top + 4, (frame.top + frame.bottom) / 2, frame.bottom - 5})
            for (int x : {frame.left + 4, (frame.left + frame.right) / 2, frame.right - 5}) {
                const auto top = WindowFromPoint({x, y});
                if (top != window && (!popup || top != popup)) return false;
            }
        return true;
    };
    DwmFlush();
    if (!owns_view()) return false;
    const auto pixels = capture_screen(frame);
    return owns_view() && !pixels.empty() &&
           save_image(pixels, ImageFormat::PNG, std::wstring(L"window-views\\") + name + L".png");
}

void test_style_controls(HWND host, Rect frame, const Image& panel) {
    Preferences prefs;
    prefs.language = Language::English;
    prefs.auto_snap_mode = AutoSnapMode::Off;
    prefs.hints = false;
    DwmFlush();
    Overlay overlay(host, frame, {}, prefs, false);
    check(overlay.open_capture() == Overlay::CaptureResult::Ready, "Open the stroke and color fixture");
    const CanvasInput input{overlay.window()};
    constexpr Rect selection{104, 42, 752, 176};
    input.drag({selection.left, selection.top}, {selection.right, selection.bottom});
    input.key('R');
    const int dpi = static_cast<int>(GetDpiForWindow(input.window));
    const auto layout = layout_toolbar(selection, panel.bounds(), dpi, Tool::Rectangle, false);
    const auto choose = [&](Item item) {
        const auto box = layout.frame(item);
        check(!box.empty(), "Expose each referenced subbar control");
        input.click(handle_point(box, Handle::None));
    };
    if (!layout.frame(Item::StrokeSmall).empty()) {
        for (auto item : {Item::StrokeLarge, Item::StrokeSmall, Item::StrokeMedium}) {
            choose(item);
            check(prefs.annotations.stroke.thickness == stroke_preset(item), "Set the exact preset width");
        }
    }
    const auto slider = layout.frame(Item::Thickness);
    check(!slider.empty(), "Offer the size slider at the current capture DPI");
    const int middle = (slider.top + slider.bottom) / 2;
    input.drag({slider.left + 2, middle}, {slider.right + 45, middle + 23});
    check(prefs.annotations.stroke.thickness == max_annotation_step(Tool::Rectangle),
          "Follow a drag beyond the subbar without drawing on the page");
    POINT wheel{slider.left + 10, middle};
    check(ClientToScreen(input.window, &wheel), "Map the wheel event into screen pixels");
    for (int i = 0; i < 2; ++i) {
        SendMessageW(input.window, WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA / 2), MAKELPARAM(wheel.x, wheel.y));
        check(prefs.annotations.stroke.thickness == max_annotation_step(Tool::Rectangle) - i,
              "Combine two precision wheel events into one step");
    }
    const auto focused = [&] { return accessible_text(input.window, false).find(L"Size ·") != std::wstring::npos; };
    for (int i = 0; i < 72 && !focused(); ++i) input.key(VK_TAB);
    check(focused(), "Reach the size slider through the keyboard");
    input.key(VK_HOME);
    input.key(VK_UP, false, true);
    input.key(VK_RIGHT);
    check(prefs.annotations.stroke.thickness == 5 && accessible_text(input.window, false).starts_with(L"5 ·"),
          "Adjust the size and announce its new value");
    const auto old = prefs.annotations.stroke.selected_color;
    choose(Item::Eyedropper);
    check(accessible_text(input.window, true).find(L"Eyedropper on") != std::wstring::npos, "Announce the active picker");
    input.key(VK_ESCAPE);
    check(prefs.annotations.stroke.selected_color == old &&
          accessible_text(input.window, true).find(L"Eyedropper on") == std::wstring::npos,
          "Escape cancels color picking while preserving the tool");
    choose(Item::Eyedropper);
    constexpr Point sample{121, 134};
    input.click(sample);
    const auto expected = panel.row(sample.y)[sample.x];
    check(prefs.annotations.stroke.selected_color == expected, "Pick a pixel from the frozen image");
    input.drag({215, 80}, {402, 135});
    input.key('C');
    auto result = overlay.take_result();
    check(result && result->action == Output::Copy && result->image.width() == selection.width() &&
          result->image.height() == selection.height(), "Keep the selection intact through subbar input");
    check(result->image.row(80 - selection.top)[241 - selection.left] == expected,
          "Draw the rectangle in the picked color");
    std::puts("Stroke controls, keyboard, precision wheel and eyedropper passed.");
}

void test_save_menu(HWND host, Rect frame, const Image& panel, bool views) {
    if (!desktop_test::hosted()) return;
    constexpr Rect selection{104, 42, 752, 176};
    const auto original = panel.crop(selection);
    for (bool chinese : {false, true}) {
        Preferences prefs;
        prefs.language = chinese ? Language::Chinese : Language::English;
        prefs.appearance = chinese ? Appearance::Dark : Appearance::Light;
        prefs.auto_snap_mode = AutoSnapMode::Off;
        prefs.hints = false;
        prefs.folder = LR"(C:\WSnip-Fixture)";
        DwmFlush();
        Overlay overlay(host, frame, {}, prefs, false);
        check(overlay.open_capture() == Overlay::CaptureResult::Ready, "Open the save menu chart");
        const CanvasInput input{overlay.window()};
        if (views) check(SetWindowDisplayAffinity(input.window, WDA_NONE), "Inspect the synthetic save toolbar");
        input.drag({selection.left, selection.top}, {selection.right, selection.bottom});
        const auto dpi = static_cast<int>(GetDpiForWindow(input.window));
        const auto layout = layout_toolbar(selection, panel.bounds(), dpi, Tool::Select, false);
        const auto button = handle_point(layout.frame(Item::SaveMenu), Handle::None);
        const auto choose = [&](bool cancel, const auto& open) {
            const auto thread = GetCurrentThreadId();
            check(SetCursorPos(frame.left + 10, frame.top + 10), "Park the pointer outside the save menu");
            auto driver = std::async(std::launch::async, [=] {
                const auto until = GetTickCount64() + 3500;
                do {
                    Sleep(20);
                    for (HWND popup{}; (popup = FindWindowExW(nullptr, popup, L"#32768", nullptr));) {
                        if (!IsWindowVisible(popup) || GetWindowThreadProcessId(popup, nullptr) != thread) continue;
                        MENUBARINFO info{};
                        info.cbSize = sizeof(info);
                        if (!GetMenuBarInfo(popup, OBJID_CLIENT, 0, &info) || !info.hMenu) continue;
                        const auto count = GetMenuItemCount(info.hMenu);
                        if (count < 3 || GetMenuItemID(info.hMenu, 0) != 1 ||
                            GetMenuItemID(info.hMenu, count - 1) != 100) continue;
                        RECT bounds{};
                        if (!GetWindowRect(popup, &bounds) || IsRectEmpty(&bounds)) continue;
                        const auto toolbar = layout.main.offset(frame.left, frame.top);
                        const bool unobscured = intersect(toolbar, rect(bounds)).empty();
                        if (!unobscured)
                            std::fprintf(stderr, "Save popup overlaps the capture toolbar at %d DPI\n", dpi);
                        bool captured = true;
                        if (cancel && views) {
                            Sleep(300); // Let the system menu animation finish.
                            captured = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
                            if (captured) {
                                struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
                                captured = save_toolbar_view(input.window, frame, chinese ? L"zh-dark-save" : L"en-light-save", popup);
                            }
                        }
                        if (GetForegroundWindow() != input.window || !IsWindowVisible(popup)) continue;
                        const bool sent = cancel ? desktop_test::menu_key(input.window, popup, VK_ESCAPE)
                            : desktop_test::choose_menu_edge(input.window, popup, chinese, chinese ? 100 : 1);
                        if (!sent) PostMessageW(input.window, WM_CANCELMODE, 0, 0);
                        return sent && captured && unobscured;
                    }
                } while (GetTickCount64() < until);
                PostMessageW(input.window, WM_CANCELMODE, 0, 0);
                return false;
            });
            open();
            check(driver.get(), "Inspect the live menu on the test desktop and select by keyboard");
        };
        choose(true, [&] { input.click(button); });
        check(IsWindowVisible(input.window) && !overlay.take_result(), "Escape closes the folder menu without exporting");
        if (views) {
            const auto picture = [&](const wchar_t* suffix) {
                const std::wstring name = std::wstring(chinese ? L"zh-dark-" : L"en-light-") + suffix;
                UpdateWindow(input.window);
                check(save_toolbar_view(input.window, frame, name.c_str()), "Inspect the localized subbar");
            };
            input.click(handle_point(layout.frame(Item::ShapeGroup), Handle::None));
            input.drag({152, 67}, {340, 142});
            picture(L"rectangle");
            const auto shape = layout_toolbar(selection, panel.bounds(), dpi, Tool::Rectangle, false, ToolbarUse::Capture, true);
            input.click(handle_point(shape.frame(Item::Eyedropper), Handle::None));
            input.mouse(WM_MOUSEMOVE, {371, 103});
            picture(L"picker");
            input.key(VK_ESCAPE);
            input.click(handle_point(layout.frame(Item::MaskGroup), Handle::None));
            picture(L"mosaic");
            input.click(handle_point(layout.frame(Item::Text), Handle::None));
            picture(L"text-style");
            input.click(handle_point(layout.frame(Item::Eraser), Handle::None));
            picture(L"eraser");
            input.key('Z', true);
            input.key('0');
        }
        const auto label = item_label(Item::SaveMenu, chinese, false, nullptr, false);
        for (int i = 0; i < 64 && accessible_text(input.window, false) != label; ++i) input.key(VK_TAB);
        check(accessible_text(input.window, false) == label, "Reach the localized folder menu with Tab");
        choose(false, [&] { input.key(chinese ? VK_RETURN : VK_DOWN); });
        const auto result = overlay.take_result();
        check(result.has_value(), "A highlighted save choice must produce a result");
        check(result->action == (chinese ? Output::SaveAs : Output::Save), "Return the highlighted save action");
        check(chinese ? result->save_folder.empty() : result->save_folder == prefs.folder,
              "Only a quick folder choice returns an explicit destination");
        check(result->image.bounds() == original.bounds(), "Preserve the crop dimensions through the save popup");
        check(std::ranges::equal(result->image.pixels(), original.pixels()), "Keep the save popup out of exported pixels");
    }
    std::puts("Bilingual save menu passed Escape, Tab, default folder and Save as checks.");
}

void alignment_fixture(HWND host, bool views) {
    Image alignment(850, 570, 0xffedf1fb);
    // Align columns and rows across large gaps. The thin guides must
    // continue through every color edge, unlike measured pixel spans.
    for (int y : {72, 245, 418}) for (int x : {60, 295, 530}) {
        for (int dy = 0; dy < 106; ++dy) {
            auto row = alignment.row(y + dy) + x;
            std::fill_n(row, 198, 0xffffffffu);
            if (dy < 4) std::fill_n(row, 198, 0xff516b96u);
            if (dy >= 22 && dy < 36) std::fill_n(row + 16, 58 + x % 63, 0xff253e63u);
            if (dy >= 58 && dy < 69) std::fill_n(row + 16, 162, 0xffdee6f2u);
            if (dy >= 58 && dy < 69) std::fill_n(row + 16, 56 + (x + y) % 98, 0xff26a48eu);
            if (dy >= 79 && dy < 85) std::fill_n(row + 16, 122, 0xffcdd8e9u);
        }
    }
    with_test_image(alignment, [&](Rect frame) {
        test_crosshair(host, frame, alignment, views);
        test_style_controls(host, frame, alignment);
        test_save_menu(host, frame, alignment, views);
    });
}

void capture_tools(HWND host) {
    alignment_fixture(host, false);
    // Show just the QR tile from the test chart. The overlay reads actual
    // desktop pixels, and the result is intercepted before any clipboard I/O.
    const auto chart = load_image(L"barcodes.png");
    check(chart.width() >= 333 && chart.height() >= 300, "Load the barcode chart");
    Image panel(850, 570, 0xffedf1fb);
    for (int y = 0; y < 300; ++y) std::copy_n(chart.row(y), 333, panel.row(y + 96) + 230);
    with_test_image(panel, [&](Rect frame) { test_masks(host, frame); });

    Image paper(850, 570, 0xffffffff);
    Graphics graphics;
    check(graphics.open(), "Create a text chart");
    Document page;
    Mark label;
    label.tool = Tool::Text;
    label.text = L"DESKTOP TOOLS";
    label.from = label.to = {120, 116};
    label.color = 0xff141414;
    label.size = 36;
    page.push(std::move(label));
    const auto text = render_export(graphics, paper, paper.bounds(), page);
    check(!text.empty(), "Render the text chart");
    with_test_image(text, [&](Rect frame) { test_translated_keys(host, frame); });
}

} // namespace

int main(int argc, char** argv) try {
    const bool capture = argc == 2 && std::string_view(argv[1]) == "--capture";
    if (capture && !GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0)) return 77;
    check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)), "Initialize COM");
    struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
    TestRegistry registry;
    registry.open();
    const auto host = CreateWindowExW(0, L"STATIC", L"WSnip annotation fixture", WS_POPUP, 0, 0, 1, 1,
                                       nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(host != nullptr, "Create a hidden parent for the editor");
    struct Window { HWND host; ~Window() { DestroyWindow(host); } } cleanup{host};
    if (argc == 2 && std::string_view(argv[1]) == "--hosted-guides") {
        check(desktop_test::hosted_view_desktop(), "Require an isolated hosted input desktop for visual fixtures");
        alignment_fixture(host, true);
        return 0;
    }
    if (capture) {
        capture_tools(host);
        std::cout << "Crosshair, default tools, code actions, undo, OCR source and in-place keys passed\n";
        return 0;
    }
    const auto dpi = static_cast<int>(GetDpiForWindow(host));
    SetWindowPos(host, nullptr, 0, 0, 760 + dip(20, dpi) + dip(47, dpi), 400 + dip(20, dpi) + dip(103, dpi),
                 SWP_NOACTIVATE | SWP_NOZORDER);
    exercise(host);
    std::cout << "Inline annotation editor messages and persistence passed\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
