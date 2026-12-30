#include "win/clip_reader.hpp"
#include "win/recording_session.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"
#include "hosted-desktop/synthetic_view.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <oleacc.h>
#include <cstdio>
#include <stdexcept>
#include <string_view>

using namespace wsnip;
using namespace wsnip::win;

namespace {
void check(bool ok, const char* reason) { if (!ok) throw std::runtime_error(reason); }

// Two periodic axes with different periods make a one-pixel error visible at any edge.
uint32_t pixel(int x, int y) {
    return 0xff000000u | (x % 31 < 12 ? 0x990000 : 0x220000) | (y % 17 < 5 ? 0xcc00 : 0x4400) | 0x33u;
}

bool matches_pattern(const Image& image, Rect region, Point origin) {
    if (image.width() != region.width() || image.height() != region.height()) return false;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (image.row(y)[x] != pixel(region.left - origin.x + x, region.top - origin.y + y)) return false;
        }
    }
    return true;
}

// The last physical pixel changes during pause. Repaint it whenever the
// fixture is exposed, including when the recording controls change state.
struct Marker { Point at; uint32_t color; };
std::optional<Marker> marker;

LRESULT CALLBACK pattern(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg != WM_PAINT) return DefWindowProcW(window, msg, wp, lp);
    PAINTSTRUCT paint{};
    const auto dc = BeginPaint(window, &paint);
    RECT client{};
    GetClientRect(window, &client);
    for (int y = 0; y < client.bottom; y += 17) {
        for (int x = 0; x < client.right; x += 31) {
            for (int dy : {0,5}) for (int dx : {0,12}) {
                const auto value = pixel(x + dx, y + dy);
                SetDCBrushColor(dc, RGB((value >> 16) & 255, (value >> 8) & 255, value & 255));
                RECT cell{x + dx, y + dy, x + (dx ? 31 : 12), y + (dy ? 17 : 5)};
                FillRect(dc, &cell, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            }
        }
    }
    if (marker) {
        const auto color = marker->color;
        SetPixelV(dc, marker->at.x, marker->at.y, RGB((color >> 16) & 255, (color >> 8) & 255, color & 255));
    }
    EndPaint(window, &paint);
    return 0;
}

