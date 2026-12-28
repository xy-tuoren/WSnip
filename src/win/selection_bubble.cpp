#include "win/selection_bubble.hpp"

#include "win/result_window_frame.hpp"
#include "win/screen.hpp"
#include "win/selection_action_settings.hpp"
#include "win/selection_view.hpp"
#include "win/translation_selection.hpp"
#include "win/ui_theme.hpp"

#include <commctrl.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cwctype>
#include <utility>

namespace wsnip::win {
namespace {
constexpr auto bubble_class = L"WSnip.SelectionBubble";
constexpr WPARAM injected_pointer = 1u << 16;
constexpr UINT_PTR hide_timer = 1;
constexpr UINT_PTR action_after_focus_timer = 2;
constexpr UINT bubble_focus_keyboard = WM_APP + 1;
constexpr UINT bubble_dismiss_keyboard = WM_APP + 2;
constexpr UINT initial_timeout = 4500;
constexpr UINT leave_timeout = 1800;
constexpr UINT menu_timeout = 1500;

bool modifier_suppressed() {
    return (GetAsyncKeyState(VK_CONTROL) < 0) || (GetAsyncKeyState(VK_MENU) < 0) ||
           (GetAsyncKeyState(VK_LWIN) < 0) || (GetAsyncKeyState(VK_RWIN) < 0);
}

POINT position_from(LPARAM value) {
    const auto bits = std::bit_cast<uint64_t>(value);
    return {std::bit_cast<LONG>(static_cast<uint32_t>(bits)), std::bit_cast<LONG>(static_cast<uint32_t>(bits >> 32))};
}

HWND focus_for(HWND window) {
    if (!window || GetForegroundWindow() != window) return nullptr;
    DWORD process{};
    const auto thread = GetWindowThreadProcessId(window, &process);
    if (!thread || process == GetCurrentProcessId()) return nullptr;
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    return GetGUIThreadInfo(thread, &info) ? info.hwndFocus : nullptr;
}

bool apply_round_region(HWND window, int diameter) {
    const auto shape = CreateEllipticRgn(0, 0, diameter, diameter);
    if (!shape) return false;
    if (SetWindowRgn(window, shape, TRUE)) return true; // The window owns the region on success.
    DeleteObject(shape);
    return false;
}

std::wstring user_profile_directory() {
    PWSTR raw{};
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, KF_FLAG_DEFAULT, nullptr, &raw)) && raw) {
        std::wstring result(raw);
        CoTaskMemFree(raw);
        return result;
    }
    wchar_t buffer[MAX_PATH]{};
    const DWORD len = GetEnvironmentVariableW(L"USERPROFILE", buffer, static_cast<DWORD>(std::size(buffer)));
    if (len > 0 && len < std::size(buffer)) return std::wstring(buffer, len);
    return {};
}

