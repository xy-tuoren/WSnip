#include <windows.h>
#include <wrl/client.h>
#include <wincodec.h>
#include <filesystem>
#include <string_view>
#include "scroll_bounded_directory_fixture.hpp"
#include "win/messages.hpp"

#include <dwmapi.h>
#include <uiautomationclient.h>
#include <cstdio>
#include <stdexcept>

using namespace wsnip;
using Microsoft::WRL::ComPtr;
using wsnip::win::long_shot_done;

void require(bool match, const char* what) {
    if (!match) throw std::runtime_error(what);
}

void pump(int duration = 35) {
    const auto deadline = GetTickCount64() + duration;
    do {
        MSG event{};
        while (PeekMessageW(&event, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&event);
            DispatchMessageW(&event);
        }
        Sleep(5);
    } while (GetTickCount64() < deadline);
}

void move_to(HWND canvas, Point p) {
    POINT screen{p.x, p.y};
    require(ClientToScreen(canvas, &screen) && SetCursorPos(screen.x, screen.y), "Move pointer to a canvas coordinate");
    pump();
}

void mouse(DWORD flags) {
    INPUT event{};
    event.type = INPUT_MOUSE;
    event.mi.dwFlags = flags;
    require(SendInput(1, &event, sizeof(INPUT)) == 1, "Send actual mouse input");
    pump();
}

void drag(HWND canvas, Point p, Point end) {
    move_to(canvas, p);
    mouse(MOUSEEVENTF_LEFTDOWN);
    move_to(canvas, end);
    mouse(MOUSEEVENTF_LEFTUP);
}

HWND owned(const wchar_t* cls, DWORD pid, int timeout=2200) {
    const auto until = GetTickCount64() + timeout;
    do {
        const auto wnd = FindWindowW(cls,nullptr); DWORD window_pid{};
        if (wnd && GetWindowThreadProcessId(wnd,&window_pid) && window_pid == pid) return wnd;
        pump(15);
    } while (GetTickCount64() < until);
    return nullptr;
}
constexpr int width=320,height=220;
struct Article {
    scroll_fixture::BoundedDirectoryPage page{true, false};
    int position{page.start};
    bool finished{};
    static LRESULT CALLBACK message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCCREATE) {
            const auto create = reinterpret_cast<CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto* article = reinterpret_cast<Article*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (article && msg == WM_MOUSEWHEEL) {
            const int requested = -GET_WHEEL_DELTA_WPARAM(wp);
            article->position = std::clamp(article->position + requested, 0, article->page.end);
            RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
            return 0;
        }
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
            const auto frame=article->page.frame(article->position);
            SetDIBitsToDevice(dc, 0, 0, width, height, 0, 0, 0, height, frame.row(0), &info, DIB_RGB_COLORS);
            EndPaint(hwnd, &paint);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
};

std::wstring from_bstr(BSTR raw) {
    std::wstring value(raw ? raw : L"", SysStringLen(raw));
    SysFreeString(raw);
    return value;
}

ComPtr<IUIAutomationElement> dialog_control(IUIAutomation& automation, IUIAutomationElement& root,
                                            CONTROLTYPEID type, std::wstring_view id) {
    VARIANT property{};
    property.vt = VT_I4;
    property.lVal = type;
    ComPtr<IUIAutomationCondition> condition;
    ComPtr<IUIAutomationElementArray> elements;
    if (FAILED(automation.CreatePropertyCondition(UIA_ControlTypePropertyId, property, &condition)) ||
        FAILED(root.FindAll(TreeScope_Descendants, condition.Get(), &elements)) || !elements) return {};
    int count = 0;
    elements->get_Length(&count);
    for (int i = 0; i < count; ++i) {
        ComPtr<IUIAutomationElement> element;
        if (FAILED(elements->GetElement(i, &element)) || !element) continue;
        BSTR automation_id{};
        if (FAILED(element->get_CurrentAutomationId(&automation_id))) continue;
        const auto observed = from_bstr(automation_id);
        if (observed == id) return element;
    }
    return {};
}

Image read_png(const std::filesystem::path& path) {
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    UINT width{}, height{};
    GUID format{};
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)) ||
        FAILED(decoder->GetContainerFormat(&format)) || format != GUID_ContainerFormatPng ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&width, &height)) ||
        width != scroll_fixture::BoundedDirectoryPage::width || height != scroll_fixture::BoundedDirectoryPage::length ||
        FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr,
            0.0, WICBitmapPaletteTypeCustom))) return {};
    Image result(static_cast<int>(width), static_cast<int>(height));
    if (FAILED(converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(result.pixels().size_bytes()),
                                    reinterpret_cast<BYTE*>(result.row(0))))) return {};
    return result;
}

std::wstring desktop_name(HDESK desktop) {
    wchar_t name[128]{};
    DWORD length{};
    if (!desktop || !GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof(name), &length)) return {};
    return name;
}