void pump(RecordingSession& session) {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (session.route(msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

bool until(RecordingSession& session, auto predicate, int timeout = 4500) {
    const auto deadline = GetTickCount64() + timeout;
    do {
        pump(session);
        if (predicate()) return true;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
    } while (GetTickCount64() < deadline);
    return false;
}

std::wstring caption(HWND window) {
    wchar_t text[160]{};
    GetWindowTextW(window, text, static_cast<int>(std::size(text)));
    return text;
}

std::wstring accessible_name(HWND window) {
    ComPtr<IAccessible> acc;
    if (FAILED(AccessibleObjectFromWindow(window, static_cast<DWORD>(OBJID_CLIENT), IID_IAccessible,
                                          reinterpret_cast<void**>(acc.GetAddressOf())))) return {};
    VARIANT self{};
    self.vt = VT_I4;
    self.lVal = CHILDID_SELF;
    BSTR value{};
    acc->get_accName(self, &value);
    std::wstring result = value ? value : L"";
    SysFreeString(value);
    return result;
}

void key(RecordingSession& session, WORD vk, bool shift = false, bool control = false) {
    std::array<INPUT, 6> sequence{};
    UINT count{};
    const auto append = [&](WORD code, bool up) {
        auto& event = sequence[count++];
        event.type = INPUT_KEYBOARD;
        event.ki.wVk = code;
        event.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
    };
    if (control) append(VK_CONTROL, false);
    if (shift) append(VK_SHIFT, false);
    append(vk, false);
    append(vk, true);
    if (shift) append(VK_SHIFT, true);
    if (control) append(VK_CONTROL, true);
    check(SendInput(count, sequence.data(), sizeof(INPUT)) == count, "Send native keyboard input");
    MsgWaitForMultipleObjects(0, nullptr, FALSE, 100, QS_INPUT);
    pump(session);
}

void drag(RecordingSession& session, Point start, Point end, HWND editor) {
    check(SetCursorPos(start.x, start.y) != FALSE, "Place cursor on the recording area");
    check(until(session, [&] { return WindowFromPoint({start.x, start.y}) == editor; }), "Editor receives input over the selection and grips");
    INPUT click{};
    click.type = INPUT_MOUSE;
    click.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    check(SendInput(1, &click, sizeof(click)) && until(session, [&] { return GetCapture() == editor; }), "Grab the recording area");
    check(SetCursorPos(end.x, end.y) != FALSE, "Move to the adjustment destination");
    click.mi.dwFlags = MOUSEEVENTF_LEFTUP;
    check(SendInput(1, &click, sizeof(click)) && until(session, [&] { return GetCapture() != editor; }), "Release the recording area");
}

void choose_option(HWND panel, int id, int row) {
    const auto combo = GetDlgItem(panel, id);
    check(IsWindowEnabled(combo) && SendMessageW(combo, CB_SETCURSEL, row, 0) == row, "Choose an available recording option");
    SendMessageW(panel, WM_COMMAND, MAKEWPARAM(id, CBN_SELCHANGE), reinterpret_cast<LPARAM>(combo));
}

void check_choice_widths(HWND panel, bool drawing = false) {
    const auto dpi = static_cast<int>(GetDpiForWindow(panel));
    for (int id = drawing ? 528 : 330; id <= (drawing ? 529 : 333); ++id) {
        const auto control = GetDlgItem(panel, id);
        RECT area{};
        check(GetClientRect(control, &area) != FALSE, "Measure the recording picker");
        const auto dc = GetDC(control);
        check(dc != nullptr, "Measure the recording picker font");
        const auto old = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(control, WM_GETFONT, 0, 0)));
        const auto count = SendMessageW(control, CB_GETCOUNT, 0, 0);
        bool fits = count > 0;
        for (int index = 0; index < count && fits; ++index) {
            const auto length = SendMessageW(control, CB_GETLBTEXTLEN, index, 0);
            wchar_t value[64]{};
            RECT text{};
            fits = length > 0 && length < static_cast<LRESULT>(std::size(value)) &&
                   SendMessageW(control, CB_GETLBTEXT, index, reinterpret_cast<LPARAM>(value)) == length &&
                   DrawTextW(dc, value, static_cast<int>(length), &text, DT_CALCRECT | DT_NOPREFIX | DT_SINGLELINE) &&
                   text.right + MulDiv(9, dpi, 96) + MulDiv(24, dpi, 96) <= area.right;
        }
        if (old) SelectObject(dc, old);
        ReleaseDC(control, dc);
        check(fits, "Every recording option must fit to the left of the dropdown arrow");
    }
}

void verify_options(HWND host, Point origin, bool chinese, bool views) {
    const Rect initial{origin.x + 60, origin.y + 85, origin.x + 320, origin.y + 252};
    Preferences prefs;
    prefs.language = chinese ? Language::Chinese : Language::English;
    prefs.appearance = chinese ? Appearance::Dark : Appearance::Light;
    prefs.recording_format = RecordingFormat::Gif;
    prefs.recording_defaults = {GifRecordingPreset::Crisp, RecordingQuality::Standard, RecordingFrameRate::Fps60};
    bool allow_save = true;
    RecordingSession session(host, initial, prefs, {}, [&](RecordingFormat) { return allow_save; });
    check(session.open(), "Open the recording presets");
    const auto panel = session.window();
    session.focus_controls();
    const auto field = [panel](int id) { return GetDlgItem(panel, id); };
    const auto row = [&](int id) { return SendMessageW(field(id), CB_GETCURSEL, 0, 0); };
    const auto select = [&](int id, int index) { choose_option(panel, id, index); };
    const std::wstring prefix = chinese ? L"zh-dark-" : L"en-light-";
    check(row(330) == 1 && row(331) == 2 && caption(field(332)) == L"15 FPS" && row(333) == 0,
          "Open the GIF preset selected in General without MP4 audio");
    check_choice_widths(panel);
    if (views) desktop_test::save_view(panel, prefix + L"gif-panel");
    select(330, 0);
    check(row(331) == 0 && row(332) == 1 && row(333) == 0, "Load MP4 quality and frame rate with silent audio");
    check_choice_widths(panel);
    if (views) desktop_test::save_view(panel, prefix + L"video-panel");
    select(331, 2);
    select(332, 2);
    select(333, 2); // Selection only. This fixture never starts recording.
    select(330, 1);
    check(row(331) == 2 && !IsWindowEnabled(field(332)) && !IsWindowEnabled(field(333)) && row(333) == 0,
          "Switching to GIF hides the MP4 microphone selection");
    int index = 0;
    for (const auto& preset : gif_recording_profiles) {
        select(331, index++);
        check(caption(field(332)) == std::to_wstring(preset.fps) + L" FPS" &&
              caption(field(331)).find(std::to_wstring(preset.long_side)) != std::wstring::npos,
              "Show the correct long edge and effective frame rate of each silent GIF preset");
    }
    select(331, 0);
    allow_save = false;
    select(330, 0);
    check(row(330) == 1 && row(331) == 0 && caption(field(332)) == L"10 FPS" && row(333) == 0,
          "A rejected format change must restore every GIF control");
    allow_save = true;
    select(330, 0);
    check(row(331) == 2 && row(332) == 2 && row(333) == 2 && IsWindowEnabled(field(332)) && IsWindowEnabled(field(333)),
          "Keep MP4 choices separate from the GIF options in this session");
    check(session.temporary().empty(), "Inspect options without opening an output file");
}

void check_live_bar(HWND panel, Rect region, const Preferences& prefs, bool paused, bool drawing) {
    if (drawing) check_choice_widths(panel, true);
    RECT client{}, bounds{};
    const int dpi = static_cast<int>(GetDpiForWindow(panel));
    check(GetClientRect(panel, &client) && GetWindowRect(panel, &bounds) &&
          client.right == dip(432, dpi) && client.bottom == dip(drawing ? 98 : 44, dpi) && intersect(region, rect(bounds)).empty(),
          "Keep the live bar outside the selected pixels, including when opening the drawing tools");
    const auto start = paused ? prefs.label(L"继续", L"Resume") : prefs.label(L"暂停", L"Pause");
    const auto draw = drawing ? prefs.label(L"退出标注", L"Exit drawing") : prefs.label(L"实时标注", L"Draw");
    const std::array actions{prefs.label(L"点击波纹", L"Click ripples"), prefs.label(L"快捷键提示", L"Shortcut badges"),
                             draw, start, prefs.label(L"裁剪…", L"Trim…"), prefs.label(L"保存", L"Save"),
                             prefs.label(L"取消", L"Cancel"), prefs.label(L"复制", L"Copy")};
    HWND previous{};
    int last = 0;
    for (const auto name : actions) {
        const auto button = FindWindowExW(panel, nullptr, L"BUTTON", name);
        RECT target{};
        check(button && IsWindowVisible(button) && IsWindowEnabled(button) && GetWindowRect(button, &target) &&
              accessible_name(button) == name, "Each recording action is visible, enabled and named");
        MapWindowPoints(nullptr, panel, reinterpret_cast<POINT*>(&target), 2);
        check(target.left >= last && target.right <= client.right && target.top >= 0 && target.bottom <= client.bottom &&
              rect(target).height() >= dip(29, dpi), "No overlapping or clipped recording actions");
        if (previous) check(GetNextDlgTabItem(panel, previous, FALSE) == button, "Tab follows the visual recording actions");
        previous = button;
        last = target.right;
    }
    HWND status{};
    while ((status = FindWindowExW(panel, status, L"STATIC", nullptr)) && !IsWindowVisible(status)) {}
    const auto state = paused ? prefs.label(L"已暂停", L"Paused") : prefs.label(L"录制中", L"Recording");
    check(status && caption(status).find(state) != std::wstring::npos && caption(status).find(L"GIF") != std::wstring::npos,
          "Keep the current state, timer and GIF format accessible while recording");
}

enum class BarRoute { Inspect, QuickKey, AsKey, AsShift, AsAlt };

void hosted_recording(HWND host, Point origin, const std::filesystem::path& staging, bool chinese, BarRoute route) {
    check(desktop_test::hosted_view_desktop(), "Only exercise the recording bar on the disposable desktop");
    const Rect region{origin.x + 60, origin.y + 60, origin.x + 320, origin.y + 212};
    SetForegroundWindow(host);
    DwmFlush();
    check(matches_pattern(capture_screen(region), region, origin), "Only record the fixture pixels");
    Preferences prefs;
    prefs.language = chinese ? Language::Chinese : Language::English;
    prefs.appearance = chinese ? Appearance::Dark : Appearance::Light;
    prefs.recording_format = RecordingFormat::Gif;
    prefs.recording_cursor = false;
    prefs.folder = staging.parent_path() / L"clips";
    const std::wstring prefix = chinese ? L"zh-dark-record-" : L"en-light-record-";
    RecordingSession session(host, region, prefs, staging, [](RecordingFormat) { return true; });
    check(session.open(), "Open a silent GIF session for the synthetic panel");
    const auto panel = session.window();
    const auto button = [&](const wchar_t* zh, const wchar_t* en) {
        return FindWindowExW(panel, nullptr, L"BUTTON", prefs.label(zh, en));
    };
    const auto click = [&](HWND action, WORD modifier = 0) {
        RECT r{};
        check(action && GetWindowRect(action, &r), "Locate the recording action");
        const auto at = handle_point(rect(r), Handle::None);
        check(SetCursorPos(at.x, at.y) && WindowFromPoint({at.x, at.y}) == action, "Hit the recording action");
        INPUT clicks[4]{};
        clicks[0].type = clicks[3].type = INPUT_KEYBOARD;
        clicks[0].ki.wVk = clicks[3].ki.wVk = modifier;
        clicks[3].ki.dwFlags = KEYEVENTF_KEYUP;
        clicks[1].type = clicks[2].type = INPUT_MOUSE;
        clicks[1].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
        clicks[2].mi.dwFlags = MOUSEEVENTF_LEFTUP;
        const UINT count = modifier ? 4 : 2;
        check(SendInput(count, clicks + (modifier ? 0 : 1), sizeof(INPUT)) == count, "Press a recording action");
    };
    const auto view = [&](const wchar_t* name) {
        check(SetCursorPos(origin.x + 2, origin.y + 2) != FALSE, "Move away from recorded pixels and controls");
        session.focus_controls();
        check(until(session, [&] { return GetForegroundWindow() == panel; }), "Focus the recording fixture");
        SetFocus(panel);
        pump(session);
        desktop_test::save_view(panel, prefix + name);
    };
    session.focus_controls();
    check(session.format() == RecordingFormat::Gif && !IsWindowEnabled(GetDlgItem(panel, 333)), "Never open audio for a view");
    const auto start = button(L"录制", L"Record");
    click(start);
    check(until(session, [&] { return button(L"立即录制", L"Start now") == start; }), "Expose Start now during countdown");
    if (route == BarRoute::Inspect) view(L"countdown");
    click(start);
    check(until(session, [&] { return button(L"暂停", L"Pause") == start; }, 8000), "Start immediately");
    check_live_bar(panel, region, prefs, false, false);
    if (route != BarRoute::Inspect) {
        session.focus_controls();
        check(GetForegroundWindow() == panel, "Focus the panel for save commands");
        if (route == BarRoute::QuickKey || route == BarRoute::AsKey)
            key(session, 'S', route == BarRoute::AsKey, true);
        else click(button(L"保存", L"Save"), route == BarRoute::AsAlt ? VK_MENU : VK_SHIFT);
        const bool quick = route == BarRoute::QuickKey;
        check(until(session, [&] { return !IsWindowVisible(panel); }, 8000) && session.status() == S_OK &&
              session.output() == (quick ? RecordingSession::Output::Save : RecordingSession::Output::SaveAs),
              "Route keyboard and modified pointer saves separately");
        std::filesystem::path file;
        check(session.quick_save(file) == quick && (quick ? file.parent_path() == prefs.folder :
              file.empty() && std::filesystem::exists(session.temporary())), "Only quick save may write to the default folder");
        Image decoded;
        check(SUCCEEDED(read_clip_frame(quick ? file : session.temporary(), RecordingFormat::Gif, 0, decoded)) &&
              matches_pattern(decoded, region, origin), "Reopen the complete recording after the save action");
        return;
    }
    view(L"live");
    const auto ripple = button(L"点击波纹", L"Click ripples");
    const auto keys = button(L"快捷键提示", L"Shortcut badges");
    const auto checked = [](HWND child) { return SendMessageW(child, BM_GETCHECK, 0, 0) == BST_CHECKED; };
    check(checked(ripple) && !checked(keys), "Start with separate ripple and badge toggles");
    click(ripple);
    check(until(session, [&] { return !checked(ripple); }), "Toggle ripples with the pointer");
    SetFocus(keys);
    key(session, VK_SPACE);
    check(until(session, [&] { return checked(keys) && !checked(ripple); }), "Enable only shortcut badges with Space");
    click(button(L"实时标注", L"Draw"));
    check(until(session, [&] { return button(L"退出标注", L"Exit drawing") != nullptr; }), "Expand the recording tools");
    check_live_bar(panel, region, prefs, false, true);
    view(L"draw");
    click(start);
    check(until(session, [&] { return button(L"继续", L"Resume") == start; }), "Pause and leave drawing");
    check_live_bar(panel, region, prefs, true, false);
    view(L"paused");
    key(session, VK_SPACE);
    check(until(session, [&] { return button(L"暂停", L"Pause") == start; }), "Resume by keyboard");
    check(!checked(ripple) && checked(keys), "Restore independent HUD switches after resume");
    click(chinese ? button(L"复制", L"Copy") : button(L"裁剪…", L"Trim…"));
    check(until(session, [&] { return !IsWindowVisible(panel); }, 8000) && session.status() == S_OK &&
          session.output() == (chinese ? RecordingSession::Output::Copy : RecordingSession::Output::Edit),
          "Route the real GIF to the copy or editing handoff without touching the clipboard");
    Image frame;
    check(SUCCEEDED(read_clip_frame(session.temporary(), RecordingFormat::Gif, 0, frame)) && matches_pattern(frame, region, origin),
          "Reopen the recorded synthetic region after the handoff");
}

void run(HWND host, Point origin, bool record, const std::filesystem::path& staging) {
    const Rect initial{origin.x + 60, origin.y + 85, origin.x + 320, origin.y + 252};
    if (record) {
        DwmFlush();
        check(matches_pattern(capture_screen(initial), initial, origin), "Synthetic backdrop must be visible before recording");
    }
    Preferences prefs;
    prefs.language = record ? Language::English : Language::Chinese;
    prefs.recording_format = RecordingFormat::Mp4;
    prefs.recording_cursor = false;
    prefs.folder = staging.parent_path() / L"clips";
    RecordingSession session(host, initial, prefs, staging, [](RecordingFormat) { return true; });
    check(session.open(), "Open the native recording session");
    const auto panel = session.window();
    session.focus_controls();
    const auto adjust = FindWindowExW(panel, nullptr, L"Button", prefs.label(L"微调范围", L"Adjust area"));
    const auto start = FindWindowExW(panel, nullptr, L"Button", prefs.label(L"录制", L"Record"));
    check(adjust && start && accessible_name(adjust) == caption(adjust), "Read the localized Adjust area action via MSAA");
    check(GetNextDlgTabItem(panel, start, TRUE) == adjust, "Adjust precedes Record in keyboard traversal");
    const auto choose = [&](int id, int row) { choose_option(panel, id, row); };
    choose(331, 2); choose(332, 1); choose(333, 2);
    if (record) SendMessageW(start, BM_CLICK, 0, 0);
    SendMessageW(adjust, BM_CLICK, 0, 0);
    const auto editor = FindWindowW(L"WSnip.RecordingArea", prefs.label(L"录屏范围", L"Recording area"));
    check(editor && IsWindowVisible(editor) && GetFocus() == start, "Enter adjustment with keyboard focus on Record");
    check(SendDlgItemMessageW(panel, 331, CB_GETCURSEL, 0, 0) == 2 && SendDlgItemMessageW(panel, 332, CB_GETCURSEL, 0, 0) == 1 &&
          SendDlgItemMessageW(panel, 333, CB_GETCURSEL, 0, 0) == 2, "Retain quality, frame rate and microphone before recording");
    if (!record) {
        key(session, VK_TAB, true);
        check(GetFocus() == adjust && accessible_name(adjust) == L"完成微调", "Shift+Tab reaches the localized Done adjusting action");
        key(session, VK_RETURN);
        check(until(session, [&] { return !IsWindow(editor) && IsWindowVisible(panel) && GetFocus() == start; }), "Done adjusting returns to configuration");
        SendMessageW(adjust, BM_CLICK, 0, 0);
        const auto reopened = FindWindowW(L"WSnip.RecordingArea", L"录屏范围");
        check(reopened && GetFocus() == start, "Reopen the recording editor");
        key(session, VK_ESCAPE);
        check(until(session, [&] { return !IsWindowVisible(panel) && !IsWindow(reopened); }) && session.temporary().empty(), "Cancel adjustment before opening a file");
        return;
    }
    const auto before = GetTickCount64();
    check(until(session, [&] { return GetTickCount64() - before >= 3150; }) && IsWindowVisible(editor) && session.temporary().empty(),
          "The interrupted countdown cannot start an encoder");
    choose(330, 1); // GIF disables the selected microphone. No real audio is captured.
    check(!IsWindowEnabled(GetDlgItem(panel, 333)) && SendDlgItemMessageW(panel, 333, CB_GETCURSEL, 0, 0) == 0 &&
          caption(GetDlgItem(panel, 332)) == L"12 FPS", "GIF displays a silent 12 FPS preset before the actual recording");
    auto expected = initial.offset(19, 11);
    const auto center = handle_point(initial, Handle::None);
    drag(session, center, {center.x + 19, center.y + 11}, editor);
    const auto se = handle_point(expected, Handle::SE);
    drag(session, {se.x - 2, se.y - 2}, {se.x + 35, se.y + 17}, editor);
    expected.right += 37; expected.bottom += 19;
    key(session, VK_RIGHT);
    key(session, VK_DOWN, true);
    expected = expected.offset(1, 0); ++expected.bottom;
    const auto size = std::to_wstring(expected.width()) + L" × " + std::to_wstring(expected.height()) + L" px";
    check(until(session, [&] { return FindWindowExW(panel, nullptr, L"Static", size.c_str()); }), "Announce the physical dimensions after mouse and keyboard edits");
    key(session, VK_RETURN);
    check(until(session, [&] { return !IsWindow(editor) && caption(start) == L"Start now" && GetFocus() == start; }), "Discard adjustment overlay before the fresh countdown");
    check(until(session, [&] { return caption(start) == L"Pause"; }, 8000), "Fresh countdown reaches the real capture worker");
    const auto hold = [&](DWORD ms) {
        const auto begin = GetTickCount64();
        check(until(session, [&] { return GetTickCount64() - begin >= ms; }), "Allow the recording worker to sample");
    };
    check_live_bar(panel, expected, prefs, false, false);
    hold(400);
    SendMessageW(start, BM_CLICK, 0, 0);
    check(until(session, [&] { return caption(start) == L"Resume"; }), "Pause the static recording");
    check_live_bar(panel, expected, prefs, true, false);
    const Point corner{expected.right - origin.x - 1, expected.bottom - origin.y - 1};
    const auto update = [&](uint32_t color) {
        marker = Marker{corner, color};
        check(RedrawWindow(host, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW), "Update one pixel of the backdrop");
        DwmFlush();
    };
    update(0xff0080ff); // This intermediate color must never be encoded.
    hold(240);
    update(pixel(corner.x, corner.y) ^ 1);
    SendMessageW(start, BM_CLICK, 0, 0);
    check(until(session, [&] { return caption(start) == L"Pause"; }), "Resume after changing one bit");
    hold(600);
    const auto finish = FindWindowExW(panel, nullptr, L"Button", L"Save");
    check(finish && IsWindowVisible(finish), "Find the recording finish action");
    SendMessageW(finish, BM_CLICK, 0, 0);
    check(until(session, [&] { return !IsWindowVisible(panel); }) && session.status() == S_OK, "Finish the adjusted recording");
    std::filesystem::path saved;
    check(session.quick_save(saved) && saved.parent_path() == prefs.folder && saved.extension() == L".gif",
          "Save the final GIF in the configured folder");
    Image frame;
    check(SUCCEEDED(read_clip_frame(saved, RecordingFormat::Gif, 0, frame)) &&
          frame.width() == expected.width() && frame.height() == expected.height(), "Decode a GIF with the adjusted dimensions");
    check(matches_pattern(frame, expected, origin), "Every exported pixel matches its final screen coordinates");
    GifClipReader decoded;
    check(SUCCEEDED(decoded.open(saved)) && decoded.count() == 2 && decoded.frame(1),
          "Keep only the initial frame and the one-pixel change after resume");
    frame.pixels().back() ^= 1;
    check(std::ranges::equal(decoded.image().pixels(), frame.pixels()),
          "The resumed frame preserves every other pixel and never shows the paused color");
    std::puts("Paused GIF: two frames, one changed bit, no intermediate paused frame");
    std::printf("Decoded %d x %d GIF, %d pixels match their adjusted screen coordinates\n", frame.width(), frame.height(), frame.width()*frame.height());
}
} // namespace