std::optional<SelectionPathProbe> probe_windows_fs_path(std::wstring_view candidate) {
    if (candidate.size() < 3 || candidate.starts_with(L"\\\\") || candidate[1] != L':' ||
        (candidate[2] != L'\\' && candidate[2] != L'/')) {
        return std::nullopt;
    }
    const wchar_t drive_letter = candidate[0];
    if (!((drive_letter >= L'A' && drive_letter <= L'Z') || (drive_letter >= L'a' && drive_letter <= L'z')))
        return std::nullopt;

    const wchar_t root[4]{drive_letter, L':', L'\\', L'\0'};
    const UINT drive_type = GetDriveTypeW(root);
    // Never probe remote/network shares on selection to avoid UI stalls or SMB auth leakage.
    if (drive_type != DRIVE_FIXED && drive_type != DRIVE_REMOVABLE && drive_type != DRIVE_RAMDISK)
        return std::nullopt;

    const std::wstring path_str(candidate);
    const DWORD attrs = GetFileAttributesW(path_str.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return std::nullopt;
    const bool is_dir = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;

    std::wstring resolved = path_str;
    const HANDLE handle = CreateFileW(path_str.c_str(), 0,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle != INVALID_HANDLE_VALUE) {
        std::wstring final_buf(MAX_PATH, L'\0');
        DWORD needed = GetFinalPathNameByHandleW(handle, final_buf.data(), static_cast<DWORD>(final_buf.size()), FILE_NAME_NORMALIZED);
        if (needed >= final_buf.size()) {
            final_buf.resize(needed + 1, L'\0');
            needed = GetFinalPathNameByHandleW(handle, final_buf.data(), static_cast<DWORD>(final_buf.size()), FILE_NAME_NORMALIZED);
        }
        CloseHandle(handle);
        if (needed > 0 && needed < final_buf.size()) {
            final_buf.resize(needed);
            if (final_buf.starts_with(L"\\\\?\\UNC\\")) return std::nullopt; // Resolved symlink to network share!
            if (final_buf.starts_with(L"\\\\?\\")) final_buf.erase(0, 4);
            resolved = std::move(final_buf);
        }
    }

    bool is_executable = false;
    if (!is_dir) {
        DWORD bin_type{};
        if (GetBinaryTypeW(resolved.c_str(), &bin_type)) is_executable = true;
    }
    return SelectionPathProbe{is_dir, is_executable, std::move(resolved)};
}

std::wstring truncate_preview(std::wstring_view text, size_t max_chars) {
    if (text.size() <= max_chars) return std::wstring(text);
    return std::wstring(text.substr(0, max_chars)) + L"…";
}

void draw_selection_action_icon(Painter& pen, const SelectionResolvedAction& action, Point center, int dpi,
                                D2D1_COLOR_F ink, const UiTheme& theme) {
    const float s = dpi / 96.0f;
    const float stroke = std::max(1.25f, 1.45f * s);
    auto& target = pen.target();
    const auto p = [&](float dx, float dy) {
        return D2D1::Point2F(center.x + dx * s, center.y + dy * s);
    };

    switch (action.kind) {
    case ResolvedActionKind::PinColor: {
        const float r = 6.2f * s;
        pen.circle(center, r, color(action.color));
        pen.ring(center, r, theme.contrast ? ink : theme.border_strong, std::max(1.0f, 1.1f * s));
        return;
    }
    case ResolvedActionKind::OpenUrl: {
        // External link arrow leaving a rounded square.
        const D2D1_RECT_F box_r = D2D1::RectF(center.x - 5.5f * s, center.y - 3.5f * s, center.x + 2.5f * s, center.y + 5.5f * s);
        target.DrawRoundedRectangle(D2D1::RoundedRect(box_r, 1.6f * s, 1.6f * s), pen.brush(ink), stroke);
        target.DrawLine(p(-0.5f, 0.5f), p(5.5f, -5.5f), pen.brush(ink), stroke);
        target.DrawLine(p(1.5f, -5.5f), p(5.5f, -5.5f), pen.brush(ink), stroke);
        target.DrawLine(p(5.5f, -5.5f), p(5.5f, -1.5f), pen.brush(ink), stroke);
        return;
    }
    case ResolvedActionKind::OpenDirectory:
    case ResolvedActionKind::RevealInExplorer: {
        // Folder outline.
        const D2D1_RECT_F body = D2D1::RectF(center.x - 6.0f * s, center.y - 2.5f * s, center.x + 6.0f * s, center.y + 5.0f * s);
        target.DrawRoundedRectangle(D2D1::RoundedRect(body, 1.5f * s, 1.5f * s), pen.brush(ink), stroke);
        target.DrawLine(p(-5.5f, -2.5f), p(-4.2f, -5.0f), pen.brush(ink), stroke);
        target.DrawLine(p(-4.2f, -5.0f), p(-0.5f, -5.0f), pen.brush(ink), stroke);
        target.DrawLine(p(-0.5f, -5.0f), p(0.8f, -2.5f), pen.brush(ink), stroke);
        return;
    }
    case ResolvedActionKind::OpenFile: {
        // Document sheet with folded corner.
        const D2D1_RECT_F doc = D2D1::RectF(center.x - 4.8f * s, center.y - 6.0f * s, center.x + 4.8f * s, center.y + 6.0f * s);
        target.DrawRoundedRectangle(D2D1::RoundedRect(doc, 1.4f * s, 1.4f * s), pen.brush(ink), stroke);
        target.DrawLine(p(-2.2f, -1.0f), p(2.2f, -1.0f), pen.brush(ink), stroke);
        target.DrawLine(p(-2.2f, 2.2f), p(1.6f, 2.2f), pen.brush(ink), stroke);
        return;
    }
    case ResolvedActionKind::PinImageFile: {
        // Image frame with mountain & sun.
        const D2D1_RECT_F frame = D2D1::RectF(center.x - 6.0f * s, center.y - 5.0f * s, center.x + 6.0f * s, center.y + 5.0f * s);
        target.DrawRoundedRectangle(D2D1::RoundedRect(frame, 1.6f * s, 1.6f * s), pen.brush(ink), stroke);
        target.FillEllipse(D2D1::Ellipse(p(-2.5f, -2.0f), 1.2f * s, 1.2f * s), pen.brush(ink));
        target.DrawLine(p(-4.5f, 3.5f), p(-0.5f, -0.5f), pen.brush(ink), stroke);
        target.DrawLine(p(-0.5f, -0.5f), p(2.0f, 2.0f), pen.brush(ink), stroke);
        target.DrawLine(p(1.2f, 1.2f), p(3.2f, -0.8f), pen.brush(ink), stroke);
        target.DrawLine(p(3.2f, -0.8f), p(5.0f, 3.5f), pen.brush(ink), stroke);
        return;
    }
    case ResolvedActionKind::CopyMenu: {
        // Crisp compact downward chevron next to Copy.
        const float ch_stroke = std::max(1.2f, 1.35f * s);
        target.DrawLine(p(-3.0f, -1.4f), p(0.0f, 1.8f), pen.brush(ink), ch_stroke);
        target.DrawLine(p(0.0f, 1.8f), p(3.0f, -1.4f), pen.brush(ink), ch_stroke);
        return;
    }
    case ResolvedActionKind::Standard:
        break;
    }

    switch (action.standard) {
    case SelectionActionKind::Translate:
        draw_tool_icon(pen, Item::Translate, center, dpi, ink);
        return;
    case SelectionActionKind::Copy:
        draw_tool_icon(pen, Item::Copy, center, dpi, ink);
        return;
    case SelectionActionKind::Pin:
        draw_tool_icon(pen, Item::Pin, center, dpi, ink);
        return;
    case SelectionActionKind::Shelf:
        draw_tool_icon(pen, Item::Shelve, center, dpi, ink);
        return;
    case SelectionActionKind::Search: {
        // Magnifying glass.
        target.DrawEllipse(D2D1::Ellipse(p(-1.5f, -1.5f), 4.4f * s, 4.4f * s), pen.brush(ink), stroke);
        target.DrawLine(p(1.8f, 1.8f), p(5.8f, 5.8f), pen.brush(ink), stroke * 1.15f);
        return;
    }
    case SelectionActionKind::Polish: {
        // 4-point sparkle star.
        target.DrawLine(p(0.0f, -6.2f), p(0.0f, 6.2f), pen.brush(ink), stroke);
        target.DrawLine(p(-6.2f, 0.0f), p(6.2f, 0.0f), pen.brush(ink), stroke);
        target.DrawLine(p(-3.2f, -3.2f), p(3.2f, 3.2f), pen.brush(ink), stroke * 0.85f);
        target.DrawLine(p(-3.2f, 3.2f), p(3.2f, -3.2f), pen.brush(ink), stroke * 0.85f);
        return;
    }
    case SelectionActionKind::Explain: {
        // Lightbulb / insight icon.
        target.DrawEllipse(D2D1::Ellipse(p(0.0f, -1.8f), 4.0f * s, 4.0f * s), pen.brush(ink), stroke);
        target.DrawLine(p(-2.2f, 3.8f), p(2.2f, 3.8f), pen.brush(ink), stroke);
        target.DrawLine(p(-1.5f, 6.0f), p(1.5f, 6.0f), pen.brush(ink), stroke);
        return;
    }
    case SelectionActionKind::Speak: {
        // Speaker cone + sound wave.
        target.DrawLine(p(-5.5f, -2.0f), p(-2.5f, -2.0f), pen.brush(ink), stroke);
        target.DrawLine(p(-2.5f, -2.0f), p(0.8f, -5.0f), pen.brush(ink), stroke);
        target.DrawLine(p(0.8f, -5.0f), p(0.8f, 5.0f), pen.brush(ink), stroke);
        target.DrawLine(p(0.8f, 5.0f), p(-2.5f, 2.0f), pen.brush(ink), stroke);
        target.DrawLine(p(-2.5f, 2.0f), p(-5.5f, 2.0f), pen.brush(ink), stroke);
        target.DrawLine(p(-5.5f, 2.0f), p(-5.5f, -2.0f), pen.brush(ink), stroke);
        target.DrawLine(p(3.2f, -2.5f), p(4.2f, 0.0f), pen.brush(ink), stroke);
        target.DrawLine(p(4.2f, 0.0f), p(3.2f, 2.5f), pen.brush(ink), stroke);
        target.DrawLine(p(5.2f, -4.2f), p(6.4f, 0.0f), pen.brush(ink), stroke);
        target.DrawLine(p(6.4f, 0.0f), p(5.2f, 4.2f), pen.brush(ink), stroke);
        return;
    }
    default:
        draw_tool_icon(pen, Item::Translate, center, dpi, ink);
        return;
    }
}
} // namespace

SelectionBubble* SelectionBubble::listener_{};

SelectionBubble::~SelectionBubble() { enable(nullptr, false); }

std::wstring process_name_for_window(HWND window) {
    if (!window) return {};
    DWORD pid{};
    GetWindowThreadProcessId(window, &pid);
    if (!pid) return {};
    const HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return {};
    std::wstring path(MAX_PATH, L'\0');
    DWORD len = static_cast<DWORD>(path.size());
    if (!QueryFullProcessImageNameW(proc, 0, path.data(), &len)) {
        CloseHandle(proc);
        return {};
    }
    CloseHandle(proc);
    path.resize(len);
    const auto slash = path.find_last_of(L"\\/");
    return slash == path.npos ? path : path.substr(slash + 1);
}

