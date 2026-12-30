#include "win/long_shot.hpp"
#include "win/messages.hpp"
#include "hosted-desktop/synthetic_view.hpp"
#include "scroll_article_fixture.hpp"
#include "scroll_bounded_directory_fixture.hpp"
#include "scroll_centered_fixture.hpp"
#include "scroll_corner_fixture.hpp"
#include "scroll_directory_fixture.hpp"
#include "scroll_edge_fixture.hpp"
#include "scroll_foldback_directory_fixture.hpp"
#include "scroll_footer_fixture.hpp"
#include "scroll_gutter_fixture.hpp"
#include "scroll_reflow_fixture.hpp"
#include "scroll_rebound_fixture.hpp"
#include "scroll_repaint_fixture.hpp"
#include "scroll_shadow_fixture.hpp"
#include "scroll_sticky_directory_fixture.hpp"
#include "scroll_stopping_sidebar_fixture.hpp"

#include <array>
#include <atomic>
#include <commctrl.h>
#include <cstdio>
#include <cstdlib>
#include <dwmapi.h>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <windowsx.h>

namespace {
using namespace wsnip;
using namespace wsnip::win;
constexpr int width = 320, height = 560;
constexpr int edge_header = 70, edge_footer = 68;
constexpr UINT_PTR rebound_timer = 1;
constexpr std::array rebound_offsets{8, 20, 32, 26, 14, 4, 0};

// One sampler runs at a time. LongShot joins it before the failure handler runs.
std::array<ScrollSampleEvent, 64> samples;
std::size_t sample_sequence{};

void show_last_samples() {
    const auto n = std::min(sample_sequence, samples.size());
    for (std::size_t i = sample_sequence - n; i < sample_sequence; ++i) {
        const auto& e = samples[i % samples.size()];
        std::fprintf(stderr, "t=%llu step=%d pos=%d len=%d wheel=%d pending=%d>%d return=%d finish=%d failed=%d\n",
                     e.time - samples[(sample_sequence - n) % samples.size()].time, static_cast<int>(e.step),
                     e.position, e.length, e.units, e.pending_before, e.pending_after, e.returning, e.finishing, e.unavailable);
    }
}

std::pair<int, Rect> pixel_difference(const Image& actual, const Image& expected) {
    const auto shared = intersect(actual.bounds(), expected.bounds());
    Rect changed{shared.right, shared.bottom, 0, 0};
    int count = 0;
    for (int y = 0; y < shared.bottom; ++y) for (int x = 0; x < shared.right; ++x) {
        if (actual.row(y)[x] == expected.row(y)[x]) continue;
        changed.left = std::min(changed.left, x);
        changed.top = std::min(changed.top, y);
        changed.right = std::max(changed.right, x + 1);
        changed.bottom = std::max(changed.bottom, y + 1);
        ++count;
    }
    if (!count) changed = {};
    return {count, changed};
}

void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

void pump(int milliseconds) {
    const auto end = GetTickCount64() + milliseconds;
    do {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        Sleep(5);
    } while (GetTickCount64() < end);
}

template<class Predicate> bool await(Predicate ready, int timeout_ms) {
    const auto deadline = GetTickCount64() + timeout_ms;
    while (!ready() && GetTickCount64() < deadline) pump(12);
    return ready();
}

enum class WheelPage { Off, Smooth, Detents, PageJump, Inverted, Takeover, Split, Keyboard };

struct Article {
    Image pixels = scroll_fixture::article(width, 1700, 1337);
    Image demo = scroll_fixture::article(width, height + 64, 7653);
    Rect playback;
    const scroll_fixture::StickyDirectoryPage* sticky{};
    std::function<Image(int)> custom_frame;
    int custom_scroll_end{};
    int position{500}, phase{};
    bool finished{}, directories{}, borderless{}, tiled{}, dismiss_on_click{}, page_ends{};
    int page_keys{};
    bool rebound_enabled{};
    size_t rebound_frame{}, repeat_frame{}, repeat_ticks{};

    WheelPage wheel{WheelPage::Off};
    bool horizontal{}, jumped{}, awaiting_reverse{};
    int scroll_end{}, before_jump{}, partial{}, full{}, reverse{}, wrong_axis{}, lowest{};
    std::array<bool, 2> still_pane_detents{};
    int first_request{}, first_positive_at{-1}, positive_position{-1};

    void advance_rebound(HWND window) {
        if (rebound_frame >= rebound_offsets.size()) return;
        if (repeat_ticks && repeat_frame == rebound_frame) {
            --repeat_ticks;
            return;
        }
        const auto offset = rebound_offsets[rebound_frame++];
        position = scroll_end + offset;
        if (!offset) KillTimer(window, rebound_timer);
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    }

    void wheel_input(HWND window, UINT message, int delta) {
        if (horizontal != (message == WM_MOUSEHWHEEL)) { ++wrong_axis; return; }
        const int requested = horizontal ? delta : -delta;
        if (!first_request) first_request = requested;
        if (requested > 0 && first_positive_at < 0) {
            first_positive_at = partial + full;
            positive_position = position;
        }
        if (requested < 0) ++reverse;
        const int forward = wheel == WheelPage::Inverted ? -requested : requested;
        if (std::abs(delta) < WHEEL_DELTA) ++partial;
        else ++full;
        if (wheel == WheelPage::Detents && std::abs(delta) < WHEEL_DELTA) return;
        if (rebound_enabled && forward > 0 && position >= scroll_end) {
            if (!rebound_frame && SetTimer(window, rebound_timer, 55, nullptr)) advance_rebound(window);
            return;
        }
        if (wheel == WheelPage::PageJump && !jumped && position >= 28 && forward > 0) {
            // A single scroll snaps to a distant section. A reverse wheel returns to the old viewport.
            before_jump = position;
            position = scroll_end;
            jumped = awaiting_reverse = true;
        } else if (awaiting_reverse) {
            if (forward >= 0) return;
            position = before_jump;
            awaiting_reverse = false;
        } else {
            position = std::clamp(position + (wheel == WheelPage::Detents ? forward / WHEEL_DELTA * 48 : forward), 0, scroll_end);
        }
        lowest = std::min(lowest, position);
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    }

    Image view() const {
        if (sticky) return sticky->frame(position);
        if (custom_frame) return custom_frame(position);
        if (page_ends) {
            Image frame(width, height, 0xff526070);
            for (int y = edge_header; y < height - edge_footer && position + y - edge_header < pixels.height(); ++y)
                std::copy_n(pixels.row(position + y - edge_header), width, frame.row(y));
            for (int y = 8; y < edge_header - 8; ++y)
                std::copy_n(demo.row(y), width - 48, frame.row(y) + 24);
            for (int y = height - edge_footer + 8; y < height - 8; ++y)
                std::copy_n(demo.row(y), width - 48, frame.row(y) + 24);
            return frame;
        }
        const Rect surface{0, 0, width, height};
        auto image = pixels.crop(horizontal ? surface.offset(position, 0) : surface.offset(0, position));
        if (directories) scroll_fixture::directories(image, true, true, 0, height, 0, borderless);
        if (tiled) scroll_fixture::gutters(image, position, 0);
        for (int y = playback.top; y < playback.bottom; ++y)
            std::copy_n(demo.row(y - playback.top + phase) + 6, playback.width(), image.row(y) + playback.left);
        return image;
    }

