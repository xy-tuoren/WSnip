#include "win/collage_studio.hpp"
#include "win/screen.hpp"
#include "win/shelf.hpp"

#include <dwmapi.h>
#include <oleacc.h>
#include <cstdio>
#include <future>
#include <stdexcept>

using namespace wsnip;
using namespace wsnip::win;

namespace {
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }

std::wstring title(HWND window) {
    wchar_t text[300]{};
    GetWindowTextW(window, text, static_cast<int>(std::size(text)));
    return text;
}

std::wstring accessible_name(HWND window) {
    ComPtr<IAccessible> object;
    check(SUCCEEDED(AccessibleObjectFromWindow(window, static_cast<DWORD>(OBJID_CLIENT), IID_PPV_ARGS(&object))), "Read control accessibility");
    VARIANT self{};
    self.vt = VT_I4;
    self.lVal = CHILDID_SELF;
    BSTR name{};
    object->get_accName(self, &name);
    std::wstring result = name ? name : L"";
    SysFreeString(name);
    return result;
}

Image marked(int w, int h, uint32_t salt) {
    Image result(w, h);
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        const uint32_t v = ((static_cast<uint32_t>(x) + 709 * y) * 2654435761u) ^ salt;
        result.row(y)[x] = 0xff000000u | (v & 0xffffff);
    }
    return result;
}