std::vector<std::wstring> candidate_workspace_roots(HWND source_window, std::wstring_view home) {
    std::vector<std::wstring> roots;
    const auto add_unique = [&](std::wstring path) {
        while (path.size() > 3 && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
        if (path.size() < 3) return;
        if (std::ranges::find(roots, path) == roots.end()) roots.push_back(std::move(path));
    };
    if (source_window) {
        wchar_t title_buf[512]{};
        const int len = GetWindowTextW(source_window, title_buf, static_cast<int>(std::size(title_buf)));
        if (len > 0) {
            const std::wstring_view title(title_buf, static_cast<size_t>(len));
            // 1) Look for any explicit drive-rooted path in the window title (e.g. Terminal / Explorer / editor title).
            for (size_t i = 0; i + 2 < title.size(); ++i) {
                const wchar_t c = title[i];
                if (((c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z')) &&
                    title[i + 1] == L':' && (title[i + 2] == L'\\' || title[i + 2] == L'/')) {
                    size_t end = i + 3;
                    while (end < title.size() && title[end] != L'>' && title[end] != L'|' &&
                           title[end] != L'"' && title[end] != L'\r' && title[end] != L'\n') {
                        if (title[end] == L' ' && end + 2 < title.size() && title[end + 1] == L'-' && title[end + 2] == L' ') break;
                        ++end;
                    }
                    std::wstring candidate(title.substr(i, end - i));
                    while (!candidate.empty() && candidate.back() == L' ') candidate.pop_back();
                    if (const auto hit = probe_windows_fs_path(candidate)) {
                        if (hit->is_directory) {
                            add_unique(hit->resolved_path);
                        } else {
                            const auto slash = hit->resolved_path.find_last_of(L"\\/");
                            if (slash != std::wstring::npos && slash >= 2)
                                add_unique(hit->resolved_path.substr(0, slash));
                        }
                    }
                }
            }
            // 2) Extract short folder names from "file - FolderName - App" editor titles and check common local code roots.
            if (!home.empty()) {
                std::wstring home_clean(home);
                while (home_clean.size() > 3 && (home_clean.back() == L'\\' || home_clean.back() == L'/')) home_clean.pop_back();
                const std::array<std::wstring, 6> bases{
                    home_clean + L"\\code",
                    home_clean + L"\\Code",
                    home_clean + L"\\Projects",
                    home_clean + L"\\source\\repos",
                    home_clean + L"\\Documents",
                    home_clean + L"\\Desktop",
                };
                size_t start = 0;
                while (start < title.size() && roots.size() < 8) {
                    size_t sep = title.find(L" - ", start);
                    const auto segment = sep == title.npos ? title.substr(start) : title.substr(start, sep - start);
                    start = sep == title.npos ? title.size() : sep + 3;
                    if (segment.empty() || segment.size() > 80 ||
                        segment.find_first_of(L"\\/:*?\"<>|") != segment.npos) continue;
                    for (const auto& base : bases) {
                        const std::wstring probe_dir = base + L"\\" + std::wstring(segment);
                        if (const auto hit = probe_windows_fs_path(probe_dir); hit && hit->is_directory) {
                            add_unique(hit->resolved_path);
                            break;
                        }
                    }
                }
            }
        }
    }
    return roots;
}

std::optional<SelectionLocalPath> SelectionBubble::revalidate_local_path(std::wstring_view raw_path, HWND source_window) {
    const auto home = user_profile_directory();
    if (auto direct = detect_selection_local_path(raw_path, home, probe_windows_fs_path)) {
        return direct;
    }
    if (source_window) {
        if (const auto rel = parse_selection_relative_path(raw_path)) {
            const auto roots = candidate_workspace_roots(source_window, home);
            if (!roots.empty()) {
                return resolve_selection_relative_path(*rel, roots, probe_windows_fs_path);
            }
        }
    }
    return std::nullopt;
}

bool SelectionBubble::enable(HWND host, bool enabled) {
    if (!enabled) {
        if (mouse_) UnhookWindowsHookEx(std::exchange(mouse_, nullptr));
        if (foreground_) UnhookWinEvent(std::exchange(foreground_, nullptr));
        if (listener_ == this) listener_ = nullptr;
        dismiss();
        down_.reset();
        click_.reset();
        click_count_ = 0;
        host_ = nullptr;
        return true;
    }
    if (mouse_) return true;
    if (!host || listener_) return false;
    host_ = host;
    listener_ = this;
    mouse_ = SetWindowsHookExW(WH_MOUSE_LL, mouse_hook, GetModuleHandleW(nullptr), 0);
    foreground_ = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, foreground_hook, 0, 0,
                                  WINEVENT_OUTOFCONTEXT);
    if (mouse_ && foreground_) return true;
    enable(nullptr, false);
    return false;
}

LRESULT CALLBACK SelectionBubble::mouse_hook(int code, WPARAM event, LPARAM data) {
    if (code == HC_ACTION && listener_ && (event == WM_LBUTTONDOWN || event == WM_LBUTTONUP ||
                                           event == WM_RBUTTONDOWN || event == WM_MOUSEWHEEL)) {
        const auto& input = *reinterpret_cast<const MSLLHOOKSTRUCT*>(data);
        const auto point = input.pt;
        const auto delivered = event | ((input.flags & LLMHF_INJECTED) ? injected_pointer : 0);
        const auto bits = uint64_t(static_cast<uint32_t>(point.x)) | (uint64_t(static_cast<uint32_t>(point.y)) << 32);
        PostMessageW(listener_->host_, selection_bubble_pointer, delivered, std::bit_cast<LPARAM>(bits));
    }
    return CallNextHookEx(nullptr, code, event, data);
}

LRESULT CALLBACK SelectionBubble::keyboard_hook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && listener_ && !listener_->window_ && (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN)) {
        // Any further keyboard command supersedes a queued gesture, including a user's own Copy.
        PostMessageW(listener_->host_, selection_bubble_pointer, WM_CANCELMODE, 0);
    }
    if (code == HC_ACTION && listener_ && listener_->window_ && lp &&
        (wp == WM_KEYDOWN || wp == WM_KEYUP || wp == WM_SYSKEYDOWN || wp == WM_SYSKEYUP)) {
        const auto& kb = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp);
        if ((kb.flags & LLKHF_INJECTED) == 0) {
            const bool is_down = (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN);
            const bool is_ctrl = (kb.vkCode == VK_LCONTROL || kb.vkCode == VK_RCONTROL || kb.vkCode == VK_CONTROL);
            if (is_down && kb.vkCode == VK_ESCAPE && !listener_->keyboard_nav_) {
                PostMessageW(listener_->window_, bubble_dismiss_keyboard, 0, 0);
            } else if (is_ctrl) {
                if (is_down) {
                    if ((GetAsyncKeyState(VK_SHIFT) >= 0) && (GetAsyncKeyState(VK_MENU) >= 0))
                        listener_->ctrl_down_clean_ = true;
                } else if (listener_->ctrl_down_clean_) {
                    listener_->ctrl_down_clean_ = false;
                    const ULONGLONG now = GetTickCount64();
                    if (listener_->ctrl_tap_at_ && now - listener_->ctrl_tap_at_ <= 360) {
                        listener_->ctrl_tap_at_ = 0;
                        PostMessageW(listener_->window_, bubble_focus_keyboard, 0, 0);
                    } else {
                        listener_->ctrl_tap_at_ = now;
                    }
                }
            } else {
                listener_->ctrl_down_clean_ = false;
                listener_->ctrl_tap_at_ = 0;
            }
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

void CALLBACK SelectionBubble::foreground_hook(HWINEVENTHOOK hook, DWORD, HWND window, LONG, LONG, DWORD, DWORD time) {
    auto* bar = listener_;
    if (!bar || bar->foreground_ != hook || !window || bar->owns(window) || bar->menu_open_) return;
    const auto* pending = bar->down_ ? &*bar->down_ : bar->queued_ ? &*bar->queued_ : nullptr;
    const auto source = pending ? pending->window : bar->source_;
    if (!source || source == window) return;
    // Ignore an event already in the queue before this press. A switch away and back during a
    // gesture must still invalidate it even if GetForegroundWindow has returned to the source.
    const auto began = pending ? pending->time : bar->inspecting_ ? bar->inspecting_->released : 0;
    if (began && time - static_cast<DWORD>(began) > MAXDWORD / 2) return;
    if (bar->window_ && GetForegroundWindow() == source) return;
    bar->down_.reset();
    bar->click_.reset();
    bar->click_count_ = 0;
    bar->dismiss();
}

void SelectionBubble::preflight(const Gesture& gesture) {
    // At most one UIA read can be pending here. A busy provider must not block the tray thread
    // or cause a later gesture to reuse another application's preflight.
    before_ = {};
    if (!gesture.focus || reading_before_.load()) return;
    reading_before_ = true;
    try {
        std::promise<SelectionSample> promise;
        before_ = promise.get_future();
        before_worker_ = std::jthread([this, gesture, promise = std::move(promise)](std::stop_token stop) mutable {
            SelectionSample sample;
            try { sample = selection_before_gesture(gesture, stop); } catch (...) {}
            promise.set_value(std::move(sample));
            reading_before_ = false;
        });
    } catch (...) {
        before_ = {};
        reading_before_ = false;
    }
}

void SelectionBubble::pointer(WPARAM event, LPARAM coordinates, bool suppressed) {
    if (!mouse_ || menu_open_) return;
    if (event == WM_CANCELMODE) { dismiss(); down_.reset(); click_.reset(); click_count_ = 0; return; }
    const bool injected = (event & injected_pointer) != 0;
    event &= ~injected_pointer;
    const auto position = position_from(coordinates);
    const auto root = GetAncestor(WindowFromPoint(position), GA_ROOT);
    if (owns(root)) return;
    if (suppressed || event == WM_RBUTTONDOWN || event == WM_MOUSEWHEEL) {
        dismiss();
        down_.reset();
        click_.reset();
        click_count_ = 0;
        return;
    }
    if (event == WM_LBUTTONDOWN) {
        dismiss();
        down_.reset();
        if (modifier_suppressed()) {
            click_.reset();
            click_count_ = 0;
            return;
        }
        Gesture gesture;
        gesture.window = root;
        gesture.focus = foreground_text_focus(root);
        if (root && GetWindowThreadProcessId(root, &gesture.process) && gesture.process != GetCurrentProcessId() &&
            GetWindowRect(root, &gesture.bounds)) {
            gesture.time = GetTickCount64();
            gesture.start = gesture.end = position;
            gesture.clipboard_sequence = GetClipboardSequenceNumber();
            gesture.allow_clipboard = !injected && gesture.focus && gesture.clipboard_sequence;
            down_ = gesture;
            preflight(gesture);
        }
        return;
    }
    auto down = std::exchange(down_, std::nullopt);
    RECT bounds{};
    const auto focus = foreground_text_focus(root);
    if (!down || down->window != root || !focus || !GetWindowRect(root, &bounds) ||
        !EqualRect(&bounds, &down->bounds) || modifier_suppressed() || GetTickCount64() - down->time > 20000) {
        click_.reset();
        click_count_ = 0;
        before_worker_.request_stop();
        before_ = {};
        return;
    }
    const auto dpi = monitor_dpi({position.x, position.y});
    const auto distance = std::max(std::abs(position.x - down->start.x), std::abs(position.y - down->start.y));
    const auto prior = click_;
    const bool drag = distance >= dip(6, dpi);
    const bool multi_click = !drag && prior && prior->window == root && down->time - prior->time <= GetDoubleClickTime() &&
        std::abs(position.x - prior->start.x) <= GetSystemMetricsForDpi(SM_CXDOUBLECLK, dpi) &&
        std::abs(position.y - prior->start.y) <= GetSystemMetricsForDpi(SM_CYDOUBLECLK, dpi);
    if (drag) {
        click_.reset();
        click_count_ = 0;
    } else if (multi_click) {
        ++click_count_;
        // Keep tracking through triple-click (line/paragraph selection), then reset after 3.
        if (click_count_ >= 3) {
            click_.reset();
            click_count_ = 0;
        } else {
            click_ = *down;
        }
    } else {
        click_ = *down;
        click_count_ = 1;
        before_worker_.request_stop();
        before_ = {};
        return;
    }
    if (!keyboard_) keyboard_ = SetWindowsHookExW(WH_KEYBOARD_LL, keyboard_hook, GetModuleHandleW(nullptr), 0);
    down->released = GetTickCount64();
    down->multi_click = multi_click;
    down->end = position;
    down->release_sequence = GetClipboardSequenceNumber();
    down->allow_clipboard = down->allow_clipboard && !injected && keyboard_ && down->focus == focus && down->release_sequence;
    if (down->focus != focus) { before_worker_.request_stop(); before_ = {}; }
    down->focus = focus;
    const int radius = dip(16, dpi);
    down->area = {std::min(down->start.x, position.x) - radius, std::min(down->start.y, position.y) - radius,
                  std::max(down->start.x, position.x) + radius, std::max(down->start.y, position.y) + radius};
    queued_ = *down;
    if (!SetTimer(host_, selection_bubble_probe_timer, SelectionInspection::delays_ms.front(), nullptr)) dismiss();
}

void SelectionBubble::probe(bool suppressed) {
    KillTimer(host_, selection_bubble_probe_timer);
    if (!queued_ || !mouse_ || suppressed) { dismiss(); return; }
    if (worker_.joinable()) return; // An interrupted borrow restores the clipboard before finish() restarts us.
    const auto gesture = *std::exchange(queued_, std::nullopt);
    if (!current_selection_window(gesture) || GetTickCount64() - gesture.released > 600) { dismiss(); return; }
    source_ = gesture.window;
    focus_ = gesture.focus;
    inspecting_ = gesture;
    anchor_ = {gesture.end.x, gesture.end.y};
    disregard_result_ = false;
    result_path_.reset();
    try {
        worker_ = std::jthread([this, host = host_, gesture, prior = std::move(before_)](std::stop_token stop) mutable {
            try {
                std::optional<SelectionSample> sample;
                if (prior.valid()) {
                    while (!stop.stop_requested() && prior.wait_for(std::chrono::milliseconds(5)) != std::future_status::ready &&
                           GetTickCount64() - gesture.released < 245) {}
                    if (!stop.stop_requested() && prior.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready)
                        sample = prior.get();
                }
                result_ = selection_after_gesture(gesture, sample ? &*sample : nullptr, stop);
                if (!result_.text.empty() && !stop.stop_requested())
                    result_path_ = revalidate_local_path(result_.text, gesture.window);
            } catch (...) { result_ = {}; }
            PostMessageW(host, selection_bubble_ready, 0, 0);
        });
    } catch (...) { dismiss(); }
}

void SelectionBubble::finish(bool suppressed, const Preferences& prefs) {
    if (!worker_.joinable()) return;
    worker_.join();
    auto result = std::exchange(result_, {});
    auto local_path = std::exchange(result_path_, std::nullopt);
    if (disregard_result_) {
        if (queued_) probe(suppressed);
        return;
    }
    if (!mouse_ || suppressed || !inspecting_ || !current_selection_window(*inspecting_) ||
        (result.clipboard_sequence && result.clipboard_sequence != GetClipboardSequenceNumber())) {
        dismiss();
        return;
    }
    verified_sequence_ = result.clipboard_sequence;
    auto& text = result.text;
    auto resolved = resolve_selection_actions(text, prefs.selection_actions, local_path);
    const bool has_context = std::ranges::any_of(resolved, [](const SelectionResolvedAction& a) { return a.is_context_injected(); });
    if (resolved.empty() || (!has_context && !is_valid_bubble_selection(text))) {
        dismiss();
        return;
    }
    pending_ = std::move(text);
    position_ = prefs.selection_bubble_position;
    compact_preference_ = prefs.selection_bubble_compact;
    primary_slot_index_ = 0;
    dpi_ = monitor_dpi(anchor_);
    if (compact_preference_ && resolved.size() > 1) {
        // Compute provisional bar placement to determine preferred expansion direction near screen edges.
        actions_ = expand_selection_bar_slots(resolved);
        const auto provisional = layout_bar(dpi_);
        const auto work = work_area(anchor_);
        const bool exp_left = selection_bubble_expands_left(provisional.frame, anchor_, work, dip(32, dpi_));
        const auto centered = centered_selection_expansion_order(resolved, exp_left);
        actions_ = expand_selection_bar_slots(centered.actions);
        size_t shifted_primary = centered.primary_index;
        for (size_t i = 0; i < centered.primary_index && i < centered.actions.size(); ++i) {
            if (centered.actions[i].kind == ResolvedActionKind::Standard &&
                centered.actions[i].standard == SelectionActionKind::Copy) {
                ++shifted_primary;
                break;
            }
        }
        primary_slot_index_ = std::min(shifted_primary, actions_.size() - 1);
    } else {
        actions_ = expand_selection_bar_slots(resolved);
    }
    show(prefs);
}

std::optional<SelectionBubble::Source> SelectionBubble::take(WPARAM action_id) {
    std::optional<Source> value;
    if (window_ && !pending_.empty() && (keyboard_nav_ || focus_for(source_) == focus_) &&
        (!verified_sequence_ || GetClipboardSequenceNumber() == verified_sequence_)) {
        SelectionResolvedAction chosen{ResolvedActionKind::Standard, SelectionActionKind::Translate, {}, 0, {}};
        SelectionCopyMode mode = SelectionCopyMode::Plain;
        if (action_id == CopyAppend || action_id == CopySingleLine) {
            chosen = {ResolvedActionKind::Standard, SelectionActionKind::Copy, {}, 0, {}};
            mode = action_id == CopyAppend ? SelectionCopyMode::Append : SelectionCopyMode::SingleLine;
        } else if (action_id >= FirstSlot) {
            const size_t idx = static_cast<size_t>(action_id - FirstSlot);
            if (idx < actions_.size()) chosen = actions_[idx];
        } else if (!actions_.empty()) {
            const auto it = std::ranges::find_if(actions_, [](const SelectionResolvedAction& a) {
                return a.kind == ResolvedActionKind::Standard && a.standard == SelectionActionKind::Translate;
            });
            chosen = it != actions_.end() ? *it : actions_.front();
        }
        value = Source{source_, anchor_, std::move(pending_), std::move(chosen), process_name_for_window(source_), mode, verified_sequence_};
    }
    dismiss();
    return value;
}

void SelectionBubble::dismiss() {
    if (keyboard_) UnhookWindowsHookEx(std::exchange(keyboard_, nullptr));
    ctrl_tap_at_ = 0;
    ctrl_down_clean_ = false;
    keyboard_nav_ = false;
    if (host_) KillTimer(host_, selection_bubble_probe_timer);
    queued_.reset();
    before_worker_.request_stop();
    before_ = {};
    inspecting_.reset();
    verified_sequence_ = 0;
    disregard_result_ = true;
    worker_.request_stop();
    if (window_) DestroyWindow(window_);
    slot_buttons_.clear();
    actions_.clear();
    divider_xs_.clear();
    full_slots_.clear();
    collapsed_ = false;
    primary_slot_index_ = 0;
    compact_frame_ = {};
    expanded_frame_ = {};
    renderer_.Reset();
    graphics_ = {};
    std::wstring{}.swap(pending_);
    source_ = focus_ = nullptr;
    hovered_ = false;
    hovered_slot_ = -1;
    copy_menu_open_ = false;
}

bool SelectionBubble::single_circle_mode() const {
    return actions_.size() == 1;
}

SelectionBubble::SlotGeometry SelectionBubble::layout_bar(int dpi) const {
    SlotGeometry geom{};
    const auto work = work_area(anchor_);
    if (work.empty() || dpi <= 0 || actions_.empty()) return geom;

    if (single_circle_mode()) {
        if (position_ == SelectionBubblePosition::Above) {
            geom.frame = selection_bubble_frame(anchor_, work, dpi);
        } else {
            const int sz = dip(24, dpi);
            geom.frame = selection_bubble_bar_frame(anchor_, work, {sz, sz}, dip(10, dpi), dip(12, dpi), dip(8, dpi), position_);
        }
        geom.total_width = geom.frame.width();
        geom.total_height = geom.frame.height();
        geom.slots.push_back({0, 0, geom.total_width, geom.total_height});
        return geom;
    }

    const int u_pad_x = dip(5, dpi);
    const int u_pad_y = dip(3, dpi);
    const int u_slot = dip(28, dpi);
    const int u_gap = dip(2, dpi);
    const int u_div = dip(9, dpi);
    const int u_h = dip(32, dpi);

    int x = u_pad_x;
    for (size_t i = 0; i < actions_.size(); ++i) {
        const auto& act = actions_[i];
        const int w = act.kind == ResolvedActionKind::CopyMenu ? dip(16, dpi)
                    : (act.kind == ResolvedActionKind::Standard && act.standard == SelectionActionKind::Copy) ? dip(24, dpi)
                    : u_slot;
        geom.slots.push_back({x, u_pad_y, x + w, u_h - u_pad_y});
        x += w;
        if (i + 1 < actions_.size()) {
            if (actions_[i].is_context_injected() != actions_[i + 1].is_context_injected()) {
                geom.divider_xs.push_back(x + u_div / 2);
                x += u_div;
            } else if (actions_[i + 1].kind != ResolvedActionKind::CopyMenu) {
                x += u_gap;
            }
        }
    }
    x += u_pad_x;
    geom.total_width = std::min(x, work.width());
    geom.total_height = std::min(u_h, work.height());

    geom.frame = selection_bubble_bar_frame(anchor_, work, {geom.total_width, geom.total_height},
                                            dip(10, dpi), dip(12, dpi), dip(8, dpi), position_);
    return geom;
}

void SelectionBubble::show(const Preferences& prefs) {
    chinese_ = prefs.chinese();
    appearance_ = prefs.appearance;
    surface_style_ = prefs.surface_style;
    search_engine_ = prefs.selection_search_engine;
    position_ = prefs.selection_bubble_position;
    compact_preference_ = prefs.selection_bubble_compact;
    dpi_ = monitor_dpi(anchor_);
    const auto geom = layout_bar(dpi_);
    if (geom.frame.empty() || !graphics_.open()) { dismiss(); return; }

    full_slots_ = geom.slots;
    collapsed_ = compact_preference_ && actions_.size() > 1;
    Rect initial_frame = geom.frame;
    if (collapsed_) {
        const int compact_sz = dip(26, dpi_);
        compact_frame_ = selection_bubble_compact_frame(geom.frame, {compact_sz, compact_sz});
        const Rect& primary_rc = geom.slots[std::min(primary_slot_index_, geom.slots.size() - 1)];
        const int primary_cx = (primary_rc.left + primary_rc.right) / 2;
        expanded_frame_ = selection_bubble_expanded_frame(compact_frame_, {geom.total_width, geom.total_height},
                                                          primary_cx, work_area(anchor_), dip(8, dpi_));
        initial_frame = compact_frame_;
    } else {
        compact_frame_ = {};
        expanded_frame_ = geom.frame;
    }

    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW type{};
    type.lpfnWndProc = dispatch;
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.lpszClassName = bubble_class;
    if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) { dismiss(); return; }

    if (!CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, type.lpszClassName, L"WSnip",
                         WS_POPUP | WS_CLIPCHILDREN, initial_frame.left, initial_frame.top,
                         initial_frame.width(), initial_frame.height(), host_, nullptr, instance, this)) {
        dismiss();
        return;
    }

    divider_xs_ = geom.divider_xs;
    if (single_circle_mode() || collapsed_) {
        if (!apply_round_region(window_, initial_frame.width())) { dismiss(); return; }
    } else {
        apply_window_chrome(window_, appearance_, surface_style_, SurfaceRole::FloatingPanel, true);
    }

    tooltip_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, TOOLTIPS_CLASSW, nullptr,
        WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
        window_, nullptr, instance, nullptr);
    if (tooltip_) {
        SendMessageW(tooltip_, TTM_SETMAXTIPWIDTH, 0, dip(300, dpi_));
        set_excluded_from_capture(tooltip_);
    }

    slot_buttons_.clear();
    slot_buttons_.reserve(actions_.size());
    for (size_t i = 0; i < actions_.size(); ++i) {
        const auto& action = actions_[i];
        const auto title = resolved_action_title(action, chinese_);
        const bool is_compact_primary = collapsed_ && i == primary_slot_index_;
        const Rect r = is_compact_primary ? Rect{0, 0, initial_frame.width(), initial_frame.height()} : geom.slots[i];
        const DWORD vis = (!collapsed_ || is_compact_primary) ? WS_VISIBLE : 0;
        const UINT id = (single_circle_mode() && !action.is_context_injected() && action.standard == SelectionActionKind::Translate)
            ? Translate : (FirstSlot + static_cast<UINT>(i));
        const auto btn = CreateWindowW(L"BUTTON", title.c_str(), WS_CHILD | vis | WS_TABSTOP | BS_OWNERDRAW,
                                       r.left, r.top, r.width(), r.height(), window_,
                                       reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
        if (!btn || !SetWindowSubclass(btn, button_message, 1, reinterpret_cast<DWORD_PTR>(this))) {
            dismiss();
            return;
        }
        slot_buttons_.push_back(btn);
        if (tooltip_) {
            std::wstring tip_text = title;
            if (action.kind == ResolvedActionKind::CopyMenu ||
                (action.kind == ResolvedActionKind::Standard && action.standard == SelectionActionKind::Copy)) {
                tip_text = selection_has_multiple_lines(pending_)
                    ? prefs.label(L"复制（Alt+点击 追加 · Shift+点击 单行）", L"Copy (Alt+Click append · Shift+Click one line)")
                    : prefs.label(L"复制（Alt+点击 追加复制）", L"Copy (Alt+Click to append)");
            } else if (action.kind == ResolvedActionKind::Standard && action.standard == SelectionActionKind::Shelf) {
                tip_text = prefs.label(L"加入暂存架（不改剪贴板）", L"Add to shelf (keeps clipboard)");
            } else if (action.kind == ResolvedActionKind::Standard && action.standard == SelectionActionKind::Search) {
                tip_text += L" · " + selection_search_engine_title(search_engine_, chinese_);
            } else if (!action.payload.empty()) {
                tip_text += L" · " + truncate_preview(action.payload, 44);
            }
            if (single_circle_mode()) {
                tip_text += prefs.label(L"（右键可自定义或关闭）", L" (right-click to customize or disable)");
            }
            TOOLINFOW tip{};
            tip.cbSize = sizeof(tip);
            tip.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
            tip.hwnd = window_;
            tip.uId = reinterpret_cast<UINT_PTR>(btn);
            tip.lpszText = tip_text.data();
            SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tip));
        }
    }

    if (!schedule_hide(initial_timeout)) { dismiss(); return; }
    set_excluded_from_capture(window_);
    if (!keyboard_) keyboard_ = SetWindowsHookExW(WH_KEYBOARD_LL, keyboard_hook, instance, 0);
    ShowWindow(window_, SW_SHOWNOACTIVATE);
}

