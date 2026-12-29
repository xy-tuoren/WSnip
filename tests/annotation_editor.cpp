#include "loopback_http.hpp"
#include "win/overlay.hpp"
#include "win/image_io.hpp"

#include <dwmapi.h>
#include <oleacc.h>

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
    void key(UINT code, bool control = false, bool shift = false) const {
        std::array<BYTE, 256> previous{}, current{};
        check(GetKeyboardState(previous.data()), "Read fixture keyboard state");
        current[VK_CONTROL] = control ? 0x80 : 0;
        current[VK_SHIFT] = shift ? 0x80 : 0;
        check(SetKeyboardState(current.data()), "Set fixture keyboard state");
        SendMessageW(window, WM_KEYDOWN, code, 1);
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

void capture_tools(HWND host) {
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
    if (capture) {
        capture_tools(host);
        std::cout << "Default tools, code actions, undo, OCR source and in-place keys passed\n";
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