struct TemporaryFolder {
    std::filesystem::path path;
    TemporaryFolder() {
        path = std::filesystem::temp_directory_path() / (L"WSnip-viewer-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
        check(std::filesystem::create_directory(path), "Create isolated image folder");
    }
    ~TemporaryFolder() { std::error_code ec; std::filesystem::remove_all(path, ec); }
};

struct Fixture {
    std::unique_ptr<CollageStudio> studio;
    Image pinned;
    HWND owner() const { return studio->window(); }
    HWND control(int id) const { return GetDlgItem(owner(), id); }
    HWND viewer() const {
        HWND found{};
        while ((found = FindWindowExW(nullptr, found, L"WSnip.CollageViewer", nullptr))) {
            if (GetWindow(found, GW_OWNER) == owner()) return found;
        }
        return nullptr;
    }
    HWND status() const { return FindWindowExW(viewer(), nullptr, L"Static", nullptr); }
    HWND editor() const { return FindWindowExW(owner(), nullptr, L"WSnip.Selection", nullptr); }
    void pump() const {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (studio->route(msg)) continue;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    void until(auto condition, const char* failure) const {
        const auto end = GetTickCount64() + 5000;
        do {
            pump();
            if (condition()) return;
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 8, QS_ALLINPUT);
        } while (GetTickCount64() < end);
        check(false, failure);
    }
    void press(HWND window, UINT key) const {
        PostMessageW(window, WM_KEYDOWN, key, 1);
        PostMessageW(window, WM_KEYUP, key, (1LL << 30) | (1LL << 31) | 1);
        pump();
    }
    void button(int id) const {
        until([&]{ return IsWindowEnabled(control(id)) && IsWindowVisible(control(id)); }, "Studio control becomes available");
        SendMessageW(control(id), BM_CLICK, 0, 0);
    }
    void combo(int id, int index) const {
        HWND box{};
        for (auto child = GetWindow(owner(), GW_CHILD); child && !box; child = GetWindow(child, GW_HWNDNEXT)) box = GetDlgItem(child, id);
        check(box != nullptr, "Find inspector setting");
        SendMessageW(box, CB_SETCURSEL, index, 0);
        SendMessageW(GetParent(box), WM_COMMAND, MAKEWPARAM(id, CBN_SELCHANGE), reinterpret_cast<LPARAM>(box));
    }
    void wait_image(Point size) const {
        const auto text = std::to_wstring(size.x) + L" × " + std::to_wstring(size.y) + L" px";
        until([&]{ return viewer() && title(status()).starts_with(text); }, "Viewer loaded expected image dimensions");
    }
    void dismiss(HWND trigger) const {
        press(viewer(), VK_ESCAPE);
        until([&]{ return !viewer() && IsWindowEnabled(owner()) && GetFocus() == trigger; }, "Escape restores the launching control");
    }
    void drag(HWND window, Point from, Point to) const {
        SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(from.x, from.y));
        SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(to.x, to.y));
        SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(to.x, to.y));
    }
    // Compare the entire image through the real 1:1 display, panning in screen-sized steps.
    void compare(const Image& expected) const {
        const Point size{expected.width(), expected.height()};
        wait_image(size);
        const auto window = viewer();
        RECT client{}, label{};
        GetClientRect(window, &client);
        GetWindowRect(status(), &label);
        POINT origin{};
        ClientToScreen(window, &origin);
        const Rect stage{0, 0, static_cast<int>(client.right), static_cast<int>(label.top - origin.y)};
        check(!stage.empty(), "Visible image area");
        InspectionViewport ref;
        ref.resize(stage); ref.load(size);
        press(window, '0');
        const auto anchor = ref.center();
        SendMessageW(window, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), MAKELPARAM(origin.x + anchor.x, origin.y + anchor.y));
        ref.zoom(ref.scale() * 1.25, anchor);
        check(title(status()).ends_with(std::to_wstring(std::lround(ref.scale() * 100)) + L"%"), "Wheel zoom uses the pointed pixel");
        press(window, '1'); ref.zoom(1, anchor);
        check(title(status()).ends_with(L"100%"), "Physical 1:1 zoom");
        const auto pan = [&](int dx, int dy) {
            const auto from = handle_point(intersect(stage, ref.frame()), Handle::None);
            drag(window, from, {from.x + dx, from.y + dy});
            ref.pan({dx, dy});
        };
        const auto snap = [&](Rect source) {
            const auto dest = ref.screen_rect(source).offset(origin.x, origin.y);
            until([&] {
                RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
                DwmFlush();
                ScreenGrabber grabber(dest);
                if (!grabber.sample()) return false;
                const auto actual = grabber.image();
                if (actual.width() != source.width() || actual.height() != source.height()) return false;
                for (int y = 0; y < actual.height(); ++y)
                    if (!std::equal(actual.row(y), actual.row(y) + actual.width(), expected.row(source.top + y) + source.left)) return false;
                return true;
            }, "Visible pixels match the export at every position");
        };
        pan(size.x, size.y);
        check(ref.visible_source().left == 0 && ref.visible_source().top == 0, "Pan to first source pixel");
        for (;;) {
            for (;;) {
                const auto source = ref.visible_source();
                snap(source);
                if (source.right == size.x) break;
                pan(-stage.width(), 0);
            }
            if (ref.visible_source().bottom == size.y) break;
            pan(size.x, -stage.height());
        }
    }
    Image export_image(const std::filesystem::path& file) {
        pinned = {};
        button(321);
        until([&]{ return !pinned.empty(); }, "Pin exports full-resolution pixels");
        check(save_image(pinned, ImageFormat::PNG, file), "Save lossless export reference");
        pinned = {};
        return load_image(file);
    }
};