void SelectionBubble::expand_from_compact() {
    if (!collapsed_ || !window_ || full_slots_.size() != slot_buttons_.size()) return;
    collapsed_ = false;
    SetWindowRgn(window_, nullptr, FALSE);
    apply_window_chrome(window_, appearance_, surface_style_, SurfaceRole::FloatingPanel, true);
    SetWindowPos(window_, HWND_TOPMOST, expanded_frame_.left, expanded_frame_.top,
                 expanded_frame_.width(), expanded_frame_.height(), SWP_NOACTIVATE);
    for (size_t i = 0; i < slot_buttons_.size(); ++i) {
        const auto& r = full_slots_[i];
        MoveWindow(slot_buttons_[i], r.left, r.top, r.width(), r.height(), FALSE);
        ShowWindow(slot_buttons_[i], SW_SHOWNA);
    }
    hovered_slot_ = static_cast<int>(primary_slot_index_);
    RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
}

void SelectionBubble::activate_keyboard_focus() {
    if (!window_ || slot_buttons_.empty()) return;
    if (collapsed_) expand_from_compact();
    keyboard_nav_ = true;
    KillTimer(window_, hide_timer);
    SetForegroundWindow(window_);
    const size_t focus_idx = std::min(primary_slot_index_, slot_buttons_.size() - 1);
    SetFocus(slot_buttons_[focus_idx]);
    schedule_hide(10000);
    InvalidateRect(window_, nullptr, TRUE);
}