    static LRESULT CALLBACK message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCCREATE) {
            const auto create = reinterpret_cast<CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto* article = reinterpret_cast<Article*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (article && msg == long_shot_done) { article->finished = true; return 0; }
        if (article && msg == WM_TIMER && wp == rebound_timer) {
            article->advance_rebound(hwnd);
            return 0;
        }
        if (article && msg == WM_LBUTTONDOWN && article->dismiss_on_click) {
            article->dismiss_on_click = false;
            article->playback = {};
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (article && article->wheel == WheelPage::Keyboard && msg == WM_KEYDOWN && wp == VK_PRIOR) {
            ++article->page_keys;
            article->position = std::max(0, article->position - (article->horizontal ? 180 : 144));
            RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
            return 0;
        }
        if (article && article->wheel == WheelPage::Off && msg == WM_KEYDOWN && (wp == VK_NEXT || wp == VK_HOME)) {
            ++article->page_keys;
            const int next = wp == VK_HOME ? 0 : std::min(article->position + 40, article->pixels.height() - height);
            if (next != article->position) {
                article->position = next;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        if (article && (msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL)) {
            if (article->wheel == WheelPage::Off) {
                const int delta = GET_WHEEL_DELTA_WPARAM(wp);
                int end = article->horizontal ? article->pixels.width() - width : article->pixels.height() - height;
                if (article->sticky) end = article->sticky->length - article->sticky->height;
                if (article->custom_frame) end = article->custom_scroll_end;
                article->position = std::clamp(article->position + (article->horizontal ? delta : -delta), 0, end);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            const int delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (article->wheel == WheelPage::Split) {
                POINT hit{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ScreenToClient(hwnd, &hit);
                if (hit.x < 230) {
                    if (std::abs(delta) >= WHEEL_DELTA) article->still_pane_detents[hit.x < 145 ? 0 : 1] = true;
                    return 0;
                }
            }
            article->wheel_input(hwnd, msg, delta);
            return 0;
        }
        if (article && msg == WM_PAINT) {
            PAINTSTRUCT paint{};
            const auto dc = BeginPaint(hwnd, &paint);
            BITMAPINFO info{};
            info.bmiHeader.biSize = sizeof(info.bmiHeader);
            const auto frame = article->view();
            info.bmiHeader.biWidth = frame.width();
            info.bmiHeader.biHeight = -frame.height();
            info.bmiHeader.biPlanes = 1;
            info.bmiHeader.biBitCount = 32;
            SetDIBitsToDevice(dc, 0, 0, frame.width(), frame.height(), 0, 0, 0, frame.height(), frame.row(0), &info, DIB_RGB_COLORS);
            EndPaint(hwnd, &paint);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
};

std::pair<HWND, HWND> open_capture(LongShot& shot, bool chinese = false) {
    require(shot.open(), "open scrolling capture controls");
    const auto automatic = FindWindowExW(shot.window(), nullptr, L"BUTTON", chinese ? L"自动滚动" : L"Auto scroll");
    const auto undo = FindWindowExW(shot.window(), nullptr, L"BUTTON", chinese ? L"撤回一段" : L"Undo strip");
    const auto deadline = GetTickCount64() + 4000;
    while (!IsWindowEnabled(automatic) && GetTickCount64() < deadline) pump(20);
    require(automatic && IsWindowEnabled(automatic) && undo, "first selected frame reaches the controls");
    return {automatic, undo};
}

ULONGLONG repaint(HWND window) {
    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    DwmFlush();
    const auto rendered = GetTickCount64();
    pump(240);
    return rendered;
}

void user_wheel(bool horizontal, int forward) {
    INPUT input{}; // Deliberately untagged, like an external wheel or accessibility tool.
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = horizontal ? MOUSEEVENTF_HWHEEL : MOUSEEVENTF_WHEEL;
    input.mi.mouseData = static_cast<DWORD>(horizontal ? forward : -forward);
    // The fixture and the low-level hook share a window thread. Keep that
    // thread pumping its queue while a separate sender simulates the wheel.
    const auto desktop = GetThreadDesktop(GetCurrentThreadId());
    std::atomic<int> sent{-1};
    DWORD failure = ERROR_SUCCESS;
    std::jthread injection([&] {
        if (GetThreadDesktop(GetCurrentThreadId()) != desktop && !SetThreadDesktop(desktop)) {
            failure = GetLastError();
            sent.store(0);
            return;
        }
        SetLastError(ERROR_SUCCESS);
        const auto delivered = SendInput(1, &input, sizeof(input));
        if (!delivered) failure = GetLastError();
        sent.store(static_cast<int>(delivered));
    });
    if (!await([&] { return sent.load() >= 0; }, 1800) || sent.load() != 1) {
        const int result = sent.load();
        std::fprintf(stderr, "Wheel delivery: result %d, error %lu, horizontal %d\n",
                     result, result < 0 ? ERROR_TIMEOUT : failure, horizontal);
        throw std::runtime_error("deliver an external wheel while the foreground thread pumps messages");
    }
}

void point_at_article(HWND window, Rect selection = {}) {
    RECT client{};
    POINT corner{};
    require(GetClientRect(window, &client) && ClientToScreen(window, &corner), "locate the test article");
    // At high DPI the controls below a shallow top selection can cover
    // the middle of the article. Aim the real wheel inside the selection.
    const auto article = rect(client).offset(corner.x, corner.y);
    const auto target = selection.empty() ? article : intersect(article, selection);
    const auto p = handle_point(target, Handle::None);
    require(!target.empty() && SetCursorPos(p.x, p.y) && WindowFromPoint({p.x, p.y}) == window,
            "aim the real input at the test article");
    if (GetForegroundWindow() != window) SetForegroundWindow(window);
}

void hosted_long_shot(HWND window, Article& article, Point origin) {
    require(desktop_test::hosted_view_desktop(), "Use the hosted input desktop for the scrolling toolbar");
    INITCOMMONCONTROLSEX common{sizeof(common), ICC_WIN95_CLASSES};
    require(InitCommonControlsEx(&common), "Initialize toolbar and tooltip controls");
    const Rect crop{16, 150, 304, 370};
    const auto area = crop.offset(origin.x, origin.y);
    const auto target = handle_point(area, Handle::None);
    const auto dpi = monitor_dpi(target);
    const auto layout = layout_long_shot(area, work_area(target), dpi, false);
    const auto click = [](HWND button, bool shift) {
        RECT bounds{};
        require(GetWindowRect(button, &bounds), "Measure the target control");
        const auto center = handle_point(rect(bounds), Handle::None);
        require(SetCursorPos(center.x, center.y) && WindowFromPoint({center.x, center.y}) == button,
                "Hit the center of the real scrolling toolbar button");
        INPUT events[4]{};
        events[0].type = events[3].type = INPUT_KEYBOARD;
        events[0].ki.wVk = events[3].ki.wVk = VK_SHIFT;
        events[3].ki.dwFlags = KEYEVENTF_KEYUP;
        events[1].type = events[2].type = INPUT_MOUSE;
        events[1].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
        events[2].mi.dwFlags = MOUSEEVENTF_LEFTUP;
        const UINT count = shift ? 4 : 2;
        require(SendInput(count, events + (shift ? 0 : 1), sizeof(INPUT)) == count, "Click a scrolling action");
    };
    for (const bool chinese : {false, true}) {
        Preferences prefs;
        prefs.language = chinese ? Language::Chinese : Language::English;
        prefs.appearance = chinese ? Appearance::Dark : Appearance::Light;
        const std::wstring prefix = chinese ? L"zh-dark-" : L"en-light-";
        article.finished = false;
        SetForegroundWindow(window);
        point_at_article(window, area);
        repaint(window);
        LongShot shot(window, area, prefs);
        const auto [automatic, undo] = open_capture(shot, chinese);
        const auto panel = shot.window();
        const auto axis = FindWindowExW(panel, nullptr, L"BUTTON", chinese ? L"纵向" : L"Vertical");
        const auto save = FindWindowExW(panel, nullptr, L"BUTTON", chinese ? L"保存长截图" : L"Save scrolling capture");
        require(axis && save && !IsWindowEnabled(undo) && GetNextDlgTabItem(panel, automatic, FALSE) == axis,
                "Keep native names, disabled Undo and tab order on the icon bar");
        HWND tips{};
        while ((tips = FindWindowExW(nullptr, tips, TOOLTIPS_CLASSW, nullptr)) && GetWindow(tips, GW_OWNER) != panel) {}
        require(tips && SendMessageW(tips, TTM_GETTOOLCOUNT, 0, 0) == scroll_button_count + 1,
                "Register every scrolling action and the status with the native tooltip");
        const auto tip = [&](HWND button) {
            wchar_t description[256]{};
            TOOLINFOW info{};
            info.cbSize = TTTOOLINFOW_V2_SIZE;
            info.hwnd = panel;
            info.uId = reinterpret_cast<UINT_PTR>(button);
            info.uFlags = TTF_IDISHWND;
            info.lpszText = description;
            SendMessageW(tips, TTM_GETTEXTW, std::size(description), reinterpret_cast<LPARAM>(&info));
            return std::wstring(description);
        };
        const auto before = tip(axis);
        for (int i = 0; i < scroll_button_count; ++i) {
            const auto button = GetDlgItem(panel, GetDlgCtrlID(automatic) + i);
            RECT bounds{};
            require(button && GetWindowTextLengthW(button) > 0 && GetWindowRect(button, &bounds),
                    "Each scrolling action has a name and target");
            require(!tip(button).empty(), "Read the native scrolling action help");
            MapWindowPoints(nullptr, panel, reinterpret_cast<POINT*>(&bounds), 2);
            require(rect(bounds) == layout.buttons[i], "The native hit targets follow the measured layout");
        }
        const auto view = [&](const wchar_t* suffix) {
            require(SetCursorPos(target.x, target.y), "Move off the action being inspected");
            shot.focus_controls();
            require(GetForegroundWindow() == panel && GetFocus() == GetDlgItem(panel, GetDlgCtrlID(automatic) + 9),
                    "Keyboard entry starts on Done");
            SetFocus(panel);
            pump(80);
            desktop_test::save_view(panel, prefix + suffix, nullptr, layout.bar);
        };
        view(L"longshot");
        click(axis, false);
        require(await([&] {
            return IsWindowEnabled(automatic) &&
                   FindWindowExW(panel, nullptr, L"BUTTON", chinese ? L"横向" : L"Horizontal") == axis;
        }, 4000) && tip(axis) != before, "Update direction and help after a real click");
        view(L"longshot-horizontal");
        click(save, chinese);
        require(await([&] { return article.finished; }, 5000), "Complete the requested long capture");
        const auto result = shot.take_result();
        const auto expected = article.view().crop(crop);
        require(result && result->action == (chinese ? Output::SaveAs : Output::Save) && result->scrolling_capture &&
                result->image.bounds() == expected.bounds() && std::ranges::equal(result->image.pixels(), expected.pixels()),
                "Quick save and Shift+Save must route the original pixels without writing a user file");
    }
    for (const auto action : {Output::Copy, Output::Save, Output::SaveAs}) {
        article.finished = false;
        Preferences prefs;
        prefs.language = Language::English;
        SetForegroundWindow(window);
        point_at_article(window, area);
        repaint(window);
        LongShot shot(window, area, prefs);
        open_capture(shot);
        shot.focus_controls();
        require(GetForegroundWindow() == shot.window() && IsChild(shot.window(), GetFocus()),
                "Only type into the scrolling capture commands");
        INPUT input[6]{};
        UINT count = 0;
        const auto key = [&](WORD code, bool up) {
            auto& event = input[count++];
            event.type = INPUT_KEYBOARD;
            event.ki.wVk = code;
            event.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
        };
        if (action != Output::Copy) key(VK_CONTROL, false);
        if (action == Output::SaveAs) key(VK_SHIFT, false);
        key(action == Output::Copy ? VK_RETURN : 'S', false);
        key(action == Output::Copy ? VK_RETURN : 'S', true);
        if (action == Output::SaveAs) key(VK_SHIFT, true);
        if (action != Output::Copy) key(VK_CONTROL, true);
        require(SendInput(count, input, sizeof(INPUT)) == count, "Deliver the scrolling shortcut");
        const auto deadline = GetTickCount64() + 5000;
        while (!article.finished && GetTickCount64() < deadline) {
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
                if (!shot.route(message)) DispatchMessageW(&message);
            Sleep(5);
        }
        const auto result = shot.take_result();
        require(article.finished && result && result->action == action && result->region == area &&
                result->scrolling_capture && !result->image.empty(),
                "Enter, Ctrl+S and Ctrl+Shift+S choose the expected scrolling capture output");
    }
    std::puts("Bilingual long capture bars, tooltips, axis, quick save, Shift+Save and keyboard outputs passed");
}

void click_article(HWND window) {
    point_at_article(window);
    INPUT clicks[2]{};
    clicks[0].type = clicks[1].type = INPUT_MOUSE;
    clicks[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    clicks[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    require(SendInput(2, clicks, sizeof(INPUT)) == 2, "click the test article");
}

void page_key(HWND window, Article& article, WORD key) {
    if (article.wheel != WheelPage::Keyboard) point_at_article(window);
    require(GetForegroundWindow() == window, "send the navigation key to the test article");
    const int count = article.page_keys;
    INPUT input[2]{};
    input[0].type = input[1].type = INPUT_KEYBOARD;
    input[0].ki.wVk = input[1].ki.wVk = key;
    input[1].ki.dwFlags = KEYEVENTF_KEYUP;
    require(SendInput(2, input, sizeof(INPUT)) == 2 && await([&] { return article.page_keys == count + 1; }, 1000),
            "the source receives the navigation key");
}

void move_to(HWND window, Article& article, int target, Rect selection = {}) {
    point_at_article(window, selection);
    user_wheel(article.horizontal, target - article.position);
    require(await([&] { return article.position == target; }, 1200), "the source responds to the manual wheel");
    repaint(window);
}

Image pin(LongShot& shot, Article& article, Rect selected) {
    article.finished = false;
    shot.pin_current();
    const auto finish = GetTickCount64() + 4000;
    while (!article.finished && GetTickCount64() < finish) pump(10);
    auto result = shot.take_result();
    require(article.finished && result && result->action == Output::Pin && result->region == selected, "finish through the Pin command");
    return std::move(result->image);
}

void run_edge_fling(HWND window, Article& article, Point origin, bool near_bottom) {
    const scroll_fixture::EdgeFlingPage page(near_bottom);
    article.custom_frame = [page](int offset) { return page.frame(offset); };
    article.custom_scroll_end = page.jump;
    const auto selection = page.selection.offset(origin.x, origin.y);
    const auto expected = page.expected();
    Preferences prefs;
    prefs.language = Language::English;
    for (const bool down : {true, false}) {
        article.position = down ? 0 : page.jump;
        repaint(window);
        LongShot shot(window, selection, prefs);
        const auto undo = open_capture(shot).second;
        move_to(window, article, down ? page.jump : 0, selection);
        require(await([&] { return IsWindowEnabled(undo); }, 1800), "stitch the first wheel step beside the changing bar");
        const auto result = pin(shot, article, selection);
        require(result.bounds() == expected.bounds() && std::ranges::equal(result.pixels(), expected.pixels()),
                "export the document between the two edge selections pixel-for-pixel");
        std::printf("%s-edge selection, first wheel %s: %d x %d, zero differing pixels\n",
                    near_bottom ? "Lower" : "Upper", down ? "down" : "up", result.width(), result.height());
    }
    article.custom_frame = {};
}

void run_animated_fling(HWND window, Article& article, Point origin) {
    constexpr int step = 196;
    constexpr Rect crop{0, 220, width, 340}, video{44, 270, width - 16, 424};
    const auto selection = crop.offset(origin.x, origin.y);
    const auto page = scroll_fixture::test_texture(width, height + step);
    const auto paint = [=](Image& image, int y0, int phase) {
        for (int y = video.top; y < video.bottom; ++y)
            std::fill_n(image.row(y - y0) + video.left, video.width(), phase ? 0xff4488bbu : 0xffb03344u);
    };
    article.custom_frame = [=](int offset) {
        auto view = page.crop({0, offset, width, height + offset});
        paint(view, offset, offset);
        return view;
    };
    article.custom_scroll_end = step;
    Preferences prefs;
    prefs.language = Language::English;
    for (const int end : {step, 0}) {
        article.position = step - end;
        repaint(window);
        LongShot shot(window, selection, prefs);
        const auto undo = open_capture(shot).second;
        move_to(window, article, end);
        require(await([&] { return IsWindowEnabled(undo) && shot.viewport_position() == 2 * end - step; }, 2200),
                "join disjoint selections across the moving illustration");
        const auto result = pin(shot, article, selection);
        auto expected = page.crop({0, crop.top, width, crop.bottom + step});
        paint(expected, crop.top, end);
        require(result.bounds() == expected.bounds() && std::ranges::equal(result.pixels(), expected.pixels()),
                "pin one phase of the illustration together with every surrounding pixel");
        std::printf("Animation across a %d px gap, %s: %d x %d, zero differing pixels\n",
                    step - crop.height(), end ? "down" : "up", result.width(), result.height());
    }
    article.custom_frame = {};
}

void run_fixed_bar_flings(HWND window, Article& article, Point origin) {
    Preferences prefs;
    prefs.language = Language::English;
    const auto verify = [&](const auto& page, int total, const char* description) {
        require(SetWindowPos(window, nullptr, origin.x, origin.y, page.width, page.height,
                             SWP_NOZORDER | SWP_NOACTIVATE), "size the fixed toolbar fixture");
        article.custom_frame = [&page](int offset) { return page.frame(offset); };
        struct Reset { Article& article; ~Reset() { article.custom_frame = {}; } } reset{article};
        article.custom_scroll_end = page.end();
        article.position = page.offset(0);
        repaint(window);
        const auto selected = page.selection.offset(origin.x, origin.y);
        LongShot shot(window, selected, prefs);
        const auto undo = open_capture(shot).second;
        for (const int distance : {page.first_step, total, page.first_step}) {
            const int offset = page.offset(distance);
            move_to(window, article, offset, selected);
            require(await([&] { return IsWindowEnabled(undo) && shot.viewport_position() == offset - page.offset(0); }, 2000),
                    "the preview follows both fixed-bar flings and the return");
        }
        const auto result = pin(shot, article, selected);
        const auto expected = page.expected(total);
        require(result.bounds() == expected.bounds() && std::ranges::equal(result.pixels(), expected.pixels()),
                "the pin retains the complete article, one toolbar and one copy of each directory");
        std::printf("Fixed %s, %d px step, %d px jump and return: %d x %d, zero differing pixels\n",
                    description, page.first_step, total - page.first_step, result.width(), result.height());
    };
    for (const bool down : {true, false}) {
        constexpr int jump = 112;
        const scroll_fixture::FixedBarRepeatPage page(down, jump);
        verify(page, page.first_step + jump, down ? "header" : "footer");
        const scroll_fixture::BorderlessBarPage outside(down, !down);
        verify(outside, outside.travel, down ? "borderless header outside crop" : "borderless footer outside crop");
        const scroll_fixture::ToolbarDirectoryPage rails(down, !down);
        verify(rails, rails.travel, down ? "header and directories" : "footer and directories");
        if (!down) {
            const scroll_fixture::ToolbarDirectoryPage button(false, true, true);
            verify(button, button.travel, "footer, directory and floating button");
        }
    }
}

void run(HWND window, Article& article, Rect selected) {
    constexpr int origin = 500, selection_top = (height - 84) / 2;
    Preferences prefs;
    prefs.language = Language::English;
    LongShot shot(window, selected, prefs);
    const auto undo = open_capture(shot).second;
    const auto move = [&](int travel) {
        move_to(window, article, origin + travel);
    };
    move(205);
    if (!await([&] { return IsWindowEnabled(undo) && shot.viewport_position() == 205; }, 1800)) {
        const char* layout = article.borderless ? "borderless directories" : article.directories ? "fixed directories" :
                             article.tiled ? "striped margins" : "plain article";
        wchar_t status[256]{};
        GetWindowTextW(FindWindowExW(shot.window(), nullptr, L"STATIC", nullptr), status, static_cast<int>(std::size(status)));
        std::fprintf(stderr, "First fling in %s reached article position %d, controls show %ls\n", layout, article.position, status);
        throw std::runtime_error("first fling greater than the selected height was not stitched");
    }
    SendMessageW(undo, BM_CLICK, 0, 0);
    require(await([&] { return !IsWindowEnabled(undo) && shot.viewport_position() == 0; }, 1800),
            "one undo restores the entire starting selection");
    for (int travel : {0, 205, 278, 388, 278, 112, -52, -190}) {
        move(travel);
        if (!await([&] { return shot.viewport_position() == travel; }, 1800)) {
            std::fprintf(stderr, "Scroll after undo: expected %d, aligned %d\n", travel, shot.viewport_position());
            throw std::runtime_error("show each short selection in the preview before the next gesture");
        }
    }
    const auto result = pin(shot, article, selected);
    auto expected = article.pixels.crop({0, origin + selection_top - 190, width, origin + selection_top + 84 + 388});
    if (article.directories) {
        // The lower edge is three rows into the next 18-row synthetic label.
        constexpr int complete_labels = 81;
        scroll_fixture::directories(expected, true, true, 0, complete_labels, selection_top, article.borderless);
    }
    if (article.tiled) scroll_fixture::gutters(expected, origin + selection_top - 190, selection_top - 190);
    require(result.bounds() == expected.bounds(), "export covers the selected span in both directions");
    require(std::equal(expected.pixels().begin(), expected.pixels().end(), result.pixels().begin()),
            "every exported pixel matches the article");
    std::printf("84 px viewport%s, +205/+278/+388 and reverse to -190, undo and pin: %d x %d, zero differing pixels\n",
                article.borderless ? " with borderless directories" : article.directories ? " with two fixed directories" :
                article.tiled ? " with striped margins" : "",
                expected.width(), expected.height());
}
void run_history(HWND window, Article& article, Point corner) {
    constexpr int viewport = 84, origin = 500, first = 47, copy = 460, last = 588;
    article.playback = {};
    article.position = origin;
    for (int y = 0; y < viewport; ++y)
        std::copy_n(article.pixels.row(origin + first + y), width, article.pixels.row(origin + copy + y));
    // The viewport fills the client so pixels outside the selection cannot identify the repeated paragraph.
    require(SetWindowPos(window, nullptr, 0, 0, width, viewport, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE),
            "size the article window to the selected viewport");
    repaint(window);
    const Rect selected{corner.x, corner.y, corner.x + width, corner.y + viewport};
    Preferences prefs;
    prefs.language = Language::English;
    LongShot shot(window, selected, prefs);
    const auto [automatic, undo] = open_capture(shot);
    const auto move = [&](int offset) {
        move_to(window, article, origin + offset);
    };
    for (int offset = 42; offset <= last; offset += 42) move(offset);
    require(IsWindowEnabled(undo), "build seven viewports of history");
    move(first);
    require(!IsWindowEnabled(automatic), "pause on two identical historical paragraphs");
    move(first + 22);
    require(IsWindowEnabled(automatic), "the following unique text locates the distant viewport");
    for (int offset : {23, -22, -50}) move(offset);
    const auto result = pin(shot, article, selected);
    const auto expected = article.pixels.crop({0, origin - 50, width, origin + last + viewport});
    require(result.bounds() == expected.bounds() && std::equal(expected.pixels().begin(), expected.pixels().end(), result.pixels().begin()),
            "the pinned history contains every row once, including rows above the origin");
    std::printf("Seven viewports, repeated paragraph, unique return and reversal, pin: %d x %d, zero differing pixels\n",
                result.width(), result.height());
}

void run_playback(HWND window, Article& article, Point corner, Rect area, int travel) {
    constexpr int selection_height = 220, top = (height - selection_height) / 2;
    const Rect local{0, top, width, top + selection_height};
    const auto selected = local.offset(corner.x, corner.y);
    article.position = 340;
    article.phase = 0;
    article.playback = area.offset(0, top);
    repaint(window);
    const auto initial = article.view().crop(local);
    Preferences prefs;
    prefs.language = Language::English;
    LongShot shot(window, selected, prefs);
    const auto [automatic, undo] = open_capture(shot);
    for (int phase : {5, 11, 18, 27, 35}) {
        article.phase = phase;
        repaint(window);
        require(IsWindowEnabled(automatic) && !IsWindowEnabled(undo), "playback alone keeps the viewport aligned and stationary");
    }
    article.phase = 41;
    move_to(window, article, article.position + travel);
    require(await([&] { return IsWindowEnabled(undo) && shot.viewport_position() == travel; }, 1800),
            "capture the scroll beside the tall animation");
    const auto result = pin(shot, article, selected);
    Image expected(width, selection_height + std::abs(travel));
    const auto incoming = article.view().crop(local);
    std::copy(incoming.pixels().begin(), incoming.pixels().end(), expected.row(std::max(0, travel)));
    std::copy(initial.pixels().begin(), initial.pixels().end(), expected.row(std::max(0, -travel)));
    require(result.bounds() == expected.bounds() && std::equal(expected.pixels().begin(), expected.pixels().end(), result.pixels().begin()),
            "pinned image keeps the initial pixels and includes only rows revealed by the article");
    std::printf("%d x %d playback, article scroll %+d, pin: %d x %d, zero differing pixels\n",
                area.width(), area.height(), travel, result.width(), result.height());
}
std::wstring capture_status(HWND controls) {
    wchar_t text[256]{};
    GetWindowTextW(FindWindowExW(controls, nullptr, L"STATIC", nullptr), text, static_cast<int>(std::size(text)));
    return text;
}

bool status_starts_with(HWND controls, std::wstring_view prefix) {
    return capture_status(controls).starts_with(prefix);
}

template<class Page>
void run_directory_flings(HWND window, Article& article, Point origin, const Page& page, bool already_fixed) {
    article = {};
    article.position = 0;
    article.custom_scroll_end = page.end;
    article.custom_frame = [&page](int offset) { return page.frame(offset); };
    struct Clear { Article& target; ~Clear() { target.custom_frame = {}; } } clear{article};
    require(SetWindowPos(window, nullptr, origin.x, origin.y, page.width, page.height, SWP_NOZORDER | SWP_NOACTIVATE),
            "restore the full client area before capturing a centered strip");
    repaint(window);
    point_at_article(window);
    const auto selected = page.selected.offset(origin.x, origin.y);
    Preferences prefs;
    prefs.language = Language::English;
    LongShot shot(window, selected, prefs);
    const auto undo = open_capture(shot).second;
    move_to(window, article, page.jump);
    if (already_fixed) {
        require(await([&] { return IsWindowEnabled(undo) && shot.viewport_position() == page.jump; }, 2000),
                "confirm the fixed directory before changing the active link");
    } else {
        require(!IsWindowEnabled(undo), "a slower directory is not evidence of article motion");
    }
    move_to(window, article, page.end);
    require(await([&] { return IsWindowEnabled(undo) && shot.viewport_position() == page.end; }, 2000),
            "verify both jumps and the original directory");
    const auto actual = pin(shot, article, selected);
    const auto expected = page.expected();
    require(actual.bounds() == expected.bounds() &&
            std::equal(actual.pixels().begin(), actual.pixels().end(), expected.pixels().begin()),
            "recover both flings and preserve only the original visible directory");
    std::printf("%s: %d x %d, zero differing pixels\n",
                already_fixed ? "Directory with a changing active link" : "First fling with a sticking directory",
                width, actual.height());
}

void run_initial_edge(HWND window, Article& article, Point origin, bool top, bool short_band) {
    article = {};
    article.page_ends = true;
    article.wheel = WheelPage::Smooth;
    article.scroll_end = article.pixels.height() - (height - edge_header - edge_footer);
    const int start = top ? 0 : article.scroll_end;
    article.position = start;
    for (int y = 0; y < article.pixels.height(); ++y) article.pixels.row(y)[4] = 0xff000000u | (0x31c5u * (y + 1));
    repaint(window);
    point_at_article(window);
    const Rect local = short_band ? Rect{0, 214, width, 298} : Rect{0, 80, width, 480};
    const auto selected = local.offset(origin.x, origin.y);
    Preferences prefs;
    prefs.language = top ? Language::Chinese : Language::English;
    LongShot shot(window, selected, prefs);
    const auto undo = open_capture(shot, top).second;
    const int sign = top ? 1 : -1;
    user_wheel(false, -sign * WHEEL_DELTA);
    pump(680);
    require(article.position == start && !IsWindowEnabled(undo), "outward input alone cannot extend the initial frame");
    for (int distance : {40, 80, 120, 160}) move_to(window, article, start + sign * distance);
    require(await([&] { return IsWindowEnabled(undo); }, 1500), "receive the first verified movement away from the edge");
    const auto actual = pin(shot, article, selected);
    const auto expected = article.pixels.crop({0, top ? 0 : article.position + local.top - edge_header, width,
        top ? article.position + local.bottom - edge_header : article.pixels.height()});
    std::printf("Initial %s, %d px selection: got %d x %d, wanted %d x %d\n",
                top ? "top" : "bottom", local.height(), actual.width(), actual.height(), width, expected.height());
    require(actual.bounds() == expected.bounds() &&
            std::equal(actual.pixels().begin(), actual.pixels().end(), expected.pixels().begin()),
            "the initial edge includes only verified article rows and excludes both fixed bars");
}

enum class PageEnd { Top, Bottom, EarlyExport, Automatic, Inverted, Rebound, EarlyRebound, Continuous, DelayedRebound,
                     NearTitle };

void run_page_end(HWND window, Article& article, Point origin, PageEnd mode) {
    const bool top = mode == PageEnd::Top;
    const bool near_title = mode == PageEnd::NearTitle;
    if (near_title) article = {};
    const bool automatic = mode == PageEnd::Automatic || mode == PageEnd::Inverted;
    const bool rebound = mode == PageEnd::Rebound || mode == PageEnd::EarlyRebound || mode == PageEnd::DelayedRebound;
    article.rebound_enabled = false;
    article.rebound_frame = 0;
    // Deliver the push immediately, but on a busy page the first stretch
    // can appear only after several unchanged samples.
    article.repeat_frame = 0;
    article.repeat_ticks = mode == PageEnd::DelayedRebound ? 4 : 0;
    article.page_ends = true;
    article.scroll_end = article.pixels.height() - (height - edge_header - edge_footer);
    article.wheel = mode == PageEnd::Inverted ? WheelPage::Inverted : WheelPage::Smooth;
    const int start = top ? 300 : article.scroll_end - 300;
    article.position = article.lowest = start;
    // Add a per-row marker, including in typographic whitespace, to check the
    // exact splice coordinates from the toolbar through to the chat composer.
    if (!near_title)
        for (int y = 0; y < article.pixels.height(); ++y) article.pixels.row(y)[4] = 0xff000000u | (0x31c5u * (y + 1));
    repaint(window);
    const int strip_top = near_title ? edge_header + 2 : 214, strip_height = 84;
    const Rect selected{origin.x, origin.y + strip_top, origin.x + width, origin.y + strip_top + strip_height};
    // The strip is only 84 physical pixels high. At 150% and 200% the
    // toolbar below a near-title strip covers the article's center.
    point_at_article(window, selected);
    Preferences prefs;
    prefs.language = top ? Language::Chinese : Language::English;
    LongShot shot(window, selected, prefs);
    const auto [auto_button, undo] = open_capture(shot, top);
    const auto prefix = top ? L"已滚动到顶部 · " : L"End of page · ";
    const auto reached = [&] { return status_starts_with(shot.window(), prefix); };
    if (mode == PageEnd::Continuous) {
        for (int step : {100, 200, 300}) move_to(window, article, start + step, selected);
        require(article.position == article.scroll_end && !reached(), "the last moving sample alone cannot pad the page");
        user_wheel(false, 44);
        pump(80);
        user_wheel(false, 44);
        require(await(reached, 1800), "a sustained outward burst can confirm the end without a pause between gestures");
    } else if (automatic) {
        SendMessageW(auto_button, BM_CLICK, 0, 0);
        // A software display adapter can spend hundreds of milliseconds
        // delivering each sample. Keep the deadline finite and report late
        // confirmation separately without accepting a partial image.
        const auto started = GetTickCount64();
        const bool confirmed = await(reached, 30000);
        const auto elapsed = GetTickCount64() - started;
        if (elapsed >= 16000) {
            std::printf("Automatic page edge %d after %llu ms, aligned position %d\n",
                        static_cast<int>(mode), static_cast<unsigned long long>(elapsed), shot.viewport_position());
        }
        if (!confirmed || article.position != article.scroll_end) {
            std::printf("Automatic page edge %d: source position %d/%d, reverse %d, partial %d, whole %d, status [%ls]\n",
                        static_cast<int>(mode), article.position, article.scroll_end, article.reverse, article.partial,
                        article.full, capture_status(shot.window()).c_str());
        }
        require(confirmed && article.position == article.scroll_end,
                "automatic scrolling confirms and pads the actual end of the page");
    } else {
        const int edge = top ? 0 : article.scroll_end;
        const int sign = top ? -1 : 1;
        for (int step : {100, 200, 300}) {
            move_to(window, article, start + sign * step, selected);
            if (near_title)
                require(await([&] { return shot.viewport_position() == step; }, 1600),
                        "each unmarked line reaches the strip next to the title");
        }
        require(article.position == edge && await([&] { return IsWindowEnabled(undo); }, 1200),
                "the cropped capture reaches the requested page end and receives a stitched frame");
        pump(440);
        require(!reached(), "the input that reached the page edge does not confirm a new edge");
        user_wheel(false, sign * 18);
        pump(80);
        user_wheel(false, sign * 18);
        pump(440);
        require(!reached(), "small inertial inputs at an edge are below the confirmation threshold");
        article.rebound_enabled = rebound;
        user_wheel(false, sign * (mode == PageEnd::EarlyExport || rebound ? WHEEL_DELTA : 44));
        if (mode == PageEnd::EarlyExport) pump(90);
        else if (rebound) {
            require(await([&] { return article.position > edge; }, 600), "the viewport stretches past its natural end");
            if (mode != PageEnd::Rebound) pump(145);
            else require(await(reached, 1800), "the outward wheel confirms the edge after the rebound");
        } else {
            pump(80);
            user_wheel(false, sign * 44);
            require(await(reached, 1800), "outward wheel input confirms the edge after the view settles");
        }
    }
    const int crop_first = strip_top - edge_header, crop_end = crop_first + strip_height;
    const int first = top ? 0 : article.lowest + crop_first;
    // An export requested during the final outward gesture keeps the confirmed end rows.
    const int end = top ? start + crop_end : article.pixels.height();
    const auto expected = article.pixels.crop({0, first, width, end});
    const auto finish_at = GetTickCount64();
    const auto result = pin(shot, article, selected);
    const bool settled = !rebound || (article.position == article.scroll_end && article.rebound_frame == rebound_offsets.size());
    const bool exact = result.bounds() == expected.bounds() && std::ranges::equal(result.pixels(), expected.pixels());
    if (!settled || !exact)
        std::printf("page edge %d: source=%d/%d frame=%zu got %d x %d, wanted %d x %d, wait=%llu ms\n",
                    static_cast<int>(mode), article.position, article.scroll_end, article.rebound_frame,
                    result.width(), result.height(), width, expected.height(), GetTickCount64() - finish_at);
    require(settled, "export after the complete touchpad animation");
    require(exact, "the pin command exports exactly the eligible page rows, without the toolbar or composer");
    std::printf("page edge %d: %d x %d, zero differing pixels\n", static_cast<int>(mode), width, result.height());
}

// Hold the top of the horizontal source at an earlier position for
// two actual wheel deliveries, then let it catch up with the article.
void run_delayed_scan(HWND window, Article& article, Point origin, int depth, bool advance) {
    constexpr Rect local{16, 150, width - 16, 370};
    const auto selected = local.offset(origin.x, origin.y);
    const int old = depth == 72 ? 48 : 39;
    const int first = depth == 72 ? 96 : 68;
    const int last = depth == 72 ? 144 : 96;
    bool late = true;
    article = {};
    article.position = 0;
    article.horizontal = true;
    article.custom_scroll_end = 391;
    article.pixels = transpose(scroll_fixture::article(height, width + article.custom_scroll_end, 9876));
    article.custom_frame = [&](int pos) {
        auto result = article.pixels.crop({pos, 0, pos + width, height});
        if (late && pos > old)
            for (int y = 0; y < local.top + depth; ++y)
                std::copy_n(article.pixels.row(y) + old, width, result.row(y));
        return result;
    };
    struct Reset { Article& article; ~Reset() { article.custom_frame = {}; } } reset{article};
    point_at_article(window, selected);
    repaint(window);
    Preferences prefs;
    prefs.language = Language::English;
    LongShot shot(window, selected, prefs);
    const auto automatic = open_capture(shot).first;
    const auto axis = FindWindowExW(shot.window(), nullptr, L"BUTTON", L"Vertical");
    require(axis != nullptr, "horizontal scan axis button");
    SendMessageW(axis, BM_CLICK, 0, 0);
    require(await([&] { return IsWindowEnabled(automatic); }, 4000), "wait for a clean horizontal view");
    const auto scroll = [&](int pos) {
        move_to(window, article, pos, selected);
        require(await([&] { return shot.viewport_position() == pos; }, 2600), "measure the article before the next repaint");
    };
    for (int pos : {old, first, last}) scroll(pos);
    late = false;
    if (advance) scroll(last + 32);
    else {
        repaint(window);
        const auto painted = GetTickCount64();
        require(await([&] { return shot.sampled_after(painted); }, 1800), "observe the last repaint without another gesture");
    }
    const auto actual = pin(shot, article, selected);
    const auto expected = article.pixels.crop({local.left, local.top, article.position + local.right, local.bottom});
    require(actual.bounds() == expected.bounds() && std::ranges::equal(actual.pixels(), expected.pixels()),
            "replace the late scan with original pixels on the pinned page");
    std::printf("Horizontal %d px delayed scan, %s: %d x %d, zero differing pixels\n",
                depth, advance ? "moving" : "settled", actual.width(), actual.height());
}

void run_short_repaint(HWND window, Article& article, Point origin, bool on_last) {
    const scroll_fixture::RepaintPage page;
    const auto crop = page.crop, selected = crop.offset(origin.x, origin.y);
    bool late = true;
    article = {};
    article.position = 0;
    article.wheel = WheelPage::Smooth;
    article.scroll_end = page.end;
    article.custom_frame = [&](int pos) {
        if (late && pos == 255) {
            const Rect patch = on_last ? Rect{0, crop.bottom - 1, width, crop.bottom} : Rect{0, crop.top, 12, crop.bottom};
            return page.delayed(pos, on_last ? 5 : 15, patch);
        }
        if (late && pos == 260) return page.outline(pos, pos + 5, on_last ? 6 : 0);
        if (late && pos == (on_last ? page.end : page.end - 15))
            return page.delayed(pos, 15, {0, page.bottom - 8, width, page.bottom});
        return page.frame(pos);
    };
    struct Reset { Article& article; ~Reset() { article.custom_frame = {}; } } reset{article};
    point_at_article(window, selected);
    repaint(window);
    Preferences prefs;
    prefs.language = Language::English;
    LongShot shot(window, selected, prefs);
    open_capture(shot);
    const auto aligned = [&](int target) {
        require(await([&] { return shot.viewport_position() == target; }, 2200),
                "the preview reaches the clean position before the next short scroll");
    };
    for (int pos : {60, 120, 180, 225, 240}) {
        move_to(window, article, pos, selected);
        aligned(pos);
    }
    move_to(window, article, 255, selected);
    require(shot.viewport_position() == 240, "the mixed crop keeps the preceding verified position");
    late = false;
    repaint(window);
    aligned(255);
    late = true;
    move_to(window, article, 260, selected);
    require(shot.viewport_position() == 255, "a newer outline cannot replace the last coherent view");
    late = false;
    repaint(window);
    aligned(260);
    late = true;
    for (int pos : {270, 285, page.end}) {
        move_to(window, article, pos, selected);
        aligned(pos);
    }
    late = false;
    repaint(window);
    user_wheel(false, WHEEL_DELTA);
    require(await([&] { return status_starts_with(shot.window(), L"End of page · "); }, 2200),
            "confirm the physical end after the last repaint");
    const auto result = pin(shot, article, selected);
    const auto expected = page.expected();
    require(result.bounds() == expected.bounds() && std::ranges::equal(result.pixels(), expected.pixels()),
            "neither the delayed edge nor the fixed footer appears in the short crop");
    std::printf("84 px crop, delayed %s and footer: %d x %d, zero differing pixels\n",
                on_last ? "last row" : "left columns", result.width(), result.height());
}

bool frame_contains_center(HWND frame, Point center) {
    const auto mask = CreateRectRgn(0, 0, 0, 0);
    POINT point{center.x, center.y};
    const bool valid = mask && GetWindowRgn(frame, mask) != ERROR && ScreenToClient(frame, &point);
    const bool inside = valid && PtInRegion(mask, point.x, point.y);
    if (mask) DeleteObject(mask);
    require(valid, "read the frame's actual hit region");
    return inside;
}

void run_guidance(HWND window, Article& article, Point corner, bool horizontal, bool prepend) {
    article = {};
    const bool chinese = prepend;
    article.horizontal = horizontal;
    article.position = 400;
    article.pixels = horizontal ? transpose(scroll_fixture::article(height, width + 2100, 4167))
                                : scroll_fixture::article(width, height + 2100, 4167);
    const Rect local{14, 145, width - 14, 365};
    const auto region = local.offset(corner.x, corner.y);
    const auto center = handle_point(region, Handle::None);
    repaint(window);
    Preferences prefs;
    prefs.language = chinese ? Language::Chinese : Language::English;
    LongShot shot(window, region, prefs);
    const auto [automatic, undo] = open_capture(shot, chinese);
    if (horizontal) {
        const auto axis = FindWindowExW(shot.window(), nullptr, L"BUTTON", chinese ? L"纵向" : L"Vertical");
        require(axis != nullptr, "find the axis for horizontal pause guidance");
        SendMessageW(axis, BM_CLICK, 0, 0);
        require(await([&] { return IsWindowEnabled(automatic); }, 4000), "wait for the horizontal guide session");
    }
    const auto frame = FindWindowW(L"WSnip.LongShot", L"WSnip");
    require(frame && !frame_contains_center(frame, center), "no badge obscures an aligned selection");
    const auto move = [&](int position) { move_to(window, article, position); };
    const int sign = prepend ? -1 : 1;
    move(400 + sign * 65);
    require(IsWindowEnabled(undo), "stitch a strip before losing overlap");
    move(1730);
    const auto direction = horizontal ? (prepend ? L"拼接暂停，请向右" : L"Paused. Scroll left") :
                                        (prepend ? L"拼接暂停，请向下" : L"Paused. Scroll up");
    require(await([&] { return !IsWindowEnabled(automatic) && status_starts_with(shot.window(), direction); }, 1600),
            "the native toolbar gives the correct return direction");
    DWORD affinity{};
    const bool excluded = GetWindowDisplayAffinity(frame, &affinity) && affinity == WDA_EXCLUDEFROMCAPTURE;
    require(frame_contains_center(frame, center) == excluded, "only an excluded frame may display a badge inside the selection");
    require(GetAncestor(WindowFromPoint({center.x, center.y}), GA_ROOT) == window, "the center badge passes input through to the article");
    const auto target = prepend ? 400 + sign * 65 : 400 + sign * 79;
    move(target);
    const auto aligned = chinese ? L"已接上" : L"Aligned again";
    require(await([&] { return status_starts_with(shot.window(), aligned); }, 1000) && !frame_contains_center(frame, center),
            "a verified revisit or new strip removes the badge and announces reconnection");
    require(await([&] { return !status_starts_with(shot.window(), aligned); }, 2000), "resume ordinary capture guidance after the confirmation");
    const auto actual = pin(shot, article, region);
    const int first = std::min(400, target), last = std::max(400, target);
    const auto expected = article.pixels.crop(horizontal ? Rect{local.left + first, local.top, local.right + last, local.bottom}
                                                        : Rect{local.left, local.top + first, local.right, local.bottom + last});
    require(actual.bounds() == expected.bounds() && std::equal(expected.pixels().begin(), expected.pixels().end(), actual.pixels().begin()),
            "no pause hint or unmatched frame appears in the pinned pixels");
    std::printf("%s %s: %s guide, click-through, realignment, %d x %d, zero differing pixels\n",
                horizontal ? "Horizontal" : "Vertical", prepend ? "prepend" : "append", excluded ? "in-frame" : "toolbar",
                actual.width(), actual.height());
}

enum class IdleChange { TransientAd, PersistentAd, Modal };

void run_idle(HWND window, Article& article, Point corner, bool short_band, IdleChange change) {
    article = {};
    article.position = 0;
    const Rect local = short_band ? Rect{12, 238, width - 12, 322} : Rect{12, 30, width - 12, height - 30};
    const auto region = local.offset(corner.x, corner.y);
    point_at_article(window);
    repaint(window);
    Preferences prefs;
    prefs.language = Language::English;
    LongShot shot(window, region, prefs);
    const auto [automatic, undo] = open_capture(shot);
    const auto original = article.pixels;
    if (change == IdleChange::PersistentAd) pump(1100); // Allow the pre-scroll refresh rate to settle.
    if (change == IdleChange::Modal) { article.playback = {65, 150, 250, 360}; article.dismiss_on_click = true; }
    else article.pixels = scroll_fixture::insert_ad(original, 145, 36);
    const auto rendered = repaint(window);
    if (change == IdleChange::PersistentAd)
        require(await([&] { return shot.sampled_after(rendered); }, 1800), "sample the persistent ad before scrolling");
    require(IsWindowEnabled(automatic) && !IsWindowEnabled(undo), "the idle popup or advertisement leaves the first viewport aligned");
    if (change == IdleChange::TransientAd) article.pixels = original; // Collapses in the same paint as the first wheel.
    if (change == IdleChange::Modal) {
        click_article(window);
        require(await([&] { return !article.dismiss_on_click; }, 1000), "the source receives the dismissal click");
        repaint(window);
        require(!IsWindowEnabled(undo), "dismissing a popup is not displacement");
    }
    for (int offset : {40, 80, 120, 160, 200}) move_to(window, article, offset);
    const auto actual = pin(shot, article, region);
    const auto expected = article.pixels.crop({local.left, local.top, local.right, local.bottom + 200});
    if (actual.bounds() != expected.bounds() || !std::ranges::equal(expected.pixels(), actual.pixels())) {
        std::printf("Idle %d, crop %d, source %d, aligned %d, got %d x %d, expected %d x %d\n",
                    static_cast<int>(change), local.height(), article.position, shot.viewport_position(),
                    actual.width(), actual.height(), expected.width(), expected.height());
        require(false, "first manual scroll and export match the expected page after the idle change");
    }
    std::printf("%s, %s: %d x %d, zero differing pixels\n", short_band ? "Short selection" : "Whole viewport",
                change == IdleChange::Modal ? "dismissed popup" : change == IdleChange::TransientAd ? "transient ad" : "persistent ad",
                actual.width(), actual.height());
}

enum class FooterAction { ScrollPast, Undo, Close };
void run_late_footer(HWND window, Article& article, Point corner, bool menus, FooterAction action) {
    const bool undo_dismissal = action == FooterAction::Undo;
    bool closed = false;
    const scroll_fixture::LateFooterPage page{true, menus};
    static_assert(page.w == width && page.h == height);
    article = {};
    article.position = 0;
    article.custom_scroll_end = 900;
    article.custom_frame = [&](int pos) { return page.frame(pos, pos >= page.first && pos < 550 && !closed); };
    const auto selection = Rect{0, 0, width, height}.offset(corner.x, corner.y);
    point_at_article(window, selection);
    repaint(window);
    Preferences prefs;
    prefs.language = Language::English;
    LongShot shot(window, selection, prefs);
    const auto [automatic, undo] = open_capture(shot);
    for (int pos : {96, 192, 332, 408, 451, 512, 567}) {
        move_to(window, article, pos, selection);
        if (menus && pos == page.first) continue; // The next view confirms the two stopping panels.
        require(await([&] { return shot.viewport_position() == pos && IsWindowEnabled(automatic); }, 1800),
                "keep the full selection aligned when a bottom bar appears and disappears");
        if (pos == 512 && action == FooterAction::Close) {
            click_article(window);
            closed = true;
            repaint(window);
            break;
        }
    }
    if (undo_dismissal) {
        require(IsWindowEnabled(undo), "a confirmed step past the last banner has an undo action");
        SendMessageW(undo, BM_CLICK, 0, 0);
        require(await([&] { return shot.viewport_position() == 512; }, 1600), "return to the last view with a footer");
    }
    const auto result = pin(shot, article, selection);
    article.custom_frame = {};
    const auto expected = page.expected(undo_dismissal || closed ? 512 : 567, undo_dismissal);
    if (result.bounds() != expected.bounds() || !std::ranges::equal(result.pixels(), expected.pixels())) {
        const auto [count, changed] = pixel_difference(result, expected);
        std::fprintf(stderr, "Late footer menus=%d undo=%d closed=%d output=%dx%d expected=%dx%d "
                     "different=%d in [%d,%d,%d,%d]\n", menus, undo_dismissal, closed, result.width(),
                     result.height(), expected.width(), expected.height(), count, changed.left, changed.top,
                     changed.right, changed.bottom);
        throw std::runtime_error("export the whole article with the visible footer exactly once");
    }
    std::printf("Late footer %s %s: %d x %d, zero differing pixels\n", menus ? "with directories" : "alone",
                undo_dismissal ? "restored" : closed ? "closed" : "dismissed", result.width(), result.height());
}

enum class EdgeGesture { Fresh, Continuous, Repeated, Paused, Interrupted, BlankStart, BlankPeak };

void run_whole_rebound(HWND window, Article& article, Point corner, bool menus, bool early, bool split = false,
                       EdgeGesture gesture = EdgeGesture::Fresh) {
    constexpr int end = 512;
    scroll_fixture::LateFooterPage page{true, menus};
    std::fill(page.page.row(end + page.edge), page.page.row(end + page.h + 32), page.paper);
    article = {};
    article.position = 0;
    article.wheel = WheelPage::Smooth;
    article.scroll_end = end;
    if (split) {
        article.repeat_frame = early ? 1 : 3;
        article.repeat_ticks = early ? 6 : 1; // Cover a partial refresh lasting beyond the first edge check.
    } else if (gesture == EdgeGesture::Paused) {
        article.repeat_frame = 2;
        article.repeat_ticks = 4;
    } else if (gesture == EdgeGesture::BlankStart || gesture == EdgeGesture::BlankPeak) {
        article.repeat_frame = gesture == EdgeGesture::BlankStart ? 1 : 3;
        article.repeat_ticks = 1;
    }
    article.custom_frame = [&](int pos) {
        // The desktop read succeeds, but the target has cleared its surface
        // before painting the next viewport. Cover both sides of the peak.
        if ((gesture == EdgeGesture::BlankStart && pos == end + 8) ||
            (gesture == EdgeGesture::BlankPeak && pos == end + 32))
            return Image(width, height, 0xff737373);
        auto current = page.frame(pos, pos >= page.first);
        if (split && pos == (early ? 520 : 544)) {
            const auto next = page.frame(early ? 532 : 538, true);
            std::copy_n(next.row(0), (early ? 219 : 200) * width + 57, current.row(0));
        }
        return current;
    };
    const auto selection = Rect{0, 0, width, height}.offset(corner.x, corner.y);
    point_at_article(window, selection);
    repaint(window);
    Preferences prefs;
    prefs.language = Language::English;
    LongShot shot(window, selection, prefs);
    const auto automatic = open_capture(shot).first;
    for (int pos : {96, 192, 332, 408, end}) {
        move_to(window, article, pos, selection);
        if (menus && pos == page.first) continue;
        require(await([&] { return shot.viewport_position() == pos && IsWindowEnabled(automatic); }, 1800),
                "reach the last article position under the fixed footer");
    }
    // move_to has already pumped for 240 ms. Cover both a fresh wheel
    // gesture and another detent in the same 600 ms burst.
    if (gesture == EdgeGesture::Interrupted) {
        interrupt_scroll_samples = true;
        require(await([&] { return shot.capture_failed(); }, 1800), "report a sustained readback outage");
    } else pump(gesture == EdgeGesture::Continuous ? 140 : 440);
    const auto reached = [&] { return status_starts_with(shot.window(), L"End of page · "); };
    require(!reached(), "reaching the last position alone does not confirm a whole-window edge");
    article.rebound_enabled = true;
    const auto pushed_at = GetTickCount64();
    user_wheel(false, WHEEL_DELTA);
    require(await([&] { return article.position > end; }, 800), "the source stretches past the last paragraph");
    if (gesture == EdgeGesture::Interrupted) interrupt_scroll_samples = false;
    if (gesture == EdgeGesture::Paused) {
        // The first two frames advanced. Hold the second until the
        // sampler could mistake a temporary peak for a stable edge.
        require(await([&] { return article.rebound_frame == 2; }, 800), "reach the second stretch frame");
        pump(150);
        require(article.rebound_frame == 2, "deliver the extra wheel during the repaint pause");
        user_wheel(false, WHEEL_DELTA);
    } else if (gesture == EdgeGesture::Repeated) {
        // One more detent while the page is stretched must retain the
        // original edge. The intermediate peak is not another page.
        pump(120);
        user_wheel(false, WHEEL_DELTA);
    } else if (early) pump(145);
    else require(await(reached, 2200), "show the whole-window page edge after the viewport returns");
    const auto finish_at = GetTickCount64();
    const auto result = pin(shot, article, selection);
    article.custom_frame = {};
    const auto expected = page.expected(end, true);
    const bool settled = article.position == end && article.rebound_frame == rebound_offsets.size();
    const bool exact = result.bounds() == expected.bounds() && std::ranges::equal(result.pixels(), expected.pixels());
    if (!settled || !exact) {
        int first = 0;
        while (first < std::min(result.height(), expected.height()) && result.width() == expected.width() &&
               std::equal(result.row(first), result.row(first) + result.width(), expected.row(first))) ++first;
        std::printf("Whole rebound split=%d early=%d, source=%d frame=%zu aligned=%d height=%d expected=%d "
                    "first differing row=%d request=%llu wait=%llu ms\n",
                    split, early, article.position, article.rebound_frame, shot.viewport_position(), result.height(),
                    expected.height(), first, finish_at - pushed_at, GetTickCount64() - finish_at);
    }
    require(settled, "the whole-window export waits for the last rebound frame");
    require(exact, "no pull-past rows or duplicate menus in a whole-window export");
    const auto kind = split ? "split scan " : gesture == EdgeGesture::Continuous ? "continuous " :
                      gesture == EdgeGesture::Repeated ? "repeated " :
                      gesture == EdgeGesture::Paused ? "paused " :
                      gesture == EdgeGesture::BlankStart ? "blank start " :
                      gesture == EdgeGesture::BlankPeak ? "blank peak " :
                      gesture == EdgeGesture::Interrupted ? "interrupted " : "";
    std::printf("Whole rebound %s%s %s: %d x %d, zero differing pixels\n", kind, menus ? "with directories" : "alone",
                early ? "early export" : "settled", result.width(), result.height());
}

void run_scrollbar_rebound(HWND window, Article& article, Point corner, bool down, int mode) {
    const scroll_fixture::ReboundPage page{down, mode == 0 ? 96 : mode == 1 ? 144 : 192};
    const bool early = mode == 1, reverse = mode == 2;
    constexpr int extra = 12;
    constexpr std::array positions{0, 80, 160, 240, 320, 400, 480, page.end + extra, page.end};
    static_assert(page.w == width && page.h == height);
    article = {};
    article.position = 0;
    article.custom_frame = [&](int) {
        const int pos = positions.at(article.page_keys);
        return page.frame(pos, reverse && pos == page.end ? 8 : -1, 2);
    };
    const auto selection = Rect{0, 0, width, height}.offset(corner.x, corner.y);
    point_at_article(window, selection);
    repaint(window);
    Preferences prefs;
    prefs.language = Language::English;
    LongShot shot(window, selection, prefs);
    open_capture(shot);
    for (int i = 1; i < static_cast<int>(positions.size()); ++i) {
        page_key(window, article, down ? VK_NEXT : VK_HOME);
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        require(await([&] { return shot.viewport_position() == (down ? 1 : -1) * positions[i]; }, 1500),
                "reach each keyboard-driven position without wheel input");
    }
    const auto reached = [&] {
        return status_starts_with(shot.window(), down ? L"End of page · " : L"Top of page · ");
    };
    if (reverse) {
        pump(950);
        require(!reached(), "the scrollbar moved back, so this is a real reversal");
    } else if (!early) require(await(reached, 2000), "confirm a stationary thumb after the display settles");
    const auto output = pin(shot, article, selection);
    article.custom_frame = {};
    const auto offset = !down && reverse ? extra : 0;
    require(output.width() == width && output.height() == page.page.height() + (reverse ? extra : 0),
            "only discard the temporary blank edge when the thumb stayed at the end");
    for (int y = 0; y < page.page.height(); ++y)
        require(std::equal(output.row(y + offset) + 2, output.row(y + offset) + width - page.scaled(16),
                           page.page.row(y) + 2), "the keyboard rebound preserves every article pixel");
    std::printf("Scrollbar %s %s: %d x %d, zero differing article pixels\n", down ? "bottom" : "top",
                early ? "early export" : reverse ? "real reversal" : "settled", output.width(), output.height());
}

void run_reflow(HWND window, Article& article, Point origin, bool short_band) {
    const scroll_fixture::ReflowPage page;
    const int sign = short_band ? 1 : -1, start = short_band ? 0 : 1500;
    const auto crop = page.selection(short_band ? 84 : 388);
    const auto region = crop.offset(origin.x + 16, origin.y);
    bool wrapped = false;
    article = {};
    article.position = start;
    article.custom_scroll_end = 1500;
    article.custom_frame = [&](int offset) {
        Image image(width, height, 0xff526070);
        const auto view = page.frame(offset, wrapped);
        for (int y = 0; y < height; ++y) std::copy_n(view.row(y), page.width, image.row(y) + 16);
        return image;
    };
    point_at_article(window, region);
    repaint(window);
    Preferences prefs;
    prefs.language = Language::English;
    LongShot shot(window, region, prefs);
    const auto automatic = open_capture(shot).first;
    const auto advance = [&](int distance) {
        move_to(window, article, start + sign * distance, region);
        require(await([&] { return shot.viewport_position() == distance * sign; }, 1800),
                "the page and preview remain aligned across a track change");
    };
    for (int step = 80; step <= 400; step += 80) advance(step);
    wrapped = true;
    repaint(window);
    require(IsWindowEnabled(automatic) && shot.viewport_position() == sign * 400, "keep Auto enabled after wrapping");
    for (int step : {470, 482, 532}) advance(step);
    const auto result = pin(shot, article, region);
    article.custom_frame = {};
    const auto expected = page.expected(start, sign, crop);
    require(result.bounds() == expected.bounds() && std::ranges::equal(result.pixels(), expected.pixels()),
            "the previous text and every added row survive a reflow");
    std::printf("%d px reflow %s: %d x %d, zero differing pixels\n", crop.height(),
                short_band ? "down" : "up", result.width(), result.height());
}

void run_idle_recovery(HWND window, Article& article, Point corner) {
    article = {};
    article.position = 0;
    const Rect local{12, 238, width - 12, 322};
    const auto region = local.offset(corner.x, corner.y);
    point_at_article(window);
    repaint(window);
    Preferences prefs;
    prefs.language = Language::English;
    LongShot shot(window, region, prefs);
    const auto [automatic, undo] = open_capture(shot);
    page_key(window, article, VK_NEXT);
    require(await([&] { return IsWindowEnabled(undo) && article.position == 40; }, 1500), "Page Down extends the selection");
    move_to(window, article, 950);
    const auto paused = [&] { return !IsWindowEnabled(automatic) && status_starts_with(shot.window(), L"Paused. Scroll up"); };
    require(await(paused, 1500), "a large jump loses overlap");
    require(await([&] { return shot.waiting_for_input(); }, 2800), "pause screen readback after a lost jump");
    INPUT hover{};
    hover.type = INPUT_MOUSE;
    hover.mi.dwFlags = MOUSEEVENTF_MOVE;
    hover.mi.dx = 2;
    require(SendInput(1, &hover, sizeof(INPUT)) == 1, "hover over the restored page");
    article.position = 0; // The page returns by itself, after keyboard and wheel activity has expired.
    repaint(window);
    require(shot.waiting_for_input() && paused(), "idle redraw and plain mouse motion leave capture asleep");
    page_key(window, article, VK_HOME); // Already at the beginning, so the control does not repaint.
    require(await([&] { return status_starts_with(shot.window(), L"Aligned again"); }, 1500), "a navigation key confirms the restored pixels");
    const auto actual = pin(shot, article, region);
    const auto expected = article.pixels.crop({local.left, local.top, local.right, local.bottom + 40});
    require(actual.bounds() == expected.bounds() && std::equal(expected.pixels().begin(), expected.pixels().end(), actual.pixels().begin()),
            "an idle return after genuine loss preserves every exported pixel");
    std::puts("Page Down, lost overlap, idle return, hover and Home with no repaint: zero differing pixels");
}

void run_repeated_band(HWND window, Article& article, Point corner) {
    article = {};
    article.position = 0;
    constexpr Rect crop{12, 238, width - 12, 322};
    constexpr int first = 88, drift = 32, last = 184;
    // Return from a jump to a visually identical band, 32 pixels farther down.
    std::fill(article.pixels.row(crop.top + first), article.pixels.row(crop.bottom + first + drift), 0xfff7f4e8u);
    const auto region = crop.offset(corner.x, corner.y);
    point_at_article(window, region);
    repaint(window);
    Preferences prefs;
    prefs.language = Language::English;
    LongShot shot(window, region, prefs);
    const auto automatic = open_capture(shot).first;
    move_to(window, article, first, region);
    require(await([&] { return shot.viewport_position() == first; }, 1800), "align before a jump across whitespace");
    move_to(window, article, 950, region);
    require(await([&] { return !IsWindowEnabled(automatic); }, 1800), "lose the narrow band after a jump");
    move_to(window, article, first + drift, region);
    const auto returned = GetTickCount64();
    require(await([&] { return shot.sampled_after(returned); }, 1800) && !IsWindowEnabled(automatic),
            "an identical blank band alone does not confirm a return");
    move_to(window, article, last, region);
    require(await([&] { return shot.viewport_position() == last && IsWindowEnabled(automatic); }, 1800),
            "use the last verified article to recover the displacement");
    const auto result = pin(shot, article, region);
    const auto expected = article.pixels.crop({crop.left, crop.top, crop.right, crop.bottom + last});
    require(result.bounds() == expected.bounds() && std::ranges::equal(result.pixels(), expected.pixels()),
            "keep the entire blank band in the exported page");
    std::printf("Return through whitespace: %d x %d, zero differing pixels\n", result.width(), result.height());
}

void run_idle_resume(HWND window, Article& article, Point corner) {
    article = {};
    article.position = 0;
    const Rect local{12, 238, width - 12, 322};
    const auto region = local.offset(corner.x, corner.y);
    point_at_article(window);
    repaint(window);
    Preferences prefs;
    prefs.language = Language::English;
    LongShot shot(window, region, prefs);
    const auto undo = open_capture(shot).second;
    const auto waiting_at = [&](int position) {
        return await([&] { return shot.viewport_position() == position && shot.waiting_for_input(); }, 3200);
    };
    move_to(window, article, 48);
    require(waiting_at(48), "suspend readback after the manual wheel settles");
    article.position = 88;
    repaint(window);
    require(shot.waiting_for_input() && shot.viewport_position() == 48, "an idle repaint does not wake the worker");
    click_article(window);
    require(await([&] { return shot.viewport_position() == 88; }, 1800), "a click rechecks the visible pixels");
    require(waiting_at(88), "return to sleep after a click");
    move_to(window, article, 132);
    require(waiting_at(132), "a wheel wakes capture and records the complete new strip");
    SendMessageW(undo, BM_CLICK, 0, 0);
    require(waiting_at(88), "undo wakes the sampler and preserves the restored position");
    const auto result = pin(shot, article, region);
    const auto expected = article.pixels.crop({local.left, local.top, local.right, local.bottom + 88});
    require(result.bounds() == expected.bounds() &&
            std::equal(result.pixels().begin(), result.pixels().end(), expected.pixels().begin()),
            "pinning a sleeping capture exports the verified strips without reappending an undone view");
    std::puts("Idle readback, click, wheel, undo and pin: zero differing pixels");
}

void run_sticky_directory(HWND window, Article& article, Point corner, bool button) {
    const scroll_fixture::StickyDirectoryPage page(button);
    article = {};
    article.sticky = &page;
    struct Reset { Article& article; ~Reset() { article.sticky = nullptr; } } reset{article};
    article.position = 0;
    require(SetWindowPos(window, nullptr, corner.x, corner.y, page.width, page.height, SWP_NOZORDER | SWP_NOACTIVATE),
            "size the fixture to the document viewport");
    repaint(window);
    const Rect selected{corner.x, corner.y, corner.x + page.width, corner.y + page.height};
    Preferences prefs;
    prefs.language = Language::English;
    LongShot shot(window, selected, prefs);
    open_capture(shot);
    const int end = page.length - page.height;
    for (int offset = 41; offset < end; offset += 41) move_to(window, article, offset);
    move_to(window, article, end);
    const auto actual = pin(shot, article, selected);
    const auto expected = page.expected();
    require(actual.bounds() == expected.bounds() && std::equal(expected.pixels().begin(), expected.pixels().end(), actual.pixels().begin()),
            "the late-sticking directory retains its final lines in the actual pin");
    std::printf("Two sidebars%s, right directory sticks after %d px: %d x %d pin, zero differing pixels\n",
                button ? " and a floating button" : "", page.header, page.width, page.length);
}

template<class Page>
void run_directory_steps(HWND window, Article& article, Point corner, const Page& page, const char* label,
                         Rect crop = {0, 0, Page::width, Page::height},
                         std::optional<scroll_fixture::SplitRefresh> split = {}) {
    article = {};
    article.custom_frame = [&page, &split](int offset) {
        return split && offset == split->position ? split->frame(page) : page.frame(offset);
    };
    article.custom_scroll_end = page.end;
    struct Reset { Article& article; ~Reset() { article.custom_frame = {}; } } reset{article};
    article.position = page.start;
    require(SetWindowPos(window, nullptr, corner.x, corner.y, page.width, page.height, SWP_NOZORDER | SWP_NOACTIVATE),
            "size the fixture for the directory test");
    repaint(window);
    const auto selected = crop.offset(corner.x, corner.y);
    Preferences prefs;
    prefs.language = Language::English;
    LongShot shot(window, selected, prefs);
    const auto undo = open_capture(shot).second;
    for (int offset : page.offsets) {
        if (offset == article.position) continue;
        if constexpr (requires { page.undo_before_last; }) {
            if (offset == page.end && page.undo_before_last) {
                SendMessageW(undo, BM_CLICK, 0, 0);
                require(await([&] { return shot.viewport_position() == page.settled && shot.waiting_for_input(); }, 3500),
                        "restore the confirmed directory and wait for a new wheel gesture");
            }
        }
        move_to(window, article, offset, selected);
        if (split && offset == split->position) {
            // Keep the partial frame through several composition cycles.
            // Complete it without another wheel event.
            pump(300);
            require(shot.viewport_position() == split->previous - page.start,
                    "a partially updated article must retain the confirmed position");
            split.reset();
            repaint(window);
        }
        if constexpr (requires { page.expects_pause(offset); }) {
            if (page.expects_pause(offset)) {
                // Two successive unresolved views can show the same label.
                // Wait until this specific repaint has reached the sampler.
                const auto painted = GetTickCount64();
                require(await([&] { return shot.sampled_after(painted) && status_starts_with(shot.window(), L"Paused."); }, 2500) &&
                        shot.viewport_position() == page.before, "defer a sidebar through its first partial step");
                continue;
            }
        }
        // The source painting is independent of capture and the preview.
        // Fast turns and short selections leave too little overlap to skip a frame.
        if (!await([&] { return shot.viewport_position() == offset - page.start; }, 2500)) {
            std::printf("%s: source %d, aligned %d, expected %d\n", label, article.position,
                        shot.viewport_position(), offset - page.start);
            require(false, "each directory step must reach the preview before the next wheel input");
        }
    }
    if constexpr (requires { page.undo_positions; }) {
        for (int previous : page.undo_positions) {
            SendMessageW(undo, BM_CLICK, 0, 0);
            require(await([&] { return shot.viewport_position() == previous && shot.waiting_for_input(); }, 3500),
                    "restore the fixed menu without scrolling the source window");
        }
        for (int next : {page.undo_positions.front(), page.end}) {
            move_to(window, article, next, selected);
            require(await([&] { return shot.viewport_position() == next; }, 2500),
                    "continue after two undos across a fading toolbar");
        }
    }
    const auto actual = pin(shot, article, selected);
    const auto expected = page.expected(0, page.end);
    require(actual.bounds() == expected.bounds(), "the pinned result spans the entire document");
    const auto [count, bounds] = pixel_difference(actual, expected);
    if (count) {
        std::fprintf(stderr, "%s: %d differing pixels in [%d,%d,%d,%d)\n",
                     label, count, bounds.left, bounds.top, bounds.right, bounds.bottom);
        throw std::runtime_error("the pinned result contains every expected article and directory pixel");
    }
    std::printf("%s: %d x %d pin, zero differing pixels\n", label, actual.width(), actual.height());
}

void run_split_page(HWND window, Article& article, Point origin, bool horizontal, bool reconnect, bool multiple,
                    bool skip_refresh = false) {
    constexpr int cross = 220, along = 260;
    const int end = multiple ? 1400 : 780;
    const Rect box = horizontal ? Rect{30, 170, 290, 390} : Rect{50, 150, 270, 410};
    const auto selected = box.offset(origin.x, origin.y);
    article = {};
    article.position = 0;
    article.horizontal = horizontal;
    article.custom_scroll_end = end;
    article.pixels = scroll_fixture::article(cross, end + along, 3401);
    // A viewport between two opaque rails leaves no extra rows for a fast jump.
    article.custom_frame = [&article, horizontal, box](int pos) {
        Image frame(width, height, 0xff405762);
        auto view = article.pixels.crop({0, pos, cross, pos + along});
        if (horizontal) view = transpose(view);
        for (int y = 0; y < view.height(); ++y) std::copy_n(view.row(y), view.width(), frame.row(box.top + y) + box.left);
        return frame;
    };
    repaint(window);
    point_at_article(window);
    Preferences prefs;
    prefs.language = horizontal ? Language::Chinese : Language::English;
    LongShot shot(window, selected, prefs);
    const auto [automatic, undo] = open_capture(shot, horizontal);
    if (horizontal) {
        const auto axis = FindWindowExW(shot.window(), nullptr, L"BUTTON", L"纵向");
        require(axis != nullptr, "find the axis button for a horizontal split");
        SendMessageW(axis, BM_CLICK, 0, 0);
        require(await([&] { return IsWindowEnabled(automatic); }, 4000), "sample the horizontal split viewport");
    }
    const auto split = [&] { return status_starts_with(shot.window(), horizontal ? L"中间缺一段" : L"Gap in capture"); };
    for (int pos : {80, 160, 500, 570}) move_to(window, article, pos);
    require(!split(), "one unplaced movement does not split the page");
    if (!skip_refresh) move_to(window, article, 670);
    move_to(window, article, 780);
    require(await(split, 1800) && IsWindowEnabled(undo), "report a verified gap and allow undo");
    const auto two = [&] { return status_starts_with(shot.window(), horizontal ? L"中间缺 2 段" : L"2 gaps in capture"); };
    if (multiple) {
        for (int pos : {1120, 1190, 1290, 1400})
            if (!skip_refresh || pos != 1290) move_to(window, article, pos);
        require(await(two, 1800), "announce both gaps through the native status label");
    }
    if (reconnect) {
        if (multiple) {
            move_to(window, article, horizontal ? 330 : 950);
            require(await(split, 1800), "filling one gap leaves the other one visible");
        } else {
            move_to(window, article, 160);
            require(split(), "keep the far section after a revisit");
        }
        move_to(window, article, multiple && horizontal ? 950 : 330);
        require(await([&] { return !two() && !split() && IsWindowEnabled(automatic); }, 1800), "fill the remaining gap");
    }
    auto actual = pin(shot, article, selected);
    if (horizontal) actual = transpose(actual);
    const int missing = reconnect ? 0 : (multiple ? 156 : 78);
    require(actual.height() == end + along - missing && actual.width() == cross, "pin the correct length including all dividers");
    for (int y = 0; y < actual.height(); ++y) {
        const auto row = actual.row(y);
        if (!reconnect && (y == 420 || y == 421 || y == 962 || y == 963)) {
            require(std::all_of(row, row + cross, [](auto p) { return p == 0xff808080u; }), "pin two separator pixels");
        } else {
            const int skipped = y > 963 ? 156 : y > 421 ? 78 : 0;
            const auto expected = article.pixels.row(y + (reconnect ? 0 : skipped));
            require(std::equal(row, row + cross, expected), "pin the original article without a repeated row or capture hint");
        }
    }
    std::printf("%s %s%s: %d pixels along axis, zero differing pixels\n", horizontal ? "Horizontal" : "Vertical",
                reconnect ? "rejoined" : "split", skip_refresh ? " skipped refresh" : "", actual.height());
}

void run_late_side(HWND window, Article& article, Point origin, int prior, int tile_shift = 0) {
    constexpr Rect crop{16, 150, 304, 370};
    const Rect selected = crop.offset(origin.x, origin.y);
    article = {};
    article.wheel = WheelPage::Keyboard;
    article.horizontal = true;
    article.scroll_end = 391;
    article.position = 0;
    article.pixels = transpose(scroll_fixture::article(height, width + article.scroll_end, 9876));
    bool partial = !tile_shift;
    article.custom_frame = [&](int x) {
        auto image = article.pixels.crop({x, 0, x + width, height});
        // Present the 311-pixel position with its bottom four rows at
        // 296. Hold the incomplete frame across several compositor reads.
        if (partial && x == 311) for (int y = crop.bottom - 4; y < crop.bottom; ++y)
            std::copy_n(article.pixels.row(y) + 296 + crop.left, crop.width(), image.row(y) + crop.left);
        if (tile_shift && x == 260) for (int y = crop.top + 180; y < crop.top + 198; ++y)
            std::copy_n(article.pixels.row(y) + x + tile_shift + crop.right - 9, 9, image.row(y) + crop.right - 9);
        return image;
    };
    repaint(window);
    point_at_article(window, selected);
    Preferences prefs;
    prefs.language = Language::English;
    LongShot shot(window, selected, prefs);
    const auto automatic = open_capture(shot).first;
    const auto axis = FindWindowExW(shot.window(), nullptr, L"BUTTON", L"Vertical");
    require(axis != nullptr, "switch to horizontal before the delayed side update");
    SendMessageW(axis, BM_CLICK, 0, 0);
    require(await([&] { return IsWindowEnabled(automatic); }, 4000), "lock the first horizontal viewport");
    const auto aligned = [&](int pos) {
        return await([&] { return shot.viewport_position() == pos; }, 1800);
    };
    for (int pos : {84, 164, prior}) {
        move_to(window, article, pos, selected);
        require(aligned(pos), "use the verified article before the split repaint");
    }
    if (tile_shift) {
        for (int pos : {260, 275, 311}) {
            move_to(window, article, pos, selected);
            require(aligned(pos), "observe the small tile followed by two complete article views");
        }
    } else {
        move_to(window, article, 311, selected);
        require(shot.viewport_position() == prior, "a persistent split must not overwrite the last aligned viewport");
        partial = false;
        repaint(window);
    }
    require(aligned(311), "the late side completes the same step without another wheel");
    for (int pos : {341, 371, 391}) {
        move_to(window, article, pos, selected);
        require(aligned(pos), "continue past the delayed border");
    }
    page_key(window, article, VK_PRIOR);
    require(article.position == 211 && aligned(211), "revisit the original rows with Page Up");
    move_to(window, article, 187, selected);
    require(aligned(187), "resume in the keyboard direction");
    const auto output = pin(shot, article, selected);
    article.custom_frame = {};
    const auto expected = article.pixels.crop({crop.left, crop.top, crop.right + 391, crop.bottom});
    require(output.bounds() == expected.bounds() && std::ranges::equal(output.pixels(), expected.pixels()),
            "a late side and a keyboard reversal must preserve every article pixel");
    if (tile_shift) std::printf("Partial tile %+d: %d x %d, zero differing pixels\n", tile_shift, output.width(), output.height());
    else std::printf("Delayed side %d -> 296 / 311: %d x %d, zero differing pixels\n", prior, output.width(), output.height());
}

void run_column_end(HWND window, Article& article, Point origin, bool left, bool automatic) {
    constexpr int rail = 32, right_rail = 36, travel = 160, body = width - rail - right_rail;
    constexpr Rect strip{118, 150, 202, 370};
    const Rect selected = strip.offset(origin.x, origin.y);
    article = {};
    article.horizontal = true;
    article.wheel = WheelPage::Smooth;
    article.scroll_end = travel;
    article.position = left ? travel : 0;
    article.pixels = Image(body + travel, height);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < article.pixels.width(); ++x)
            article.pixels.row(y)[x] = 0xff000000u | ((0xbb7c32u + x * 2677u + y * 5531u) & 0xffffffu);
    article.custom_frame = [&article](int x) {
        Image frame(width, height, 0xff526070);
        for (int y = 0; y < height; ++y)
            std::copy_n(article.pixels.row(y) + x, body, frame.row(y) + rail);
        return frame;
    };
    repaint(window);
    point_at_article(window);
    Preferences prefs;
    prefs.language = left ? Language::Chinese : Language::English;
    LongShot shot(window, selected, prefs);
    const auto [auto_button, undo] = open_capture(shot, left);
    const auto axis = FindWindowExW(shot.window(), nullptr, L"BUTTON", left ? L"纵向" : L"Vertical");
    require(axis != nullptr, "switch to horizontal capture");
    SendMessageW(axis, BM_CLICK, 0, 0);
    require(await([&] { return IsWindowEnabled(auto_button); }, 4000), "sample the first horizontal band");
    const auto reached = [&] { return status_starts_with(shot.window(), left ? L"已滚动到最左侧 · " : L"Right edge · "); };
    move_to(window, article, left ? travel - 112 : 112);
    require(await([&] { return IsWindowEnabled(undo); }, 1500), "bridge a jump wider than the 84-pixel crop");
    const auto started = GetTickCount64();
    if (automatic) {
        SendMessageW(auto_button, BM_CLICK, 0, 0);
    } else {
        move_to(window, article, left ? 0 : travel);
        pump(440);
        require(!reached(), "reaching the last column alone keeps the crop");
        user_wheel(true, left ? -WHEEL_DELTA : WHEEL_DELTA);
    }
    const bool confirmed = await(reached, automatic ? 10000 : 2000);
    const int goal = left ? 0 : travel;
    if (automatic || !confirmed || article.position != goal) {
        std::printf("Column %s: source %d/%d, aligned %d, reverse %d, partial %d, whole %d, confirmed %d, %llu ms\n",
                    left ? "left" : "right", article.position, goal, shot.viewport_position(), article.reverse,
                    article.partial, article.full, confirmed, GetTickCount64() - started);
    }
    require(confirmed && article.position == goal, "confirm the correct horizontal page edge");
    const auto result = pin(shot, article, selected);
    const auto expected = article.pixels.crop({left ? 0 : strip.left - rail, strip.top,
        left ? travel + strip.right - rail : body + travel, strip.bottom});
    require(result.bounds() == expected.bounds() &&
            std::equal(result.pixels().begin(), result.pixels().end(), expected.pixels().begin()),
            "the pin contains the verified outer columns without either fixed rail");
    std::printf("%s %s edge, 112 px first jump: %d x %d, zero differing pixels\n",
                automatic ? "Automatic" : "Manual", left ? "left" : "right", result.width(), result.height());
}

void verify_keyboard_takeover(LongShot& shot, HWND window, Article& article, HWND automatic, Point landing) {
    const auto manual = [&] { return FindWindowExW(shot.window(), nullptr, L"BUTTON", L"Auto scroll") == automatic; };
    require(await([&] { return article.position == article.scroll_end && shot.viewport_position() == article.scroll_end; }, 12000)
            && !manual(), "arm keyboard takeover after verified forward progress");
    page_key(window, article, VK_PRIOR);
    if (!await([&] { return manual() && shot.viewport_position() == article.position; }, 1300)) {
        std::printf("Page Up %s: manual %d, position %d/%d, aligned %d, partial %d, whole %d, reverse %d\n",
                    article.horizontal ? "horizontal" : "vertical", manual(), article.position, article.scroll_end,
                    shot.viewport_position(), article.partial, article.full, article.reverse);
        throw std::runtime_error("a keyboard reversal returns control before automatic end detection");
    }
    const int stopped = article.position, count = article.partial + article.full;
    pump(450);
    require(stopped < article.scroll_end && stopped == article.position && !article.reverse &&
            article.partial + article.full == count && screen_cursor() == landing,
            "Page Up stops automatic input and leaves the pointer on the article");
    SendMessageW(automatic, BM_CLICK, 0, 0);
    require(await([&] { return article.reverse && article.position < stopped; }, 1800) &&
            article.partial + article.full == count + article.reverse,
            "the next Auto starts in the keyboard direction");
    SendMessageW(automatic, BM_CLICK, 0, 0);
    require(manual(), "pause the restarted session");
}

void verify_takeover(LongShot& shot, Article& article, HWND automatic) {
    const auto manual = [&] { return FindWindowExW(shot.window(), nullptr, L"BUTTON", L"Auto scroll") == automatic; };
    const auto restart = [&](const char* gesture) {
        const int before = article.position;
        require(before < article.scroll_end, "the test article has room to resume after the manual wheel");
        require(await([&] { return shot.viewport_position() == before; }, 2200),
                "the last manual wheel reaches the preview before restarting Auto");
        SendMessageW(automatic, BM_CLICK, 0, 0);
        if (!await([&] { return !manual() && article.position > before; }, 1800)) {
            std::printf("Restart %s after %s: manual %d, position %d to %d/%d, aligned %d, partial %d, whole %d, reverse %d, waiting %d\n",
                        article.horizontal ? "horizontal" : "vertical", gesture, manual(), before, article.position, article.scroll_end,
                        shot.viewport_position(), article.partial, article.full, article.reverse,
                        status_starts_with(shot.window(), L"Activate the original window"));
            throw std::runtime_error("restart in the measured direction while there is still room to scroll");
        }
    };
    user_wheel(!article.horizontal, -WHEEL_DELTA);
    require(await([&] { return article.wrong_axis == 1 && manual(); }, 1000),
            "a cross-axis wheel reaches the original window and stops automatic input");
    restart("cross-axis");
    const int before = article.position;
    require(before + 24 < article.scroll_end, "leave room for forward manual motion and a subsequent restart");
    user_wheel(article.horizontal, 24);
    require(await([&] { return article.position >= before + 24 && manual(); }, 1000),
            "a forward manual wheel also takes over and moves the source");
    restart("forward");
    require(await([&] { return article.position == article.scroll_end; }, 12000), "reach a stable viewport before takeover");
    require(await([&] { return shot.viewport_position() == article.scroll_end; }, 1200),
            "the preview reaches the same position as the source before takeover");
    require(FindWindowExW(shot.window(), nullptr, L"BUTTON", L"Pause") == automatic, "roll back before Auto finishes at the page end");
    const int reverse = article.reverse;
    constexpr int back_delta = -60;
    user_wheel(article.horizontal, back_delta);
    // Windows can coalesce an already queued forward wheel into the manual back wheel.
    const bool took_over = await([&] {
        return manual() && article.reverse == reverse + 1 && article.position < article.scroll_end &&
               article.position >= article.scroll_end + back_delta;
    }, 1400);
    if (!took_over)
        std::printf("Takeover %s: manual %d, reverse %d to %d, position %d/%d, aligned %d\n",
                    article.horizontal ? "horizontal" : "vertical", manual(), reverse, article.reverse,
                    article.position, article.scroll_end, shot.viewport_position());
    require(took_over, "the back gesture reaches the original window and returns Auto to manual");
    const int stopped_position = article.position;
    const int at_stop = article.partial + article.full;
    pump(1650);
    require(article.partial + article.full == at_stop && article.position == stopped_position, "no automatic input after takeover");
    constexpr int manual_delta = 20;
    user_wheel(article.horizontal, manual_delta);
    const int expected_position = std::min(article.scroll_end, stopped_position + manual_delta);
    require(await([&] { return article.position == expected_position; }, 750), "manual scrolling continues in the same capture");
    require(await([&] { return shot.waiting_for_input() && shot.viewport_position() == expected_position; }, 3000),
            "manual motion settles before Auto wakes the sampler");
    SendMessageW(automatic, BM_CLICK, 0, 0);
    require(FindWindowExW(shot.window(), nullptr, L"BUTTON", L"Pause") == automatic, "can restart Auto and export while it is running");
}

void wait_for_page_end(LongShot& shot, const Article& article, int origin) {
    const auto start = GetTickCount64();
    auto progressed = start;
    ULONGLONG aligned_at = 0;
    int furthest = shot.viewport_position();
    bool confirmed = false;
    for (;;) {
        confirmed = status_starts_with(shot.window(), L"End of page") ||
            (article.horizontal && status_starts_with(shot.window(), L"Right edge"));
        if (confirmed) break;
        const auto now = GetTickCount64();
        if (shot.viewport_position() > furthest) {
            furthest = shot.viewport_position();
            progressed = now;
        }
        const bool recovered = article.wheel == WheelPage::PageJump && article.reverse && !article.awaiting_reverse;
        const bool advancing = now - start < 16000 || (recovered && now - start < 28000 && now - progressed < 4000);
        // The last two no-motion probes still need input delivery, a frame and
        // a UI update each. Start one bounded allowance only if BOTH the page
        // and the stitcher reached the exact final row within the travel budget.
        const bool aligned = article.position == article.scroll_end && shot.viewport_position() == article.scroll_end - origin;
        if (!aligned_at && aligned && advancing) aligned_at = now;
        if (!advancing && !(aligned && aligned_at && now - aligned_at < 7000)) break;
        pump(12);
    }
    const auto finished = GetTickCount64();
    std::printf("Page wait: position %d/%d, aligned %d, reverse %d, partial %d, whole %d, awaiting return %d, "
                "confirmed %d, aligned at %llu ms, total %llu ms\n",
                article.position, article.scroll_end, shot.viewport_position(), article.reverse, article.partial,
                article.full, article.awaiting_reverse, confirmed, aligned_at ? aligned_at - start : 0, finished - start);
    require(confirmed, "stop at the end of the test page");
}

void run_automatic(HWND window, Article& article, Point corner, WheelPage wheel, bool horizontal, bool remembered = false) {
    const char* scenario = "pointer pause";
    if (wheel == WheelPage::PageJump) scenario = "recovered page jump";
    if (wheel == WheelPage::Detents) scenario = "whole-detent control";
    if (wheel == WheelPage::Takeover) scenario = "manual takeover";
    if (wheel == WheelPage::Keyboard) scenario = "keyboard takeover";
    if (wheel == WheelPage::Split) scenario = "split view";
    if (wheel == WheelPage::Inverted) scenario = remembered ? "remembered direction" : "inverted control";
    const auto started = GetTickCount64();
    std::printf("Start %s %s\n", horizontal ? "horizontal" : "vertical", scenario);
    article = {};
    article.wheel = wheel;
    article.horizontal = horizontal;
    // Two separate Auto starts may each send a whole detent before
    // the next manual gesture. Both restarts need room to advance.
    article.scroll_end = wheel == WheelPage::PageJump ? 814 : wheel == WheelPage::Takeover ? 480 : 391;
    const int start = wheel == WheelPage::Inverted && !remembered ? 132 : 0;
    article.lowest = article.position = start;
    article.pixels = article.horizontal ? transpose(scroll_fixture::article(height, width + article.scroll_end, 9876))
                                        : scroll_fixture::article(width, height + article.scroll_end, 9876);
    constexpr Rect local{16, 150, width - 16, 370};
    const auto region = local.offset(corner.x, corner.y);
    const auto inside = handle_point(region, Handle::None);
    require(SetCursorPos(inside.x, inside.y) && WindowFromPoint({inside.x, inside.y}) == window, "target the wheel test window");
    if (GetForegroundWindow() != window) SetForegroundWindow(window);
    if (GetForegroundWindow() != window) {
        INPUT click[2]{};
        click[0].type = click[1].type = INPUT_MOUSE;
        click[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
        click[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
        require(SendInput(2, click, sizeof(INPUT)) == 2 && await([&] { return GetForegroundWindow() == window; }, 1000),
                "activate the wheel test window");
    }
    repaint(window);
    Preferences prefs;
    prefs.language = Language::English;
    LongShot shot(window, region, prefs);
    const auto automatic = open_capture(shot).first;
    if (article.horizontal) {
        const auto axis = FindWindowExW(shot.window(), nullptr, L"BUTTON", L"Vertical");
        require(axis != nullptr, "find the axis switch");
        SendMessageW(axis, BM_CLICK, 0, 0);
        require(await([&] { return IsWindowEnabled(automatic); }, 4000), "wait for the first horizontal frame");
    }
    const bool split = wheel == WheelPage::Split;
    const bool click_toolbar = wheel == WheelPage::Smooth || wheel == WheelPage::Takeover || wheel == WheelPage::Keyboard || split || remembered;
    Point original{};
    const auto targets = auto_scroll_targets(region, {}, GetDpiForWindow(window));
    const auto landing = targets.points.front();
    if (click_toolbar) {
        RECT button{};
        require(GetWindowRect(automatic, &button), "locate the Auto button for an actual click");
        original = {(button.left + button.right) / 2, (button.top + button.bottom) / 2};
        require(SetCursorPos(original.x, original.y) && WindowFromPoint({original.x, original.y}) == automatic,
                "put the pointer over the native Auto button");
        INPUT click[2]{};
        click[0].type = click[1].type = INPUT_MOUSE;
        click[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
        click[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
        require(SendInput(2, click, sizeof(INPUT)) == 2 && await([&] { return screen_cursor() == landing; }, 1000),
                "one toolbar click parks the pointer inside the original source");
    } else {
        SendMessageW(automatic, BM_CLICK, 0, 0);
        require(screen_cursor() == inside, "preserve a pointer already inside the source");
    }
    if (!await([&] { return article.position != start; }, 4000)) {
        const auto cursor = screen_cursor();
        const auto focus = GetAncestor(GetForegroundWindow(), GA_ROOT);
        std::printf("No motion: target foreground %d, controls foreground %d, pointer inside %d, hit target %d, "
                    "waiting %d, active %d, partial %d, whole %d, wrong axis %d\n", focus == window, focus == shot.window(),
                    region.contains(cursor), GetAncestor(WindowFromPoint({cursor.x, cursor.y}), GA_ROOT) == window,
                    status_starts_with(shot.window(), L"Activate the original window"), status_starts_with(shot.window(), L"Auto-scrolling"),
                    article.partial, article.full, article.wrong_axis);
        throw std::runtime_error("auto-scroll sends wheel input to the selected window");
    }
    if (wheel == WheelPage::Smooth) {
        require(SetCursorPos(inside.x, region.top - 15), "move the pointer outside the selection");
        require(await([&] { return status_starts_with(shot.window(), L"Activate the original window"); }, 1000), "show waiting while pointer is outside");
        const int at_pause = article.partial + article.full;
        pump(1650);
        require(at_pause == article.partial + article.full, "no wheel input while the pointer is outside");
        shot.focus_controls();
        require(GetForegroundWindow() == shot.window(), "focus the capture toolbar while the source is paused");
        require(SetCursorPos(inside.x, inside.y), "return the pointer to the selection");
        pump(400);
        require(at_pause == article.partial + article.full && GetForegroundWindow() == shot.window(),
                "an unfocused source neither receives wheel events nor steals focus back");
        require(SetForegroundWindow(window), "explicitly reactivate the source after using the toolbar");
        require(SetCursorPos(landing.x, landing.y), "manually return to the earlier parking spot");
    }
    if (wheel == WheelPage::PageJump) {
        require(await([&] { return status_starts_with(shot.window(), L"Finding the last aligned area"); }, 4000), "show automatic overlap recovery");
        require(IsWindowEnabled(automatic), "pause remains available during recovery");
    }
    if (split) {
        require(targets.count == 3 && screen_cursor() == targets.points[2] &&
                    article.still_pane_detents[0] && article.still_pane_detents[1],
                "try the center and left panes before scrolling the right pane");
    }
    if (wheel == WheelPage::Keyboard) {
        verify_keyboard_takeover(shot, window, article, automatic, landing);
    } else if (wheel == WheelPage::Takeover) {
        verify_takeover(shot, article, automatic);
        require(screen_cursor() == landing, "leave the parked pointer with the source when the user takes over");
    } else {
        wait_for_page_end(shot, article, start);
        if (remembered || split) require(screen_cursor() == original, "return an untouched pointer to the Auto button at page end");
        if (wheel == WheelPage::Smooth) require(screen_cursor() == landing, "leaving and returning to the landing point gives the pointer to the user");
        require(article.position == article.scroll_end && !article.wrong_axis && article.partial > 0, "reach the actual document end on the requested axis");
        if (wheel == WheelPage::Inverted) {
            require(article.reverse > 0 && (remembered || article.lowest < start), "verify inverted direction by following a prepend through to the end");
            if (remembered && article.reverse != article.partial + article.full)
                std::printf("Remembered %s: first=%d, positive after %d events at %d, %d reverse of %d, aligned=%d\n",
                            horizontal ? "horizontal" : "vertical", article.first_request, article.first_positive_at,
                            article.positive_position, article.reverse, article.partial + article.full, shot.viewport_position());
            if (remembered) require(article.reverse == article.partial + article.full, "use the confirmed direction from the first wheel of the new capture");
        } else {
            require(wheel != WheelPage::Detents || article.full > 1, "retry a control that only accepts whole detents");
            require(wheel == WheelPage::PageJump ? article.reverse > 0 && !article.awaiting_reverse : article.reverse == 0,
                    "reverse wheel input only when the viewport genuinely lost overlap");
        }
    }
    if (wheel == WheelPage::PageJump) {
        // A popover covers the known last viewport after Auto has stopped. Dismissing it must
        // acknowledge the recovered pixels even though neither position nor image size changed.
        click_article(window);
        auto cover = scroll_fixture::article(width, height + article.scroll_end, 72493);
        std::swap(article.pixels, cover);
        repaint(window);
        require(await([&] { return status_starts_with(shot.window(), L"Paused. Scroll up"); }, 1800),
                "show manual guidance when the end viewport is obscured");
        std::swap(article.pixels, cover);
        repaint(window);
        require(await([&] { return status_starts_with(shot.window(), L"Aligned again"); }, 1000),
                "recovering the identical last viewport clears the old end-of-page message");
    }
    auto span = local;
    if (article.horizontal) { span.left += article.lowest; span.right += article.scroll_end; }
    else { span.top += article.lowest; span.bottom += article.scroll_end; }
    const auto actual = pin(shot, article, region);
    const bool takeover = wheel == WheelPage::Takeover || wheel == WheelPage::Keyboard;
    if (article.horizontal && !takeover) {
        require(actual.width() >= span.width() && actual.width() <= span.width() + width - local.right,
                "automatic right padding is bounded by the visible context");
        span.right = span.left + actual.width();
    } else if (!article.horizontal && !takeover) {
        // The tests for direction, recovery and focus also reach the page end.
        // Verify the full crop and any eligible rows at its tail. --page-ends
        // tests the exact extent with a fixed composer and a known last row.
        require(actual.height() >= span.height() && actual.height() <= span.height() + height - local.bottom,
                "automatic end padding is bounded by the visible context");
        span.bottom = span.top + actual.height();
    }
    const auto expected = article.pixels.crop(span);
    if (actual.bounds() != expected.bounds() || !std::ranges::equal(actual.pixels(), expected.pixels())) {
        const auto [count, changed] = pixel_difference(actual, expected);
        std::fprintf(stderr, "Wheel case %d %s: output %dx%d expected %dx%d, different %d in [%d,%d,%d,%d], "
                     "source %d/%d, partial %d, whole %d, reverse %d\n",
                     static_cast<int>(wheel), horizontal ? "horizontal" : "vertical", actual.width(), actual.height(),
                     expected.width(), expected.height(), count, changed.left, changed.top, changed.right, changed.bottom,
                     article.position, article.scroll_end, article.partial, article.full, article.reverse);
        throw std::runtime_error("auto-scroll export matches every source pixel");
    }
    const int at_export = article.partial + article.full;
    pump(220);
    require(article.partial + article.full == at_export, "no automatic input after export");
    std::printf("%s %s: %d partial, %d whole, %d reverse wheel messages, %d x %d, zero differing pixels in %llu ms\n",
                horizontal ? "Horizontal" : "Vertical", scenario, article.partial, article.full, article.reverse,
                actual.width(), actual.height(), GetTickCount64() - started);
}
} // namespace

int main(int argc, char** argv) {
    const bool views = argc == 2 && std::string_view(argv[1]) == "--hosted-views";
    if (views) {
        if (!desktop_test::hosted_view_desktop() || !SetEnvironmentVariableW(L"WSNIP_QA_ALLOW_CAPTURE", L"1")) return 2;
    } else if (!GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0)) return 77;
    // A killed test must still report which scenario it last entered.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto work = work_area({0, 0});
    if (work.width() < width + 50 || work.height() < height + 10) return 77;
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.hInstance = instance;
    cls.lpfnWndProc = Article::message;
    cls.lpszClassName = L"WSnip.Test.ScrollArticle";
    if (!RegisterClassW(&cls)) return 1;
    Article article;
    const int x = work.left + (work.width() - width) / 2, y = work.top + (work.height() - height) / 2;
    const bool takeover = argc == 2 && std::string_view(argv[1]) == "--wheel-takeover";
    const bool direction = argc == 2 && std::string_view(argv[1]) == "--wheel-direction";
    if (argc == 2 && (takeover || direction || std::string_view(argv[1]) == "--whole-edge" ||
                      std::string_view(argv[1]) == "--corner-notice" || std::string_view(argv[1]) == "--wider-article" ||
                      std::string_view(argv[1]) == "--stopping-sidebar" ||
                      std::string_view(argv[1]) == "--multiple-gaps" ||
                      std::string_view(argv[1]) == "--patterned-window" || std::string_view(argv[1]) == "--short-repaint" ||
                      std::string_view(argv[1]) == "--footer" || std::string_view(argv[1]) == "--page-ends")) {
        observe_scroll_sample = [](ScrollSampleEvent event) { samples[sample_sequence++ % samples.size()] = event; };
    }
    const bool automatic = takeover || direction || (argc == 2 && std::string_view(argv[1]) == "--auto-scroll");
    const bool guidance = argc == 2 && std::string_view(argv[1]) == "--pause-guidance";
    const bool idle = argc == 2 && std::string_view(argv[1]) == "--idle-refresh";
    const DWORD style = WS_EX_TOPMOST | WS_EX_TOOLWINDOW;
    const auto window = CreateWindowExW(style, cls.lpszClassName, L"Scroll test",
        WS_POPUP | WS_VISIBLE, x, y, width, height, nullptr, nullptr, instance, &article);
    if (!window) return 1;
    int code = 0;
    POINT cursor{};
    const bool restore_cursor = GetCursorPos(&cursor) != FALSE;
    try {
        if (views) {
            require(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)), "Start the hosted PNG encoder");
            struct Com { ~Com() { CoUninitialize(); } } com;
            hosted_long_shot(window, article, {x, y});
        } else if (argc == 2 && std::string_view(argv[1]) == "--late-directory") {
            run_sticky_directory(window, article, {x, y + 160}, false);
            run_sticky_directory(window, article, {x, y + 160}, true);
            run_directory_flings(window, article, {x, y}, scroll_fixture::FirstFlingDirectory{}, false);
            run_directory_flings(window, article, {x, y}, scroll_fixture::HighlightDirectory{}, true);
            run_directory_steps(window, article, {x, y}, scroll_fixture::StickyHeaderPage{true},
                                   "Toolbar and both directories stopping with a new link highlight");
        } else if (argc == 2 && std::string_view(argv[1]) == "--centered-menus") {
            using Page = scroll_fixture::CenteredMenus;
            const Point center{work.left + (work.width() - Page::width) / 2,
                               work.top + (work.height() - Page::height) / 2};
            for (bool mirror : {false, true})
                run_directory_steps(window, article, center, Page{mirror, mirror ? 1 : 8},
                                    mirror ? "Left picture and shaded article" : "Right picture and shaded article",
                                    Page::crop);
        } else if (argc == 2 && std::string_view(argv[1]) == "--stopping-sidebar") {
            run_directory_steps(window, article, {x, y}, scroll_fixture::StoppingSidebar{true, false},
                                "Translucent toolbar, right directory and fixed footer");
            run_directory_steps(window, article, {x, y}, scroll_fixture::StoppingSidebar{false, true},
                                "Divided toolbar, left directory and fixed footer");
            const Point center{work.left + (work.width() - scroll_fixture::ShadowPage::width) / 2,
                               work.top + (work.height() - scroll_fixture::ShadowPage::height) / 2};
            for (bool left : {false, true}) {
                const scroll_fixture::ShadowPage page{left, true};
                run_directory_steps(window, article, center, page,
                                    left ? "Fading toolbar and left directory" : "Fading toolbar and right directory",
                                    page.crop);
                const scroll_fixture::CenteredArticle middle{{left}};
                run_directory_steps(window, article, center, middle,
                                    left ? "Centered crop with left menu" : "Centered crop with right menu", middle.crop);
            }
            for (const auto crop : {scroll_fixture::FlingPage::whole, scroll_fixture::CenteredArticle::crop,
                                    scroll_fixture::FlingPage::bottom}) {
                const scroll_fixture::FlingPage page{crop == scroll_fixture::CenteredArticle::crop, crop};
                run_directory_steps(window, article, center, page, "Fast start with an overshooting directory", crop);
            }
        } else if (argc == 2 && std::string_view(argv[1]) == "--scrollbar-edge") {
            for (bool down : {true, false}) for (int mode : {0, 1, 2})
                run_scrollbar_rebound(window, article, {x, y}, down, mode);
        } else if (argc == 2 && std::string_view(argv[1]) == "--whole-edge") {
            for (bool menus : {false, true}) for (bool early : {false, true})
                run_whole_rebound(window, article, {x, y}, menus, early);
            for (bool menus : {false, true})
                run_whole_rebound(window, article, {x, y}, menus, true, false, EdgeGesture::Continuous);
            run_whole_rebound(window, article, {x, y}, false, true, false, EdgeGesture::Repeated);
            run_whole_rebound(window, article, {x, y}, false, true, false, EdgeGesture::Interrupted);
            run_whole_rebound(window, article, {x, y}, false, true, false, EdgeGesture::Paused);
        } else if (argc == 2 && std::string_view(argv[1]) == "--footer") {
            for (bool menus : {false, true})
                for (auto action : {FooterAction::ScrollPast, FooterAction::Undo, FooterAction::Close})
                    run_late_footer(window, article, {x, y}, menus, action);
            for (bool left : {false, true}) {
                const scroll_fixture::BannerPage page(left, true, true);
                run_directory_steps(window, article, {x, y}, page,
                                    left ? "Tall banner and left menu" : "Tall banner and right menu", page.crop);
            }
        } else if (argc == 2 && std::string_view(argv[1]) == "--foldback-directory") {
            for (bool mirrored : {false, true})
                run_directory_steps(window, article, {x, y + 160}, scroll_fixture::FoldbackDirectoryPage(mirrored),
                                       mirrored ? "Foldback with right directory" : "Foldback with left directory");
            for (const int sign : {-1, 1})
                run_directory_steps(window, article, {x, y}, scroll_fixture::FadingHeaderPage(sign),
                                    sign < 0 ? "Dark shadow under the header" : "Light glow under the header");
            const scroll_fixture::ReleasedDirectories narrow;
            run_directory_steps(window, article, {x, y}, narrow, "Two directories unpin above a short crop", narrow.selection);
            for (bool mirrored : {false, true}) {
                const scroll_fixture::ClippedHeaderPage page(true, mirrored, mirrored ? 38 : 60);
                run_directory_steps(window, article, {x, y}, page, "Header inside the selection unpins", page.selection);
            }
        } else if (argc == 2 && std::string_view(argv[1]) == "--patterned-window") {
            for (bool reverse : {false, true}) for (bool fixed : {false, true}) {
                scroll_fixture::PatternedWindow page;
                page.reverse = reverse;
                page.header = fixed ? 41 : 0;
                page.undo_before_last = fixed;
                run_directory_steps(window, article, {x, y}, page,
                    fixed ? "Tiled rails below a toolbar after undo" : "Tiled rails with a changing border");
            }
            for (bool right : {false, true}) {
                const scroll_fixture::PatternedSlideshow page{1, right};
                run_directory_steps(window, article, {x, y}, page,
                    right ? "Right slideshow across a cut" : "Left slideshow across a cut");
            }
        } else if (argc == 2 && std::string_view(argv[1]) == "--wider-article") {
            for (bool right : {false, true}) {
                const scroll_fixture::WideningArticle page{right};
                run_directory_steps(window, article, {x, y}, page,
                    right ? "Wider text by a right directory" : "Wider text by a left directory", page.crop);
                const auto split = right ? scroll_fixture::SplitRefresh{184, 264, 336, true}
                                         : scroll_fixture::SplitRefresh{424, 596, 390, false};
                run_directory_steps(window, article, {x, y}, page,
                    right ? "Late rows below a right directory" : "Early rows below a left directory", page.crop, split);
                run_directory_steps(window, article, {x, y}, scroll_fixture::ArticleAbovePane{{right}, 384},
                    right ? "Fixed pane and right directory" : "Fixed pane and left directory", page.crop);
                run_directory_steps(window, article, {x, y}, scroll_fixture::RoundedArticle{right},
                    right ? "Rounded text by a right directory" : "Rounded text by a left directory", page.crop);
                run_directory_steps(window, article, {x, y}, scroll_fixture::CardEdgeArticle{right},
                    right ? "Card corners by a right directory" : "Card corners by a left directory", page.crop);
            }
            for (int slope : {-1, 1}) {
                const scroll_fixture::AlternatingHatch hatch{slope};
                run_directory_steps(window, article, {x, y}, hatch, "Alternating diagonal margins", hatch.crop);
            }
        } else if (argc == 2 && std::string_view(argv[1]) == "--shaded-article") {
            for (bool right : {false, true}) {
                const scroll_fixture::ShadowFlingPage shade{right};
                run_directory_steps(window, article, {x, y}, shade,
                    right ? "Shadow and right directory" : "Shadow and left directory", shade.crop);
                const scroll_fixture::CardEdgeArticle corners{right, true};
                run_directory_steps(window, article, {x, y}, corners,
                    right ? "Mirrored corners by a right directory" : "Mirrored corners by a left directory", corners.crop);
            }
        } else if (argc == 2 && std::string_view(argv[1]) == "--corner-notice") {
            for (bool mirrored : {false, true}) {
                const scroll_fixture::CornerNoticePage page{mirrored};
                run_directory_steps(window, article, {x, y}, page,
                    mirrored ? "Lower left notice appears once" : "Lower right notice appears once");
                const scroll_fixture::CornerCrop cropped{mirrored, mirrored ? 114 : 78};
                run_directory_steps(window, article, {x, y}, cropped,
                    mirrored ? "Short left notice crop" : "Short right notice crop", cropped.crop);
            }
        } else if (argc == 2 && std::string_view(argv[1]) == "--expanding-directory") {
            for (bool mirrored : {false, true}) {
                const scroll_fixture::ExpandingDirectoryPage page{mirrored};
                run_directory_steps(window, article, {x, y + 96}, page,
                    mirrored ? "Wider fixed area on the left" : "Wider fixed area on the right");
                const scroll_fixture::ShadedDirectoryPage shaded{mirrored, 8, mirrored};
                run_directory_steps(window, article, {x, y + 96}, shaded,
                    mirrored ? "Shaded directory after undo" : "Shaded directory");
                const scroll_fixture::ToolbarMenuPage toolbar{mirrored, true};
                run_directory_steps(window, article, {x, y + 96}, toolbar,
                    mirrored ? "Returning toolbar on the right" : "Returning toolbar on the left");
                const scroll_fixture::EdgeButtonPage button{mirrored};
                run_directory_steps(window, article, {x, y}, button,
                    mirrored ? "Button across the left menu edge" : "Button across the right menu edge");
            }
        } else if (argc == 2 && std::string_view(argv[1]) == "--bounded-directory") {
            for (bool changed : {false, true}) {
                const scroll_fixture::DriftingMenuPage links{changed, changed};
                run_directory_steps(window, article, {x, y + 96}, links,
                    changed ? "Changed links after menu movement" : "Repeated links after menu movement");
            }
            for (bool card : {false, true}) for (bool mirrored : {false, true}) {
                const char* label = mirrored ? (card ? "Right boundary and left card" : "Right boundary")
                                             : (card ? "Left boundary and right card" : "Left boundary");
                run_directory_steps(window, article, {x, y + 160}, scroll_fixture::BoundedDirectoryPage(card, mirrored), label);
            }
        } else if (argc == 2 && std::string_view(argv[1]) == "--edge-fling") {
            for (bool near_bottom : {true, false}) run_edge_fling(window, article, {x, y}, near_bottom);
            run_fixed_bar_flings(window, article, {x, y});
            run_animated_fling(window, article, {x, y});
        } else if (argc == 2 && (std::string_view(argv[1]) == "--split-page" || std::string_view(argv[1]) == "--multiple-gaps")) {
            const bool multiple = std::string_view(argv[1]) == "--multiple-gaps";
            for (bool horizontal : {false, true}) for (bool reconnect : {false, true})
                run_split_page(window, article, {x, y}, horizontal, reconnect, multiple);
            if (multiple) {
                run_split_page(window, article, {x, y}, false, false, true, true);
                run_split_page(window, article, {x, y}, true, true, true, true);
            }
        } else if (argc == 2 && std::string_view(argv[1]) == "--late-side") {
            for (int prior : {296, 280}) run_late_side(window, article, {x, y}, prior);
            for (int shift : {1, -16}) run_late_side(window, article, {x, y}, 245, shift);
        } else if (argc == 2 && std::string_view(argv[1]) == "--column-ends") {
            for (bool left : {false, true}) run_column_end(window, article, {x, y}, left, false);
            for (bool left : {false, true}) run_column_end(window, article, {x, y}, left, true);
        } else if (argc == 2 && std::string_view(argv[1]) == "--initial-edge") {
            for (bool top : {true, false}) for (bool short_band : {true, false})
                run_initial_edge(window, article, {x, y}, top, short_band);
        } else if (argc == 2 && std::string_view(argv[1]) == "--delayed-scan") {
            for (int depth : {36, 72}) for (bool advance : {false, true})
                run_delayed_scan(window, article, {x, y}, depth, advance);
        } else if (argc == 2 && std::string_view(argv[1]) == "--short-repaint") {
            for (bool on_last : {false, true}) run_short_repaint(window, article, {x, y}, on_last);
            for (bool early : {false, true}) run_whole_rebound(window, article, {x, y}, false, early, true);
            for (auto gesture : {EdgeGesture::BlankStart, EdgeGesture::BlankPeak})
                run_whole_rebound(window, article, {x, y}, false, true, false, gesture);
        } else if (argc == 2 && std::string_view(argv[1]) == "--page-ends") {
            for (const auto mode : {PageEnd::Top, PageEnd::Bottom, PageEnd::EarlyExport, PageEnd::Automatic, PageEnd::Inverted,
                                    PageEnd::Rebound, PageEnd::EarlyRebound, PageEnd::Continuous, PageEnd::DelayedRebound,
                                    PageEnd::NearTitle})
                run_page_end(window, article, {x, y}, mode);
        } else if (idle) {
            for (bool short_band : {false, true}) for (auto change : {IdleChange::TransientAd, IdleChange::PersistentAd, IdleChange::Modal})
                run_idle(window, article, {x, y}, short_band, change);
            run_idle_recovery(window, article, {x, y});
            run_repeated_band(window, article, {x, y});
            run_idle_resume(window, article, {x, y});
            for (bool short_band : {false, true}) run_reflow(window, article, {x, y}, short_band);
        } else if (guidance) {
            for (bool horizontal : {false, true}) for (bool prepend : {false, true})
                run_guidance(window, article, {x, y}, horizontal, prepend);
        } else if (takeover) {
            for (bool horizontal : {false, true}) run_automatic(window, article, {x, y}, WheelPage::Takeover, horizontal);
            for (bool horizontal : {false, true}) run_automatic(window, article, {x, y}, WheelPage::Keyboard, horizontal);
        } else if (direction) {
            // Learning and reuse must run in the same process, on both axes.
            for (bool remembered : {false, true}) for (bool horizontal : {false, true})
                run_automatic(window, article, {x, y}, WheelPage::Inverted, horizontal, remembered);
        } else if (automatic) {
            for (auto wheel : {WheelPage::Smooth, WheelPage::Detents, WheelPage::PageJump, WheelPage::Split})
                run_automatic(window, article, {x, y}, wheel, wheel == WheelPage::Detents);
        } else {
            // Match every subsequent test: finish the first WM_PAINT and
            // desktop composition before WSnip captures this new window.
            repaint(window);
            const int top = y + (height - 84) / 2;
            run(window, article, {x, top, x + width, top + 84});
            article.position = 500;
            article.directories = true;
            repaint(window);
            run(window, article, {x, top, x + width, top + 84});
            article.position = 500;
            article.borderless = true;
            repaint(window);
            run(window, article, {x, top, x + width, top + 84});
            article.directories = false;
            article.borderless = false;
            article.position = 500;
            article.tiled = true;
            repaint(window);
            run(window, article, {x, top, x + width, top + 84});
            article.tiled = false;
            run_playback(window, article, {x, y}, {86, 8, 236, 211}, 65);
            run_playback(window, article, {x, y}, {100, 0, 189, 220}, -65);
            run_history(window, article, {x, y});
        }
    } catch (const std::exception& error) {
        show_last_samples();
        std::fprintf(stderr, "%s\n", error.what());
        code = 1;
    }
    DestroyWindow(window);
    if (restore_cursor) SetCursorPos(cursor.x, cursor.y);
    return code;
}