void through_shelf(Preferences& prefs, const std::filesystem::path& folder, std::span<const std::filesystem::path> files, auto run) {
    CaptureHistory history(folder / L"history");
    ShelfItems shelf_items(shelf_items_path(history.directory()));
    check(shelf_items.add_files(files), "Stage source files");
    std::vector<std::wstring> order;
    const auto host = CreateWindowW(L"STATIC", L"WSnip test host", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(host != nullptr, "Create test host");
    struct Destroy { HWND w; ~Destroy(){ DestroyWindow(w); } } destroy{host};
    CaptureClipboard clipboard;
    Fixture f;
    Shelf shelf(host, history, clipboard, prefs, {}, [&](std::vector<CollageSource> sources) {
        for (const auto& source : sources) order.push_back(source.file.filename().wstring());
        f.studio = std::make_unique<CollageStudio>(host, prefs, clipboard, std::move(sources),
            [&](Image value) { f.pinned = std::move(value); return true; });
        return f.studio->open();
    }, {});
    check(shelf.open(true, false), "Open capture shelf");
    const auto items = FindWindowExW(shelf.window(), nullptr, WC_LISTVIEWW, nullptr);
    check(ListView_GetItemCount(items) == static_cast<int>(files.size()), "Shelf contains the fixture files only");
    ListView_SetItemState(items, -1, 0, LVIS_SELECTED);
    for (int row = static_cast<int>(files.size()) - 1; row >= 0; --row) ListView_SetItemState(items, row, LVIS_SELECTED, LVIS_SELECTED);
    const auto collage = GetDlgItem(shelf.window(), 203);
    check(IsWindowEnabled(collage), "Shelf enables collage creation");
    SendMessageW(collage, BM_CLICK, 0, 0);
    check(f.studio && order.size() == files.size(), "Launch studio through the shelf");
    const auto canvas = f.control(326);
    f.until([&]{ return IsWindowEnabled(canvas); }, "Result canvas can open a full-size preview");
    // Read back actual desktop pixels and direct input only to this foreground fixture.
    SetWindowPos(f.owner(), HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    SetForegroundWindow(f.owner());
    DwmFlush();
    run(f, order);
}

void verify(bool chinese) {
    TemporaryFolder temp;
    const std::array files{temp.path / L"a.png", temp.path / L"b.png"};
    const std::array images{marked(1627, 241, 123), marked(1397, 271, 321)};
    for (size_t i = 0; i < files.size(); ++i) check(save_image(images[i], ImageFormat::PNG, files[i]), "Write marked source");
    Preferences prefs;
    prefs.language = chinese ? Language::Chinese : Language::English;
    through_shelf(prefs, temp.path, files, [&](Fixture& f, const std::vector<std::wstring>& order) {
        const auto canvas = f.control(326), list = f.control(300);
        check(accessible_name(canvas) == prefs.label(L"查看全尺寸拼图", L"View full-size collage"), "Canvas accessibility name");
        const auto source_at = [&](size_t i) -> const Image& { return images[order[i] == L"a.png" ? 0 : 1]; };
        ListView_SetItemState(list, 1, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        SetFocus(list);
        f.press(list, VK_SPACE);
        f.until([&]{ return f.viewer() && title(f.viewer()).find(L"(2/2)") != std::wstring::npos; }, "Start at selected source");
        check(accessible_name(GetDlgItem(f.viewer(), 4)) == prefs.label(L"原始像素 (1:1)", L"Actual pixels (1:1)"), "Native zoom accessibility name");
        f.press(f.viewer(), VK_LEFT); f.press(f.viewer(), VK_RIGHT); f.press(f.viewer(), VK_LEFT);
        f.compare(source_at(0));
        f.press(f.viewer(), VK_RIGHT); f.compare(source_at(1)); f.dismiss(list);
        f.combo(316, 1); // Step-number badges are part of the full-resolution output.
        for (int scale : {1, 3}) {
            f.combo(319, scale);
            const auto reference = f.export_image(temp.path / L"output.png");
            if (scale == 3) check(reference.width() > 1440, "Result exceeds the studio preview limit");
            f.button(326); f.compare(reference); f.dismiss(canvas);
        }
        // Draw in the native result editor and verify the committed pixels at a second export scale.
        const auto before = f.export_image(temp.path / L"before.png");
        f.button(323); f.until([&]{ return f.editor() != nullptr; }, "Open annotation editor");
        const auto editor = f.editor();
        RECT bounds{}; GetClientRect(editor, &bounds);
        const int dpi = GetDpiForWindow(editor);
        const auto stage = aspect_fit_rect({dip(20, dpi), dip(20, dpi), static_cast<int>(bounds.right) - dip(47, dpi),
            static_cast<int>(bounds.bottom) - dip(103, dpi)}, {before.width(), before.height()});
        const auto a = handle_point(stage, Handle::None);
        const Point b{a.x + 48, a.y + 12};
        SendMessageW(editor, WM_KEYDOWN, '4', 1);
        const auto position = [&](Point p) {
            POINT point{p.x, p.y};
            check(ClientToScreen(editor, &point) && SetCursorPos(point.x, point.y), "Position the editor pointer");
        };
        // In the second language queue the press behind the actual motion.
        // The editor must use the press location even when the cursor has moved.
        position(chinese ? b : a);
        SendMessageW(editor, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(a.x,a.y));
        position(b); SendMessageW(editor, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(b.x,b.y));
        SendMessageW(editor, WM_LBUTTONUP, 0, MAKELPARAM(b.x,b.y)); SendMessageW(editor, WM_KEYDOWN, VK_RETURN, 1);
        f.until([&]{ return !f.editor() && IsWindowEnabled(f.control(321)); }, "Apply native annotation");
        const auto edited = f.export_image(temp.path / L"edited.png");
        check(edited.bounds() == before.bounds() && !std::ranges::equal(edited.pixels(), before.pixels()), "Edit changed exported pixels");
        f.combo(319, 1);
        const auto scaled = f.export_image(temp.path / L"scaled.png");
        SetFocus(canvas); f.press(canvas, VK_RETURN); f.compare(scaled); f.dismiss(canvas);
        ListView_SetItemState(list, 1, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        f.button(324);
        f.until([&]{ return f.editor() != nullptr; }, "Open selected source editor");
        SendMessageW(f.editor(), WM_KEYDOWN, 'R', 1);
        f.until([&]{ return f.editor() && IsWindowVisible(f.editor()); }, "Rotate selected source in the editor");
        SendMessageW(f.editor(), WM_KEYDOWN, VK_RETURN, 1);
        f.until([&]{ return !f.editor() && IsWindowEnabled(f.control(321)); }, "Apply source rotation");
        SetFocus(list); f.press(list, VK_SPACE);
        f.compare(source_at(1).rotated_right()); f.dismiss(list);
        // An unfinished read may deliver a stale completion after the viewer or studio was closed.
        SetFocus(list); f.press(list, VK_SPACE); f.press(f.viewer(), VK_LEFT); f.dismiss(list);
        f.press(list, VK_SPACE); SendMessageW(f.owner(), WM_CLOSE, 0, 0);
        f.until([&]{ return f.studio->closing() && !IsWindowVisible(f.owner()) && !f.viewer(); }, "Studio shutdown closes its viewer");
        f.studio.reset();
    });
    std::printf("%s: shelf, source order and paging, 1:1 pixel comparisons, half/full exports, annotation, rotated source, focus and cancellation passed\n", chinese ? "zh" : "en");
}
Point icon_center(HWND list, int index) {
    RECT icon{};
    check(ListView_GetItemRect(list, index, &icon, LVIR_ICON), "Find the native thumbnail");
    return handle_point(rect(icon), Handle::None);
}

void pointer_at(HWND window, Point point) {
    POINT target{point.x, point.y};
    ClientToScreen(window, &target);
    check(SetCursorPos(target.x, target.y) != FALSE, "Position pointer");
}

void mouse_button(DWORD flags) {
    INPUT button{};
    button.type = INPUT_MOUSE;
    button.mi.dwFlags = flags;
    check(SendInput(1, &button, sizeof(button)) == 1, "Send pointer input");
}

void source_menu_choice(Fixture& f, std::wstring label, bool keyboard) {
    const DWORD thread = GetCurrentThreadId();
    const auto owner = f.owner(), list = f.control(300);
    auto driver = std::async(std::launch::async, [=] {
        const auto end = GetTickCount64() + 3000;
        do {
            HWND popup{};
            while ((popup = FindWindowExW(nullptr, popup, L"#32768", nullptr))) {
                if (!IsWindowVisible(popup) || GetWindowThreadProcessId(popup, nullptr) != thread) continue;
                MENUBARINFO bar{};
                bar.cbSize = sizeof(bar);
                if (!GetMenuBarInfo(popup, OBJID_CLIENT, 0, &bar) || !bar.hMenu) continue;
                for (int i = 0; i < GetMenuItemCount(bar.hMenu); ++i) {
                    wchar_t text[128]{};
                    GetMenuStringW(bar.hMenu, i, text, static_cast<int>(std::size(text)), MF_BYPOSITION);
                    RECT r{};
                    if (text != label || !GetMenuItemRect(popup, bar.hMenu, i, &r)) continue;
                    SetCursorPos((r.left + r.right) / 2, (r.top + r.bottom) / 2);
                    mouse_button(MOUSEEVENTF_LEFTDOWN); mouse_button(MOUSEEVENTF_LEFTUP);
                    return true;
                }
            }
            Sleep(20);
        } while (GetTickCount64() < end);
        PostMessageW(owner, WM_CANCELMODE, 0, 0);
        return false;
    });
    if (keyboard) f.press(list, VK_APPS);
    else {
        pointer_at(list, icon_center(list, ListView_GetNextItem(list, -1, LVNI_SELECTED)));
        mouse_button(MOUSEEVENTF_RIGHTDOWN); mouse_button(MOUSEEVENTF_RIGHTUP);
    }
    f.until([&]{ return driver.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready; }, "Open the native source menu");
    check(driver.get(), "Select the localized command in the native source menu");
    f.until([&]{ return IsWindowEnabled(f.control(324)); }, "Complete the source command");
}

void verify_cards(bool chinese) {
    TemporaryFolder temp;
    std::vector<std::filesystem::path> files;
    std::vector<Image> images;
    for (int i = 0; i < 8; ++i) {
        files.push_back(temp.path / (std::to_wstring(i) + L".png"));
        images.push_back(marked(581 + i, 83, 5333u * (i + 1)));
        check(save_image(images.back(), ImageFormat::PNG, files.back()), "Write distinct full-resolution stripes");
    }
    Preferences prefs;
    prefs.language = chinese ? Language::Chinese : Language::English;
    through_shelf(prefs, temp.path, files, [&](Fixture& f, const std::vector<std::wstring>& names) {
        const auto list = f.control(300);
        std::vector<int> order;
        for (const auto& name : names) order.push_back(std::stoi(name));
        const auto select = [&](int index) {
            ListView_SetItemState(list, index, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_EnsureVisible(list, index, FALSE);
            SetFocus(list);
        };
        const auto check_order = [&](int selected) {
            check(ListView_GetItemCount(list) == static_cast<int>(order.size()), "Card count after gesture");
            for (int i = 0; i < static_cast<int>(order.size()); ++i) {
                wchar_t label[128]{};
                ListView_GetItemText(list, i, 0, label, static_cast<int>(std::size(label)));
                check(label == std::to_wstring(i + 1) + L". " + files[order[i]].filename().wstring(), "Renumber all cards in insertion order");
            }
            check(ListView_GetNextItem(list, -1, LVNI_SELECTED) == selected &&
                  ListView_GetNextItem(list, -1, LVNI_FOCUSED) == selected && GetFocus() == list && !f.viewer(), "Selected card keeps keyboard focus");
        };
        // No scaling or decoration. The pin must contain each original scan line in the new order.
        f.combo(308, 2);
        HWND inspector{};
        for (auto child = GetWindow(f.owner(), GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
            if (GetDlgItem(child, 312)) inspector = child;
        check(inspector != nullptr, "Find style inspector");
        for (int id : {312, 313, 314}) SetDlgItemInt(inspector, id, 0, FALSE);
        SendMessageW(GetDlgItem(inspector, 315), BM_CLICK, 0, 0);
        const auto check_export = [&](int edited = -1, const Image* pixels = nullptr) {
            const auto out = f.export_image(temp.path / L"result.png");
            int left = 0;
            for (int id : order) {
                const auto& src = id == edited ? *pixels : images[id];
                check(left + src.width() <= out.width() && src.height() <= out.height(), "Tile fits the exported image");
                for (int y = 0; y < src.height(); ++y)
                    check(std::equal(src.row(y), src.row(y) + src.width(), out.row(y) + left), "Export preserves the entire source tile and its position");
                left += src.width();
            }
            check(left == out.width(), "No duplicate or missing export columns");
        };
        select(0);
        // Real pointer input hits the image between the native corner buttons.
        pointer_at(list, icon_center(list, 0));
        f.until([&]{ POINT p{}; GetCursorPos(&p); return WindowFromPoint(p) == list; }, "First thumbnail is under the physical pointer");
        mouse_button(MOUSEEVENTF_LEFTDOWN);
        try { f.until([&]{ return GetCapture() == list; }, "Card acquired the pointer"); }
        catch (...) { mouse_button(MOUSEEVENTF_LEFTUP); throw; }
        pointer_at(list, icon_center(list, 2)); mouse_button(MOUSEEVENTF_LEFTUP);
        f.until([&]{ return GetCapture() != list; }, "Dropped pointer");
        std::rotate(order.begin(), order.begin() + 1, order.begin() + 3);
        check_order(2); check_export();
        f.drag(list, icon_center(list, 2), icon_center(list, 0));
        std::rotate(order.begin(), order.begin() + 2, order.begin() + 3);
        check_order(0);
        for (int cancel = 0; cancel < 3; ++cancel) {
            const auto a = icon_center(list, 0), b = icon_center(list, 2);
            SendMessageW(list, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(a.x, a.y));
            SendMessageW(list, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(b.x, b.y));
            if (cancel == 0) f.press(list, VK_ESCAPE);
            if (cancel == 1) { SetCapture(f.owner()); ReleaseCapture(); }
            SendMessageW(list, WM_LBUTTONUP, 0, cancel == 2 ? MAKELPARAM(-24, -24) : MAKELPARAM(b.x, b.y));
            check_order(0);
        }
        // Hold at the right edge until the last offscreen source scrolls into reach.
        RECT client{}; GetClientRect(list, &client);
        const int last = static_cast<int>(order.size()) - 1;
        check(icon_center(list, last).x >= client.right, "Sources overflow horizontally");
        auto a = icon_center(list, 0);
        pointer_at(list, a);
        mouse_button(MOUSEEVENTF_LEFTDOWN);
        try {
            f.until([&]{ return GetCapture() == list; }, "Hold the first source");
            pointer_at(list, {static_cast<int>(client.right) - 2, a.y});
            f.until([&]{ return icon_center(list, last).x < client.right; }, "Stationary edge drag scrolls to last card");
        } catch (...) { mouse_button(MOUSEEVENTF_LEFTUP); throw; }
        pointer_at(list, icon_center(list, last)); mouse_button(MOUSEEVENTF_LEFTUP);
        f.until([&]{ return GetCapture() != list; }, "Release the last card");
        std::rotate(order.begin(), order.begin() + 1, order.end());
        check_order(last); check_export();
        f.button(304); std::swap(order[last], order[last - 1]);
        f.button(305); std::swap(order[last], order[last - 1]);
        select(last); check_order(last);
        // Inspect a click, both direct transforms, and the first version after several edits.
        const int id = order[last];
        pointer_at(list, icon_center(list, last)); mouse_button(MOUSEEVENTF_LEFTDOWN); mouse_button(MOUSEEVENTF_LEFTUP);
        f.until([&]{ return f.viewer() != nullptr; }, "Single click opens the source at full resolution");
        f.compare(images[id]); f.dismiss(list);
        source_menu_choice(f, prefs.label(L"顺时针旋转 90°", L"Rotate 90° clockwise"), false);
        auto transformed = images[id].rotated_right();
        check_export(id, &transformed);
        source_menu_choice(f, prefs.label(L"水平翻转", L"Flip horizontally"), true);
        transformed.flip_horizontal();
        check_export(id, &transformed);
        f.press(list, VK_SPACE); f.compare(transformed); f.dismiss(list);
        source_menu_choice(f, prefs.label(L"还原原图", L"Restore source"), true);
        check_export();
        // An unreadable file must not replace its source with an empty image or the preview proxy.
        const auto moved = temp.path / L"temporarily-moved.png";
        std::filesystem::rename(files[id], moved);
        source_menu_choice(f, prefs.label(L"顺时针旋转 90°", L"Rotate 90° clockwise"), true);
        check(FindWindowExW(f.owner(), nullptr, L"Static", prefs.label(L"无法变换素材，请检查图片文件和大小", L"Couldn't transform the source. Check the file and its size.")) != nullptr,
              "File read error leaves a recoverable message");
        std::filesystem::rename(moved, files[id]);
        check_export();
        const auto hover_button = [&](int row, const wchar_t* name) {
            ListView_EnsureVisible(list, row, FALSE);
            auto point = icon_center(list, row);
            pointer_at(list, point);
            SendMessageW(list, WM_MOUSEMOVE, 0, MAKELPARAM(point.x, point.y));
            const auto button = FindWindowExW(list, nullptr, L"Button", name);
            check(button && IsWindowVisible(button) && accessible_name(button) == name, "Read named native card button");
            RECT bounds{}; GetWindowRect(button, &bounds);
            SetCursorPos((bounds.left + bounds.right) / 2, (bounds.top + bounds.bottom) / 2);
            mouse_button(MOUSEEVENTF_LEFTDOWN); mouse_button(MOUSEEVENTF_LEFTUP);
        };
        hover_button(1, prefs.label(L"编辑", L"Edit"));
        f.until([&]{ return f.editor() != nullptr; }, "Card opens its own crop/annotation editor");
        SendMessageW(f.editor(), WM_KEYDOWN, VK_ESCAPE, 1);
        f.until([&]{ return !f.editor() && GetFocus() == list; }, "Cancel card edit restores the strip focus");
        check_order(1);
        f.press(list, VK_RETURN); f.until([&]{ return f.editor() != nullptr; }, "Enter opens the selected source editor");
        SendMessageW(f.editor(), WM_KEYDOWN, VK_ESCAPE, 1);
        f.until([&]{ return !f.editor() && GetFocus() == list; }, "Escape returns to the selected card");
        hover_button(2, prefs.label(L"移除", L"Remove"));
        order.erase(order.begin() + 2);
        f.until([&]{ return ListView_GetItemCount(list) == static_cast<int>(order.size()); }, "Remove the hovered, unselected card");
        check_order(2); check_export();
    });
    std::printf("%s: eight shelf sources, forward/reverse and edge drag, cancellation, single click, edit/remove, direct rotation, flip, restore, keyboard focus and exported source pixels passed\n", chinese ? "zh" : "en");
}
} // namespace

int main() {
    if (!GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0)) return 77;
    try {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        check(SUCCEEDED(OleInitialize(nullptr)), "Initialize COM");
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_WIN95_CLASSES};
        InitCommonControlsEx(&controls);
        struct Cursor { POINT position{}; ~Cursor() { SetCursorPos(position.x, position.y); } } cursor;
        GetCursorPos(&cursor.position);
        verify_cards(false);
        verify_cards(true);
        verify(false);
        verify(true);
        OleUninitialize();
        return 0;
    } catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