void SelectionBubble::move_keyboard_focus(int delta) {
    if (slot_buttons_.empty()) return;
    const HWND current = GetFocus();
    size_t idx = 0;
    for (size_t i = 0; i < slot_buttons_.size(); ++i) {
        if (slot_buttons_[i] == current) { idx = i; break; }
    }
    const size_t count = slot_buttons_.size();
    const size_t next = (idx + count + static_cast<size_t>(delta % static_cast<int>(count))) % count;
    SetFocus(slot_buttons_[next]);
    schedule_hide(10000);
}

bool SelectionBubble::schedule_hide(UINT delay) {
    hide_deadline_ = GetTickCount64() + delay;
    return SetTimer(window_, hide_timer, delay, nullptr) != 0;
}

void SelectionBubble::paint_bar(HDC dc) {
    RECT client{};
    GetClientRect(window_, &client);
    const auto theme = UiTheme::load(appearance_, surface_style_);
    const HBRUSH bg = CreateSolidBrush(to_colorref(theme.card_bg));
    if (bg) {
        FillRect(dc, &client, bg);
        DeleteObject(bg);
    }
    if (!single_circle_mode() && !collapsed_) {
        const int h = client.bottom - client.top;
        const int pad = dip(7, dpi_);
        const HBRUSH div_brush = CreateSolidBrush(to_colorref(theme.contrast ? theme.border_strong : theme.divider));
        if (div_brush) {
            for (const int x : divider_xs_) {
                RECT line{x, pad, x + std::max(1, dip(1, dpi_)), std::max(pad + 1, h - pad)};
                FillRect(dc, &line, div_brush);
            }
            DeleteObject(div_brush);
        }
        const COLORREF edge = to_colorref(theme.contrast ? theme.border_strong
                                        : (theme.dark ? color(0xff384050) : color(0xffc5cfde)));
        const HBRUSH border = CreateSolidBrush(edge);
        if (border) {
            FrameRect(dc, &client, border);
            DeleteObject(border);
        }
    }
}

