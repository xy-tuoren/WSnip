#include "win/long_shot.hpp"
#include "win/messages.hpp"

#include <cstdio>
#include <dwmapi.h>
#include <stdexcept>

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
    Image pixels{width, 1700, 0xfff7f4e8};
    int position{500};
    bool finished{};

    Article() {
        for (int y = 0; y < pixels.height(); ++y) {
            if (y % 17 < 3 || y % 17 >= 12) continue;
            for (int x = 7; x < width - 12; ++x) {
                const unsigned bits = (1337u + y / 17 * 257 + x / 8 * 919) * 2654435761u;
                if ((bits >> (x % 8 + 3)) & 1u) pixels.row(y)[x] = 0xff373a40 + (bits >> 27);
            }
        }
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
            SetDIBitsToDevice(dc, 0, 0, width, height, 0, 0, 0, height, article->pixels.row(article->position), &info, DIB_RGB_COLORS);
            EndPaint(hwnd, &paint);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
};

void run(HWND window, Article& article, Rect selected) {
    constexpr int origin = 500, selection_top = (height - 84) / 2;
    Preferences prefs;
    prefs.language = Language::English;
    LongShot shot(window, selected, prefs);
    require(shot.open(), "open scrolling capture controls");
    const auto automatic = FindWindowExW(shot.window(), nullptr, L"BUTTON", L"Auto scroll");
    const auto undo = FindWindowExW(shot.window(), nullptr, L"BUTTON", L"Undo strip");
    const auto deadline = GetTickCount64() + 4000;
    while (!IsWindowEnabled(automatic) && GetTickCount64() < deadline) pump(20);
    require(automatic && IsWindowEnabled(automatic) && undo, "first selected frame reaches the controls");
    const auto move = [&](int travel) {
        article.position = origin + travel;
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        DwmFlush();
        pump(240);
    };
    move(205);
    require(IsWindowEnabled(undo), "first fling greater than the selected height was stitched");
    SendMessageW(undo, BM_CLICK, 0, 0);
    pump(200);
    require(!IsWindowEnabled(undo), "one undo restores the entire starting selection");
    for (int travel : {0, 205, 278, 388, 278, 112, -52, -190}) move(travel);
    shot.pin_current();
    const auto finish = GetTickCount64() + 4000;
    while (!article.finished && GetTickCount64() < finish) pump(10);
    const auto result = shot.take_result();
    require(article.finished && result && result->action == Output::Pin && result->region == selected, "finish through the Pin command");
    const auto expected = article.pixels.crop({0, origin + selection_top - 190, width, origin + selection_top + 84 + 388});
    require(result->image.bounds() == expected.bounds(), "export covers the selected span in both directions");
    require(std::equal(expected.pixels().begin(), expected.pixels().end(), result->image.pixels().begin()),
            "every exported pixel matches the article");
    std::printf("84 px viewport, +205/+278/+388 and reverse to -190, undo and pin: %d x %d, zero differing pixels\n",
                expected.width(), expected.height());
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
    } catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); code = 1; }
    DestroyWindow(window);
    return code;
}