int main(int argc, char** argv) {
    const bool views = argc == 2 && std::string_view(argv[1]) == "--hosted-views";
    if (views) {
        if (!desktop_test::hosted_view_desktop() || !SetEnvironmentVariableW(L"WSNIP_QA_ALLOW_CAPTURE", L"1")) return 2;
    } else if (argc != 1 || !GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0)) return 77;
    try {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        check(SUCCEEDED(OleInitialize(nullptr)), "Initialize desktop COM");
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_WIN95_CLASSES};
        InitCommonControlsEx(&controls);
        const auto work = work_area(screen_cursor());
        WNDCLASSW cls{};
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpfnWndProc = pattern;
        cls.lpszClassName = L"WSnip.Test.RecordingPattern";
        check(RegisterClassW(&cls) != 0, "Register synthetic backdrop");
        // Keep other applications below the pattern while the recording controls have focus.
        const auto host = CreateWindowExW(WS_EX_TOPMOST, cls.lpszClassName, L"WSnip recording test", WS_POPUP | WS_VISIBLE,
            work.left + 20, work.top + 25, 480, 330, nullptr, nullptr, cls.hInstance, nullptr);
        check(host != nullptr, "Open the synthetic backdrop");
        SetForegroundWindow(host); UpdateWindow(host); DwmFlush();
        POINT client{};
        check(ClientToScreen(host, &client) != FALSE, "Locate the pattern in physical screen pixels");
        const Point origin{client.x, client.y};
        if (views) check(SetCursorPos(work.left + 2, work.top + 2) != FALSE, "Leave the private panel");
        verify_options(host, origin, true, views);
        verify_options(host, origin, false, views);
        std::puts("Bilingual GIF and MP4 options, frame rates and format rollback passed");
        const auto folder = std::filesystem::temp_directory_path() / (L"WSnip-area-test-" +
                            std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
        check(std::filesystem::create_directory(folder), "Create the isolated test export directory");
        struct Cleanup {
            std::filesystem::path folder;
            ~Cleanup() { std::error_code error; std::filesystem::remove_all(folder, error); }
        } cleanup{folder};
        const auto staging = folder / L"session";
        if (views) {
            for (bool chinese : {false, true}) {
                hosted_recording(host, origin, staging, chinese, BarRoute::Inspect);
                check(!std::filesystem::exists(staging.wstring() + L".gif"), "Remove the hosted GIF");
            }
            for (auto route : {BarRoute::QuickKey, BarRoute::AsKey, BarRoute::AsShift, BarRoute::AsAlt})
                hosted_recording(host, origin, staging, route == BarRoute::AsAlt, route);
            std::puts("Recording Ctrl+S, Ctrl+Shift+S, Shift-click and Alt-click passed");
            std::puts("Bilingual recording bar, HUD switches, drawing, pause, resume and both handoffs passed");
            DestroyWindow(host);
            OleUninitialize();
            return 0;
        }
        run(host, origin, false, staging);
        run(host, origin, true, staging);
        check(!std::filesystem::exists(staging.wstring() + L".gif"), "Remove the test recording on session teardown");
        DestroyWindow(host); OleUninitialize();
        std::puts("WSnip recording area desktop tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s (Win32 %lu)\n", error.what(), GetLastError());
        return 1;
    }
}