void SelectionBubble::draw_slot(const DRAWITEMSTRUCT& button) {
    if (!renderer_) {
        const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
        if (FAILED(graphics_.d2d->CreateDCRenderTarget(&props, &renderer_))) return;
    }
    if (FAILED(renderer_->BindDC(button.hDC, &button.rcItem))) return;

    const auto theme = UiTheme::load(appearance_, surface_style_);
    const bool pressed = (button.itemState & ODS_SELECTED) != 0;
    const bool focused = (button.itemState & ODS_FOCUS) != 0;
    const int width = button.rcItem.right - button.rcItem.left;
    const int height = button.rcItem.bottom - button.rcItem.top;
    const Point center{width / 2, height / 2};
    Painter pen(*renderer_.Get(), graphics_);

    if (single_circle_mode() || collapsed_) {
        const bool active = pressed || hovered_;
        const auto edge = focused || (active && !theme.contrast) ? theme.accent : theme.border_strong;
        auto fill = theme.card_bg;
        auto ink = theme.contrast ? theme.ink_primary : theme.accent;
        if (active && theme.contrast) {
            fill = theme.accent;
            ink = theme.on_accent;
        } else if (active) {
            fill = pressed ? theme.active_soft_fill : theme.hover_fill;
        }
        renderer_->BeginDraw();
        renderer_->Clear(edge);
        const float scale = width / 24.0f;
        const float radius = std::max(0.5f, width / 2.0f - (focused ? 2.0f : 1.0f) * scale);
        renderer_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(width / 2.0f, height / 2.0f), radius, radius), pen.brush(fill));
        if (!actions_.empty()) {
            const size_t icon_idx = collapsed_ ? std::min(primary_slot_index_, actions_.size() - 1) : 0;
            draw_selection_action_icon(pen, actions_[icon_idx], center, MulDiv(width, 96, 24), ink, theme);
        }
        if (FAILED(renderer_->EndDraw())) renderer_.Reset();
        return;
    }

    size_t idx = 0;
    if (button.CtlID >= FirstSlot) idx = static_cast<size_t>(button.CtlID - FirstSlot);
    if (idx >= actions_.size()) return;
    const auto& action = actions_[idx];
    const bool slot_hovered = hovered_slot_ == static_cast<int>(idx);
    const bool menu_active = action.kind == ResolvedActionKind::CopyMenu && copy_menu_open_;
    const bool active = pressed || slot_hovered || menu_active;
    const float scale = dpi_ / 96.0f;
    const Rect bounds{0, 0, width, height};

    renderer_->BeginDraw();
    renderer_->Clear(theme.card_bg);
    if (active) {
        const auto fill = theme.contrast ? theme.accent
                        : (pressed || menu_active ? theme.active_soft_fill : theme.hover_fill);
        pen.round(bounds.inflated(-1), 6.0f * scale, fill);
    }
    if (focused) {
        pen.round_border(bounds.inflated(-1), 6.0f * scale, theme.accent, std::max(1.25f, 1.4f * scale));
    }
    const auto ink = (active && theme.contrast) ? theme.on_accent
                   : (action.is_context_injected() || pressed || menu_active) ? theme.accent
                   : (action.kind == ResolvedActionKind::CopyMenu && !slot_hovered) ? theme.ink_secondary
                   : theme.ink_primary;
    draw_selection_action_icon(pen, action, center, dpi_, ink, theme);
    if (FAILED(renderer_->EndDraw())) renderer_.Reset();
}