int main() {
    struct RestorePointer { POINT old{}; bool valid = GetCursorPos(&old); ~RestorePointer() { if (valid) SetCursorPos(old.x, old.y); } } restore;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED))) return 2;
    if (FindWindowW(L"WSnip.TrayHost",nullptr) || FindWindowW(L"WSnip.Selection",nullptr) || FindWindowW(L"WSnip.Pin",nullptr)) return 3;
    wchar_t path[MAX_PATH]{}; if (!GetFullPathNameW(L"WSnip.exe",MAX_PATH,path,nullptr)) return 4;
    WNDCLASSW cls{}; cls.lpfnWndProc=Article::message; cls.hInstance=GetModuleHandleW(nullptr); cls.lpszClassName=L"WSnip.Acceptance.ShortArticle";
    if (!RegisterClassW(&cls)) return 5;
    Article article;
    RECT bounds{};
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &bounds, 0)) return 11;
    const Rect work{static_cast<int>(bounds.left), static_cast<int>(bounds.top),
                    static_cast<int>(bounds.right), static_cast<int>(bounds.bottom)};
    const auto current = desktop_name(GetThreadDesktop(GetCurrentThreadId()));
    const auto input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    const DWORD input_error = input ? ERROR_SUCCESS : GetLastError();
    const auto input_name = desktop_name(input);
    if (input) CloseDesktop(input);
    std::printf("Current desktop=%ls input desktop=%ls input desktop error=%lu workarea=%d,%d,%d,%d\n",
        current.c_str(), input_name.c_str(), input_error, work.left, work.top, work.right, work.bottom);
    if (input_name.empty() || current != input_name) return 12;
    int x = work.left + (work.width() - width) / 2, y = work.top + (work.height() - height) / 2;
    const auto source=CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST,cls.lpszClassName,L"Scrolling article",WS_POPUP|WS_VISIBLE,x,y,width,height,nullptr,nullptr,cls.hInstance,&article);
    if (!source) return 6;
    const Point origins[]{{x,y}, {work.left + 24, work.top + 24}, {work.right - width - 24, work.top + 24},
        {work.left + 24, work.bottom - height - 24}, {work.right - width - 24, work.bottom - height - 24}};
    POINT initial_point{};
    bool available{};
    for (const auto origin : origins) {
        if (!SetWindowPos(source, HWND_TOPMOST, origin.x, origin.y, width, height, SWP_SHOWWINDOW)) continue;
        SetForegroundWindow(source);
        RedrawWindow(source,nullptr,nullptr,RDW_INVALIDATE|RDW_UPDATENOW);
        pump(180);
        RECT actual{};
        if (!GetWindowRect(source, &actual)) continue;
        x = static_cast<int>(actual.left);
        y = static_cast<int>(actual.top);
        initial_point = {x + width/2, y + height/2};
        if (!SetCursorPos(initial_point.x, initial_point.y)) {
            std::printf("Cannot place the fixture pointer: error=%lu\n", GetLastError());
            break;
        }
        const auto under_pointer = GetAncestor(WindowFromPoint(initial_point),GA_ROOT);
        if (under_pointer == source) { available = true; break; }
        wchar_t covering_class[128]{};
        if (under_pointer) GetClassNameW(under_pointer, covering_class, std::size(covering_class));
        std::printf("Fixture at %d,%d visibility=%d focus=%d covered by class=%ls\n",
            x, y, IsWindowVisible(source), GetForegroundWindow() == source, covering_class);
    }
    if (!available) return 9;
    if (GetForegroundWindow()!=source) { mouse(MOUSEEVENTF_LEFTDOWN); mouse(MOUSEEVENTF_LEFTUP); }
    if (GetForegroundWindow()!=source) return 10;
    wchar_t cmd[]=L"WSnip.exe --scroll"; STARTUPINFOW start{}; start.cb=sizeof(start); PROCESS_INFORMATION proc{};
    if(!CreateProcessW(path,cmd,nullptr,nullptr,FALSE,0,nullptr,nullptr,&start,&proc)) return 7; CloseHandle(proc.hThread);
    int code=0;
    try {
        auto overlay=owned(L"WSnip.Selection",proc.dwProcessId,5000); require(overlay,"Open the packaged scrolling selection");
        const int top=y;
        POINT one{x,top},two{x+width,top+height}; ScreenToClient(overlay,&one); ScreenToClient(overlay,&two);
        drag(overlay,{int(one.x),int(one.y)},{int(two.x),int(two.y)});
        HWND bar{}; const auto end=GetTickCount64()+5000;
        do {
            HWND match=nullptr; while((match=FindWindowExW(nullptr,match,L"WSnip.LongShot",nullptr))) {
                DWORD id{}; GetWindowThreadProcessId(match,&id); if(id==proc.dwProcessId && GetDlgItem(match,402)) {bar=match; break;}
            }
            if(!bar) pump(30);
        } while(!bar && GetTickCount64()<end);
        require(bar, "Start the shipped scrolling session");
        const auto automatic = GetDlgItem(bar,400);
        require(automatic, "Find the long-shot controls");
        auto until = [&](auto ready, int timeout) {
            const auto deadline = GetTickCount64() + timeout;
            while (!ready() && GetTickCount64() < deadline) pump(10);
            return ready();
        };
        require(until([&] { return IsWindowEnabled(automatic); },4000),"Wait for the source capture");
        const auto undo = GetDlgItem(bar,402);
        require(undo && !IsWindowEnabled(undo), "The packaged session has one viewport");

        SetCursorPos(initial_point.x, initial_point.y);
        for (const int offset : article.page.offsets) {
            if (offset == article.position) continue;
            INPUT wheel{};
            wheel.type = INPUT_MOUSE;
            wheel.mi.dwFlags = MOUSEEVENTF_WHEEL;
            wheel.mi.mouseData = static_cast<DWORD>(article.position - offset);
            require(SendInput(1, &wheel, sizeof(wheel)) == 1 && until([&]{return article.position == offset;}, 1000),
                    "The foreground article receives each wheel movement");
            DwmFlush();
            pump(260);
        }
        require(IsWindowEnabled(undo), "The capture has stitched new strips");
        SetCursorPos(work.left+12,work.top+12);
        const auto directory = std::filesystem::absolute(L"Fixture \u957F\u56FE");
        require(std::filesystem::create_directory(directory), "Create the isolated Unicode directory");
        const auto destination = directory / L"\u6298\u8FD4 \u957F\u622A\u56FE.png";
        require(GetFileAttributesW(destination.c_str()) == INVALID_FILE_ATTRIBUTES, "Use a fresh test output path");
        auto save = GetDlgItem(bar,405);
        require(save && PostMessageW(bar, WM_COMMAND, MAKEWPARAM(405, BN_CLICKED), reinterpret_cast<LPARAM>(save)),
                "Invoke the application Save as toolbar button");
        struct SaveDialog { DWORD pid; HWND window{}; } save_dialog{proc.dwProcessId};
        require(until([&] {
            EnumWindows([](HWND window, LPARAM context) -> BOOL {
                auto& match = *reinterpret_cast<SaveDialog*>(context);
                DWORD owner{};
                if (!IsWindowVisible(window) || !GetWindowThreadProcessId(window, &owner) || owner != match.pid) return TRUE;
                wchar_t title[64]{};
                GetWindowTextW(window, title, std::size(title));
                const std::wstring_view caption(title);
                if (caption != L"Save screenshot" && caption != L"保存截图") return TRUE;
                match.window = window;
                return FALSE;
            }, reinterpret_cast<LPARAM>(&save_dialog));
            return save_dialog.window != nullptr;
        }, 6000), "The screenshot Save as dialog opens");
        const auto dialog = save_dialog.window;
        ShowWindow(source, SW_HIDE);
        pump(400);
        if (GetForegroundWindow() != dialog) {
            RECT bounds{};
            require(GetWindowRect(dialog, &bounds), "Find the native Save as window bounds");
            const POINT caption{(bounds.left + bounds.right) / 2, bounds.top + 12};
            require(GetAncestor(WindowFromPoint(caption), GA_ROOT) == dialog && SetCursorPos(caption.x, caption.y),
                    "Locate an exposed point on the Save as window");
            mouse(MOUSEEVENTF_LEFTDOWN);
            mouse(MOUSEEVENTF_LEFTUP);
        }
        require(until([&] { return GetForegroundWindow() == dialog; }, 1400), "Activate the native Save as window");
        constexpr GUID automation_class{0xe22ad333, 0xb25f, 0x460c, {0x83, 0xd0, 0x05, 0x81, 0x10, 0x73, 0x95, 0xc9}};
        ComPtr<IUIAutomation> automation;
        ComPtr<IUIAutomationElement> root;
        require(SUCCEEDED(CoCreateInstance(automation_class, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&automation))) &&
            SUCCEEDED(automation->ElementFromHandle(dialog, &root)) && root, "Inspect the native Save as dialog with UI Automation");
        const auto filename = dialog_control(*automation.Get(), *root.Get(), UIA_EditControlTypeId, L"1001");
        ComPtr<IUIAutomationValuePattern> name;
        require(filename && SUCCEEDED(filename->GetCurrentPatternAs(UIA_ValuePatternId, IID_PPV_ARGS(&name))) && name,
                "Find the dialog filename field using its automation ID");
        require(SUCCEEDED(filename->SetFocus()) && GetForegroundWindow() == dialog, "Focus only the fixture Save As filename");
        BOOL focused{};
        require(SUCCEEDED(filename->get_CurrentHasKeyboardFocus(&focused)) && focused, "Verify native filename focus");
        auto send_keys = [](std::vector<INPUT> keys) {
            require(SendInput(static_cast<UINT>(keys.size()), keys.data(), sizeof(INPUT)) == keys.size(), "Send keyboard input");
            pump(100);
        };
        const auto key = [](WORD virtual_key, WORD scan = 0, DWORD flags = 0) {
            INPUT event{};
            event.type = INPUT_KEYBOARD;
            event.ki.wVk = virtual_key;
            event.ki.wScan = scan;
            event.ki.dwFlags = flags;
            return event;
        };
        send_keys({key(VK_CONTROL), key('A'), key('A', 0, KEYEVENTF_KEYUP), key(VK_CONTROL, 0, KEYEVENTF_KEYUP)});
        std::vector<INPUT> typed;
        for (const auto unit : destination.native()) {
            typed.push_back(key(0, unit, KEYEVENTF_UNICODE));
            typed.push_back(key(0, unit, KEYEVENTF_UNICODE | KEYEVENTF_KEYUP));
        }
        send_keys(std::move(typed));
        std::wstring actual;
        const auto matches_destination = [&] {
            BSTR observed{};
            if (FAILED(name->get_CurrentValue(&observed))) return false;
            actual = from_bstr(observed);
            return actual == destination.native();
        };
        if (until(matches_destination, 1200)) {
            std::puts("The filename field received the Unicode keyboard input.");
        } else {
            std::printf("Filename field after keyboard input: length=%zu expected=%zu; trying UI Automation.\n",
                actual.size(), destination.native().size());
            const BSTR path_text = SysAllocString(destination.c_str());
            require(path_text, "Allocate the Unicode filename for UI Automation");
            const auto status = name->SetValue(path_text);
            SysFreeString(path_text);
            require(SUCCEEDED(status) && until(matches_destination, 1200),
                    "Set and confirm the Unicode filename with UI Automation");
            std::puts("UI Automation set the Unicode filename.");
        }
        require(GetForegroundWindow() == dialog, "Keep focus in the application Save As dialog");
        send_keys({key(VK_RETURN), key(VK_RETURN, 0, KEYEVENTF_KEYUP)});
        const auto wanted = article.page.expected(0, article.page.end);
        Image output;
        const bool read = until([&] {
            if (GetFileAttributesW(destination.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
            output = read_png(destination);
            return !output.empty();
        }, 5000);
        if (read) {
            size_t outputs{};
            for (const auto& entry : std::filesystem::directory_iterator(directory)) {
                require(entry.path() == destination, "Only the chosen PNG remains in the fresh destination folder");
                ++outputs;
            }
            require(outputs == 1, "Commit exactly one destination file");
        }
        if (!read) {
            std::printf("After Save: dialog visible=%d enabled=%d foreground=%d target exists=%d\n",
                IsWindowVisible(dialog), IsWindowEnabled(dialog), GetForegroundWindow() == dialog,
                GetFileAttributesW(destination.c_str()) != INVALID_FILE_ATTRIBUTES);
            EnumWindows([](HWND window, LPARAM context) -> BOOL {
                DWORD id{};
                GetWindowThreadProcessId(window, &id);
                if (id != static_cast<DWORD>(context)) return TRUE;
                wchar_t cls[64]{}, title[128]{};
                GetClassNameW(window, cls, std::size(cls));
                GetWindowTextW(window, title, std::size(title));
                std::printf("WSnip window: class=%ls title=%ls visible=%d enabled=%d\n", cls, title,
                    IsWindowVisible(window), IsWindowEnabled(window));
                return TRUE;
            }, static_cast<LPARAM>(proc.dwProcessId));
        }
        require(read, "Read the lossless image the application actually saved");
        require(output.bounds() == wanted.bounds(), "The file covers both ends of the article at original size");
        require(std::equal(wanted.pixels().begin(), wanted.pixels().end(), output.pixels().begin()),
                "Verify every image pixel in the application output");
        std::printf("Portable WSnip.exe --scroll and Save as: %d x %d, %zu identical pixels.\n", output.width(), output.height(), output.pixels().size());
    } catch(const std::exception& e) {std::fprintf(stderr,"%s\n",e.what());code=1;}
    for(auto clsname:{L"WSnip.Selection",L"WSnip.Pin",L"WSnip.TrayHost"}) if(auto wnd=owned(clsname,proc.dwProcessId,50)) PostMessageW(wnd,WM_CLOSE,0,0);
    if(WaitForSingleObject(proc.hProcess,2000)==WAIT_TIMEOUT) TerminateProcess(proc.hProcess,1);
    CloseHandle(proc.hProcess); DestroyWindow(source); CoUninitialize(); return code;
}
