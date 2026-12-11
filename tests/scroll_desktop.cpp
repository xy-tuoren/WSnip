#include "win/long_shot.hpp"
#include "win/messages.hpp"
#include "scroll_article_fixture.hpp"
#include "scroll_directory_fixture.hpp"
#include "scroll_gutter_fixture.hpp"

#include <cstdio>
#include <cstdlib>
#include <dwmapi.h>
#include <stdexcept>
#include <utility>

namespace {
using namespace wsnip;
using namespace wsnip::win;
constexpr int width = 320, height = 560;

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

struct Article {
    Image pixels = scroll_fixture::article(width, 1700, 1337);
    Image demo = scroll_fixture::article(width, height + 64, 7653);
    Rect playback;
    int position{500}, phase{};
    bool finished{}, directories{}, borderless{}, tiled{};

    Image view() const {
        auto image = pixels.crop({0, position, width, position + height});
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
        if (article && msg == WM_PAINT) {
            PAINTSTRUCT paint{};
            const auto dc = BeginPaint(hwnd, &paint);
            BITMAPINFO info{};
            info.bmiHeader.biSize = sizeof(info.bmiHeader);
            info.bmiHeader.biWidth = width;
            info.bmiHeader.biHeight = -height;
            info.bmiHeader.biPlanes = 1;
            info.bmiHeader.biBitCount = 32;
            const auto frame = article->view();
            SetDIBitsToDevice(dc, 0, 0, width, height, 0, 0, 0, height, frame.row(0), &info, DIB_RGB_COLORS);
            EndPaint(hwnd, &paint);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
};

std::pair<HWND, HWND> open_capture(LongShot& shot) {
    require(shot.open(), "open scrolling capture controls");
    const auto automatic = FindWindowExW(shot.window(), nullptr, L"BUTTON", L"Auto scroll");
    const auto undo = FindWindowExW(shot.window(), nullptr, L"BUTTON", L"Undo strip");
    const auto deadline = GetTickCount64() + 4000;
    while (!IsWindowEnabled(automatic) && GetTickCount64() < deadline) pump(20);
    require(automatic && IsWindowEnabled(automatic) && undo, "first selected frame reaches the controls");
    return {automatic, undo};
}

void repaint(HWND window) {
    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    DwmFlush();
    pump(240);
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

void run(HWND window, Article& article, Rect selected) {
    constexpr int origin = 500, selection_top = (height - 84) / 2;
    Preferences prefs;
    prefs.language = Language::English;
    LongShot shot(window, selected, prefs);
    const auto undo = open_capture(shot).second;
    const auto move = [&](int travel) {
        article.position = origin + travel;
        repaint(window);
    };
    move(205);
    require(IsWindowEnabled(undo), "first fling greater than the selected height was stitched");
    SendMessageW(undo, BM_CLICK, 0, 0);
    pump(200);
    require(!IsWindowEnabled(undo), "one undo restores the entire starting selection");
    for (int travel : {0, 205, 278, 388, 278, 112, -52, -190}) move(travel);
    const auto result = pin(shot, article, selected);
    auto expected = article.pixels.crop({0, origin + selection_top - 190, width, origin + selection_top + 84 + 388});
    if (article.directories) scroll_fixture::directories(expected, true, true, 190, 84, selection_top, article.borderless);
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
        article.position = origin + offset;
        repaint(window);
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
    article.position += travel;
    article.phase = 41;
    repaint(window);
    require(IsWindowEnabled(undo), "capture the scroll beside the tall animation");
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
} // namespace

int main() {
    if (!GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0)) return 77;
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
    const auto window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, cls.lpszClassName, L"Scroll test",
        WS_POPUP | WS_VISIBLE, x, y, width, height, nullptr, nullptr, instance, &article);
    if (!window) return 1;
    int code = 0;
    try {
        pump(120);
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
    } catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); code = 1; }
    DestroyWindow(window);
    return code;
}