void SelectionBubble::activate_slot(UINT cmd_id) {
    if (!window_) return;
    size_t idx = 0;
    bool has_slot = false;
    if (cmd_id >= FirstSlot) {
        idx = static_cast<size_t>(cmd_id - FirstSlot);
        has_slot = idx < actions_.size();
    } else if (cmd_id == Translate && single_circle_mode() && !actions_.empty()) {
        idx = 0;
        has_slot = true;
    }
    if (has_slot) {
        const auto& action = actions_[idx];
        if (action.kind == ResolvedActionKind::CopyMenu) {
            copy_menu(static_cast<int>(idx));
            return;
        }
        if (action.kind == ResolvedActionKind::Standard && action.standard == SelectionActionKind::Copy) {
            if (GetKeyState(VK_MENU) < 0) {
                PostMessageW(host_, selection_bubble_action, CopyAppend, reinterpret_cast<LPARAM>(window_));
                return;
            }
            if (GetKeyState(VK_SHIFT) < 0 && selection_has_multiple_lines(pending_)) {
                PostMessageW(host_, selection_bubble_action, CopySingleLine, reinterpret_cast<LPARAM>(window_));
                return;
            }
        }
    }
    PostMessageW(host_, selection_bubble_action, cmd_id, reinterpret_cast<LPARAM>(window_));
}

void SelectionBubble::copy_menu(int slot_index) {
    if (!window_ || slot_index < 0 || static_cast<size_t>(slot_index) >= slot_buttons_.size()) return;
    const auto popup = CreatePopupMenu();
    if (!popup) return;
    AppendMenuW(popup, MF_STRING, CopyAppend,
                chinese_ ? L"追加复制\tAlt+点击" : L"Append to clipboard\tAlt+Click");
    if (selection_has_multiple_lines(pending_)) {
        AppendMenuW(popup, MF_STRING, CopySingleLine,
                    chinese_ ? L"复制为一行\tShift+点击" : L"Copy as one line\tShift+Click");
    }
    RECT btn_rc{};
    POINT pt{};
    if (GetWindowRect(slot_buttons_[static_cast<size_t>(slot_index)], &btn_rc)) {
        pt = {btn_rc.left, btn_rc.bottom + dip(4, dpi_)};
    } else {
        GetCursorPos(&pt);
    }

    const auto window = window_;
    menu_open_ = true;
    copy_menu_open_ = true;
    KillTimer(window, hide_timer);
    if (tooltip_) SendMessageW(tooltip_, TTM_POP, 0, 0);
    InvalidateRect(slot_buttons_[static_cast<size_t>(slot_index)], nullptr, FALSE);
    SetForegroundWindow(window);
    const auto choice = track_themed_popup_menu(popup, TPM_RETURNCMD | TPM_NONOTIFY | TPM_LEFTBUTTON,
                                                pt.x, pt.y, window, appearance_, surface_style_);
    DestroyMenu(popup);
    if (owns(window) && GetForegroundWindow() == window && !keyboard_nav_) SetForegroundWindow(source_);
    copy_menu_open_ = false;
    menu_open_ = false;
    if (!owns(window)) return;
    if (slot_index >= 0 && static_cast<size_t>(slot_index) < slot_buttons_.size())
        InvalidateRect(slot_buttons_[static_cast<size_t>(slot_index)], nullptr, FALSE);
    if ((choice == CopyAppend || choice == CopySingleLine) && !keyboard_nav_ && focus_for(source_) != focus_) {
        deferred_action_ = choice;
        if (!SetTimer(window, action_after_focus_timer, 85, nullptr)) dismiss();
        return;
    }
    if (choice) PostMessageW(host_, selection_bubble_action, choice, reinterpret_cast<LPARAM>(window));
    else if (!hovered_ && !schedule_hide(menu_timeout)) dismiss();
}

void SelectionBubble::menu(POINT point, int clicked_slot) {
    const auto menu = CreatePopupMenu();
    if (!menu) return;
    WPARAM primary_cmd = Translate;
    std::wstring primary_label = chinese_ ? L"立即翻译" : L"Translate now";
    if (clicked_slot >= 0 && static_cast<size_t>(clicked_slot) < actions_.size()) {
        int effective_slot = clicked_slot;
        if (actions_[static_cast<size_t>(effective_slot)].kind == ResolvedActionKind::CopyMenu && effective_slot > 0)
            --effective_slot;
        primary_cmd = single_circle_mode() ? Translate : (FirstSlot + static_cast<WPARAM>(effective_slot));
        primary_label = resolved_action_title(actions_[static_cast<size_t>(effective_slot)], chinese_);
    }
    AppendMenuW(menu, MF_STRING, primary_cmd, primary_label.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, TogglePosition,
                position_ == SelectionBubblePosition::Above
                    ? (chinese_ ? L"改为在选区下方显示" : L"Show below selection")
                    : (chinese_ ? L"改为在选区上方显示" : L"Show above selection"));
    AppendMenuW(menu, MF_STRING | (compact_preference_ ? MF_CHECKED : 0), ToggleCompact,
                chinese_ ? L"工具条折叠为小图标" : L"Collapse bar to compact icon");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, Customize, chinese_ ? L"自定义划词动作…" : L"Customize selection actions…");
    AppendMenuW(menu, MF_STRING, Settings, chinese_ ? L"划词翻译设置…" : L"Selection translation settings…");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, Disable, chinese_ ? L"关闭划词工具条" : L"Disable selection action bar");

    const auto window = window_;
    menu_open_ = true;
    KillTimer(window, hide_timer);
    if (tooltip_) SendMessageW(tooltip_, TTM_POP, 0, 0);
    SetForegroundWindow(window);
    const auto choice = track_themed_popup_menu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                                point.x, point.y, window, appearance_, surface_style_);
    DestroyMenu(menu);
    if (owns(window) && GetForegroundWindow() == window && choice != Settings && choice != Customize) SetForegroundWindow(source_);
    menu_open_ = false;
    if (!owns(window)) return;
    if ((choice == Translate || choice >= FirstSlot) && focus_for(source_) != focus_) {
        deferred_action_ = choice;
        if (!SetTimer(window, action_after_focus_timer, 85, nullptr)) dismiss();
        return;
    }
    if (choice) PostMessageW(host_, selection_bubble_action, choice, reinterpret_cast<LPARAM>(window));
    else if (!hovered_ && !schedule_hide(menu_timeout)) dismiss();
}

LRESULT CALLBACK SelectionBubble::button_message(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref) {
    auto& bubble = *reinterpret_cast<SelectionBubble*>(ref);
    const auto ctrl_id = GetDlgCtrlID(window);
    const int slot_index = bubble.single_circle_mode() ? 0 : (ctrl_id >= static_cast<int>(FirstSlot) ? ctrl_id - static_cast<int>(FirstSlot) : -1);

    switch (message) {
    case WM_MOUSEMOVE: {
        const auto cursor = screen_cursor();
        if (bubble.owns(GetAncestor(WindowFromPoint({cursor.x, cursor.y}), GA_ROOT))) {
            if (bubble.collapsed_) {
                bubble.hovered_ = true;
                KillTimer(bubble.window_, hide_timer);
                bubble.expand_from_compact();
                TRACKMOUSEEVENT event{sizeof(event), TME_LEAVE, window, 0};
                TrackMouseEvent(&event);
                break;
            }
            if (bubble.hovered_slot_ != slot_index || !bubble.hovered_) {
                TRACKMOUSEEVENT event{sizeof(event), TME_LEAVE, window, 0};
                TrackMouseEvent(&event);
                const int prev = bubble.hovered_slot_;
                bubble.hovered_ = true;
                bubble.hovered_slot_ = slot_index;
                KillTimer(bubble.window_, hide_timer);
                if (prev >= 0 && static_cast<size_t>(prev) < bubble.slot_buttons_.size())
                    InvalidateRect(bubble.slot_buttons_[static_cast<size_t>(prev)], nullptr, FALSE);
                InvalidateRect(window, nullptr, FALSE);
            }
        }
        break;
    }
    case WM_MOUSELEAVE: {
        if (bubble.hovered_slot_ == slot_index) {
            bubble.hovered_slot_ = -1;
            InvalidateRect(window, nullptr, FALSE);
        }
        const auto cursor = screen_cursor();
        if (!bubble.owns(GetAncestor(WindowFromPoint({cursor.x, cursor.y}), GA_ROOT))) {
            bubble.hovered_ = false;
            if (!bubble.menu_open_ && !bubble.schedule_hide(leave_timeout)) {
                bubble.dismiss();
                return 0;
            }
        }
        break;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            const HWND prev = bubble.source_;
            bubble.dismiss();
            if (prev && IsWindow(prev)) SetForegroundWindow(prev);
            return 0;
        }
        if (wp == VK_LEFT || wp == VK_UP) { bubble.move_keyboard_focus(-1); return 0; }
        if (wp == VK_RIGHT || wp == VK_DOWN) { bubble.move_keyboard_focus(1); return 0; }
        if (wp == VK_TAB) { bubble.move_keyboard_focus(GetKeyState(VK_SHIFT) < 0 ? -1 : 1); return 0; }
        if (wp == VK_RETURN || wp == VK_SPACE) {
            bubble.activate_slot(static_cast<UINT>(ctrl_id));
            return 0;
        }
        break;
    case WM_RBUTTONUP: {
        POINT pt{};
        if (GetCursorPos(&pt)) bubble.menu(pt, slot_index);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        break;
    case WM_NCDESTROY:
        RemoveWindowSubclass(window, button_message, id);
        break;
    }
    return DefSubclassProc(window, message, wp, lp);
}

LRESULT CALLBACK SelectionBubble::dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) {
        auto* self = static_cast<SelectionBubble*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<SelectionBubble*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self) return DefWindowProcW(window, message, wp, lp);
    switch (message) {
    case WM_MOUSEACTIVATE: return self->keyboard_nav_ ? MA_ACTIVATE : MA_NOACTIVATE;
    case bubble_focus_keyboard:
        self->activate_keyboard_focus();
        return 0;
    case bubble_dismiss_keyboard:
        self->dismiss();
        return 0;
    case WM_ERASEBKGND:
        self->paint_bar(reinterpret_cast<HDC>(wp));
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(window, &ps);
        if (dc) self->paint_bar(dc);
        EndPaint(window, &ps);
        return 0;
    }
    case WM_DRAWITEM:
        if (!lp) break;
        try { self->draw_slot(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp)); }
        catch (...) { self->renderer_.Reset(); }
        return TRUE;
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
    case WM_THEMECHANGED:
        if (!self->single_circle_mode() && !self->collapsed_)
            apply_window_chrome(window, self->appearance_, self->surface_style_, SurfaceRole::FloatingPanel, true);
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_ERASE);
        break;
    case WM_DPICHANGED: {
        self->dpi_ = HIWORD(wp);
        const auto geom = self->layout_bar(self->dpi_);
        if (geom.frame.empty() || geom.slots.size() != self->slot_buttons_.size()) {
            self->dismiss();
            return 0;
        }
        self->full_slots_ = geom.slots;
        self->divider_xs_ = geom.divider_xs;
        Rect target = geom.frame;
        if (self->collapsed_) {
            const int compact_sz = dip(26, self->dpi_);
            self->compact_frame_ = selection_bubble_compact_frame(geom.frame, {compact_sz, compact_sz});
            const Rect& primary_rc = geom.slots[std::min(self->primary_slot_index_, geom.slots.size() - 1)];
            self->expanded_frame_ = selection_bubble_expanded_frame(self->compact_frame_, {geom.total_width, geom.total_height},
                                                                    (primary_rc.left + primary_rc.right) / 2,
                                                                    work_area(self->anchor_), dip(8, self->dpi_));
            target = self->compact_frame_;
        } else {
            self->expanded_frame_ = geom.frame;
        }
        if (!SetWindowPos(window, nullptr, target.left, target.top, target.width(), target.height(),
                          SWP_NOACTIVATE | SWP_NOZORDER)) {
            self->dismiss();
            return 0;
        }
        for (size_t i = 0; i < self->slot_buttons_.size(); ++i) {
            const Rect r = (self->collapsed_ && i == self->primary_slot_index_)
                ? Rect{0, 0, target.width(), target.height()} : geom.slots[i];
            MoveWindow(self->slot_buttons_[i], r.left, r.top, r.width(), r.height(), TRUE);
        }
        if ((self->single_circle_mode() || self->collapsed_) && !apply_round_region(window, target.width())) {
            self->dismiss();
            return 0;
        }
        if (self->tooltip_) SendMessageW(self->tooltip_, TTM_SETMAXTIPWIDTH, 0, dip(300, self->dpi_));
        InvalidateRect(window, nullptr, TRUE);
        return 0;
    }
    case WM_DISPLAYCHANGE:
        self->dismiss();
        return 0;
    case WM_COMMAND:
        if (HIWORD(wp) == BN_CLICKED && (LOWORD(wp) == Translate || LOWORD(wp) >= FirstSlot))
            self->activate_slot(LOWORD(wp));
        return 0;
    case WM_CONTEXTMENU: {
        POINT point{};
        if (GetCursorPos(&point)) self->menu(point);
        return 0;
    }
    case WM_TIMER:
        if (wp == action_after_focus_timer) {
            KillTimer(window, action_after_focus_timer);
            PostMessageW(self->host_, selection_bubble_action, self->deferred_action_, reinterpret_cast<LPARAM>(window));
            return 0;
        }
        if (wp == hide_timer) {
            if (!self->hovered_ && !self->menu_open_ && GetTickCount64() >= self->hide_deadline_) self->dismiss();
            return 0;
        }
        break;
    case WM_NCDESTROY:
        self->window_ = self->tooltip_ = nullptr;
        self->slot_buttons_.clear();
        self->hovered_ = false;
        self->hovered_slot_ = -1;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        break;
    }
    return DefWindowProcW(window, message, wp, lp);
}

} // namespace wsnip::win
