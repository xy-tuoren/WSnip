#include "core/color_text.hpp"
#include "win/messages.hpp"
#include "win/brief_notice.hpp"
#include "win/collage_studio.hpp"
#include "win/color_card.hpp"
#include "win/diagnostic_log.hpp"
#include "win/file_clipboard.hpp"
#include "win/image_clipboard.hpp"
#include "win/history_menu.hpp"
#include "win/tray_glyph.hpp"
#include "win/history_preview.hpp"
#include "win/input_translation.hpp"
#include "win/launch_command.hpp"
#include "win/long_shot.hpp"
#include "win/ocr_window.hpp"
#include "win/ocr_worker.hpp"
#include "win/overlay.hpp"
#include "win/pin.hpp"
#include "win/quick_preview.hpp"
#include "win/quick_tips.hpp"
#include "win/recording_process.hpp"
#include "win/recording_status.hpp"
#include "win/recording_thumbnail.hpp"
#include "win/selection_action_settings.hpp"
#include "win/selection_bubble.hpp"
#include "win/settings.hpp"
#include "win/shelf.hpp"
#include "win/shelf_edge.hpp"
#include "win/shelf_items.hpp"
#include "win/speech_playback.hpp"
#include "win/text_note.hpp"
#include "win/translation_direction.hpp"
#include "win/translate_window.hpp"
#include "win/update_checker.hpp"
#include "win/capture_worker.hpp"
#include "win/hdr_recording_capture.hpp"
#include "win/window_capture.hpp"

#include <algorithm>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <cwchar>
#include <mutex>

namespace wsnip::win {
namespace {
constexpr auto host_class = L"WSnip.TrayHost";
constexpr auto instance_mutex = L"Local\\WSnip.Application";
constexpr auto countdown_class = L"WSnip.Countdown";
constexpr UINT_PTR delay_timer = 1;
constexpr UINT_PTR recording_close_timer = 5;
constexpr UINT double_tap_key_event = WM_APP + 82;
constexpr int shortcut_base = 100;
constexpr size_t max_pins = 32;
constexpr size_t pin_byte_budget = 256ull * 1024 * 1024;
constexpr int initial_countdown_size = 82;

#ifdef _MSC_VER
#pragma comment(lib, "comctl32.lib")
#endif

struct Arguments {
    enum class Intent { Open, Register, Unregister, Invalid } intent{Intent::Open};
    Command command{Command::None};
    std::filesystem::path file;
};

Arguments read_arguments() {
    int count{};
    auto args = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!args) return {Arguments::Intent::Invalid, Command::None, {}};
    struct FreeArguments { LPWSTR* value; ~FreeArguments() { LocalFree(value); } } free{args};
    Arguments result;
    if (count > 1) {
        const std::wstring_view flag = args[1];
        if (flag == L"--register-protocol" || flag == L"--unregister-protocol") {
            if (count != 2) result.intent = Arguments::Intent::Invalid;
            else result.intent = flag == L"--register-protocol" ? Arguments::Intent::Register : Arguments::Intent::Unregister;
        } else if (flag == L"--open-uri" || has_launch_scheme(flag)) {
            std::optional<Command> command;
            if (flag == L"--open-uri" && count == 3) command = launch_uri(args[2]);
            else if (has_launch_scheme(flag) && count == 2) command = launch_uri(flag);
            if (command) result.command = *command;
            else result.intent = Arguments::Intent::Invalid;
        } else if (const auto command = launch_flag(flag)) result.command = *command;
        else if (!flag.empty() && !flag.starts_with(L'-')) {
            std::error_code error;
            auto path = std::filesystem::absolute(args[1], error);
            if (!error) result.file = std::move(path);
        }
    }
    return result;
}

bool send_to_running(const Arguments& arguments) {
    if (arguments.command == Command::Tray) return true;
    const auto deadline = GetTickCount64() + 1500;
    auto running = FindWindowW(host_class, nullptr);
    // Explorer can dispatch another link before the first process has created its message window.
    while (!running && GetTickCount64() < deadline) {
        Sleep(25);
        running = FindWindowW(host_class, nullptr);
    }
    if (!running) return false;
    DWORD pid{};
    GetWindowThreadProcessId(running, &pid);
    if (pid) AllowSetForegroundWindow(pid);
    if (arguments.file.empty()) {
        return PostMessageW(running, instance_command,
                            static_cast<WPARAM>(arguments.command == Command::None ? Command::Settings : arguments.command), 0) != FALSE;
    } else {
        if (arguments.file.native().size() >= 32768) return false;
        COPYDATASTRUCT data{1, static_cast<DWORD>((arguments.file.native().size() + 1) * sizeof(wchar_t)),
                            const_cast<wchar_t*>(arguments.file.c_str())};
        DWORD_PTR reply{};
        return SendMessageTimeoutW(running, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data), SMTO_ABORTIFHUNG, 2000, &reply) && reply;
    }
}

class App {
public:
    App() : quick_preview_(prefs_, [this](QuickPreview::Action action, QuickPreviewItem& item) {
        act_quick_preview(action, item);
    }) { prefs_.load(); }
    ~App() {
        sync_double_tap_hook(false);
        quick_preview_.close();
        popup_.reset();
        long_shot_.reset();
        recording_.reset();
        settings_.reset();
        shelf_.reset();
        collage_.reset();
        ocr_.reset();
        formula_.reset();
        silent_ocr_.reset();
        translate_.reset();
        pins_.clear();
        if (countdown_) DestroyWindow(countdown_);
        if (host_) DestroyWindow(host_);
    }
    int run(const Arguments& args);

private:
    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK dispatch_countdown(HWND, UINT, WPARAM, LPARAM);
    LRESULT message(UINT msg, WPARAM wp, LPARAM lp);
    void tray_icon(DWORD operation);
    void menu(Point location);
    bool act_history(UINT command, const HistoryMenu& menu, bool pin, bool preview);
    void preview_history(const std::vector<CaptureEntry>& entries, size_t index);
    void act(Command command);
    void start_capture(bool pin = false, std::optional<Output> start_action = {});
    void repeat_capture();
    void full_screen();
    void delayed_capture();
    void end_countdown(bool capture);
    void paint_countdown(HWND window);
    void open_settings(int tab = -1, bool above_results = false);
    void show_updates(bool check_now = false);
    void open_translation(std::optional<SelectionBubble::Source> selection = {}, TextTask task = TextTask::Translate,
                          std::optional<ShortcutCopy> user_copy = {}, std::optional<HWND> tray_source = {});
    void execute_selection_action(SelectionBubble::Source selection);
    bool suppress_selection_bubble() const;
    void sync_selection_bubble();
    void sync_double_tap_hook(bool allow = true);
    static LRESULT CALLBACK double_tap_hook_proc(int code, WPARAM wp, LPARAM lp);
    bool handle_double_tap_key(UINT vk, bool key_down);
    void toggle_shelf();
    void open_shelf(bool activate);
    bool can_open_shelf() const;
    void sync_shelf_trigger(bool show_always = true);
    bool stage_capture_to_shelf(const Image& image, Point anchor, bool show_notice = true);
    bool stage_text_to_shelf(std::wstring text, Point anchor);
    void on_shelf_edge_timer();
    bool open_collage(std::vector<CollageSource> sources);
    void finish_overlay();
    bool open_ocr(Image image, Point where, bool alternate, OcrMode mode = OcrMode::Text, int source_dpi = 0,
                  bool scrolling_capture = false, bool force_copy = false);
    bool open_ocr(std::shared_ptr<const Image> image, Point where, bool alternate, OcrMode mode, int source_dpi,
                  bool scrolling_capture = false, bool force_copy = false);
    bool open_screenshot_translation(std::shared_ptr<const Image> image, Point where,
                                     std::optional<ScreenshotTranslationReview> seed, int source_dpi);
    void act_ocr_image(HWND result, OcrImageAction action);
    OcrWindow& review_silent_ocr(OcrWindow& compact);
    void start_long_shot(Rect region);
    void finish_long_shot();
    void start_recording(Rect region);
    void finish_recording();
    bool recording_active() const { return recording_ && !recording_->editing(); }
    void track_recording_file(const std::filesystem::path& file, bool copied = false, bool gif = false);
    HRESULT copy_recording_file(const std::filesystem::path& file, bool gif);
    void output_selection(SelectionResult result, Pin* pin = nullptr);
    void finish_image_output(std::shared_ptr<const Image> image, Rect region, int dpi, uint64_t clipboard_ticket,
                             std::filesystem::path saved, bool display);
    void act_quick_preview(QuickPreview::Action action, QuickPreviewItem& item);
    bool add_pin(Image image, Rect region = {}, std::optional<int> source_dpi = {}, std::optional<Pin::CenterOnMonitor> centered = {});
    bool add_pin(std::shared_ptr<const Image> image, Rect region = {}, std::optional<int> source_dpi = {},
                 std::optional<Pin::CenterOnMonitor> centered = {});
    void open_image();
    void edit_pin(HWND window, bool crop);
    bool pin_pixels_fit(size_t bytes, const Pin* replacing = nullptr) const;
    void report(const wchar_t* zh, const wchar_t* en);
    void notice(const wchar_t* zh, const wchar_t* en, Point anchor);
    void dismiss_capture_feedback();
    Pin* find_pin(HWND pin) const;

    HWND host_{};
    HWND countdown_{};
    HWND edit_owner_{};
    Preferences prefs_;
    CaptureHistory history_;
    CaptureClipboard clipboard_;
    QuickPreview quick_preview_;
    BriefNotice notice_;
    HistoryMenu* history_menu_{};
    std::unique_ptr<HistoryPreview> history_preview_;
    std::unique_ptr<Overlay> popup_;
    std::unique_ptr<LongShot> long_shot_;
    std::unique_ptr<RecordingProcess> recording_;
    std::unique_ptr<win::Settings> settings_;
    UpdateChecker updates_;
    std::unique_ptr<Shelf> shelf_;
    ShelfEdge shelf_edge_;
    ShelfTrigger shelf_trigger_{ShelfTrigger::Manual};
    std::unique_ptr<CollageStudio> collage_;
    OcrTextFlow ocr_text_flow_{OcrTextFlow::Lines};
    std::unique_ptr<OcrWindow> ocr_;
    std::unique_ptr<OcrWindow> formula_;
    std::unique_ptr<OcrWindow> silent_ocr_;
    TranslationHistory translation_history_;
    ReverseLanguageMemory reverse_language_memory_;
    std::mutex reverse_language_mutex_;
    std::string last_capture_app_key_;
    InputTranslation input_translation_;
    SelectionBubble selection_bubble_;
    SpeechPlayback bubble_speech_;
    bool bubble_speaking_{};
    std::unique_ptr<TranslateWindow> translate_;

    void record_reverse_source(std::string_view app_key, std::string_view language_code) {
        if (app_key.empty() || language_code.empty()) return;
        std::scoped_lock lock(reverse_language_mutex_);
        reverse_language_memory_.record(app_key, language_code, static_cast<int64_t>(GetTickCount64() / 1000));
    }

    std::optional<std::string> resolve_reverse_source(std::string_view app_key, std::string_view draft_code) {
        std::scoped_lock lock(reverse_language_mutex_);
        return reverse_language_memory_.resolve(app_key, draft_code, static_cast<int64_t>(GetTickCount64() / 1000));
    }
    std::vector<std::unique_ptr<Pin>> pins_;
    HotkeyRegistrations registered_{};
    static App* double_tap_owner_;
    HHOOK double_tap_hook_{};
    HotKeyDoubleTapDetector double_tap_detector_{};
    ShortcutCopy shortcut_copy_{};
    UINT double_tap_held_chord_vk_{};
    Rect last_region_;
    bool hidden_{};
    bool temp_tray_icon_{};
    bool reporting_{};
    bool closing_{};
    UINT taskbar_created_{};
    HICON icon_{};
    ULONGLONG deadline_{};
    int seconds_left_{};
};

int App::run(const Arguments& args) {
    const auto module = GetModuleHandleW(nullptr);
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_WIN95_CLASSES};
    InitCommonControlsEx(&controls);
    icon_ = LoadIconW(module, MAKEINTRESOURCEW(101));
    taskbar_created_ = RegisterWindowMessageW(L"TaskbarCreated");
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.hInstance = module;
    cls.hIcon = icon_;
    cls.lpfnWndProc = dispatch;
    cls.lpszClassName = host_class;
    if (!RegisterClassExW(&cls)) {
        log_diagnostic_event(DiagnosticEvent::StartupFailed, GetLastError());
        return 2;
    }
    host_ = CreateWindowExW(WS_EX_TOOLWINDOW, host_class, L"WSnip", WS_POPUP, 0, 0, 0, 0,
                            nullptr, nullptr, module, this);
    if (!host_) {
        log_diagnostic_event(DiagnosticEvent::StartupFailed, GetLastError());
        return 2;
    }
    log_diagnostic_event(DiagnosticEvent::Started);
    clipboard_.open(host_, prefs_.adaptive_image_clipboard);
    clipboard_.set_filename_template(prefs_.image_template);
    if (prefs_.hotkeys_enabled) {
        register_missing_hotkeys(host_, shortcut_base, prefs_.hotkeys, registered_);
        uint32_t unavailable{};
        for (size_t i = 0; i < registered_.size(); ++i) {
            if (prefs_.hotkeys[i].key && !registered_[i]) ++unavailable;
        }
        if (unavailable) {
            log_diagnostic_event(DiagnosticEvent::HotkeyUnavailable, unavailable);
            if (args.command != Command::Tray) {
                const auto zh = std::to_wstring(unavailable) + L" 个全局快捷键已被占用，可在设置中调整";
                const auto en = std::to_wstring(unavailable) + (unavailable == 1 ? L" global shortcut is already in use" : L" global shortcuts are already in use");
                notice(zh.c_str(), en.c_str(), screen_cursor());
            }
        }
    }
    if (prefs_.show_tray_icon) tray_icon(NIM_ADD);
    sync_double_tap_hook();
    if (!history_.set_limit(prefs_.capture_history_limit))
        report(L"部分旧截图未能删除。", L"Some older captures couldn't be removed.");
    sync_selection_bubble();
    sync_shelf_trigger(args.command != Command::OpenShelf);
    if (!args.file.empty()) {
        auto image = load_image(args.file);
        if (image.empty()) report(L"无法打开图片。", L"Couldn't open the image.");
        else add_pin(std::move(image));
    } else if (args.command == Command::None && !prefs_.show_tray_icon) {
        act(Command::Settings);
    } else act(args.command);
    MSG msg{};
    BOOL next{};
    while ((next = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        if (popup_ && popup_->route(msg)) continue;
        if (quick_preview_.route(msg)) continue;
        if (long_shot_ && long_shot_->route(msg)) continue;
        if (shelf_ && shelf_->route(msg)) continue;
        if (collage_ && collage_->route(msg)) continue;
        if (history_preview_ && history_preview_->route(msg)) continue;
        if (ocr_ && ocr_->route(msg)) continue;
        if (formula_ && formula_->route(msg)) continue;
        if (silent_ocr_ && silent_ocr_->route(msg)) continue;
        if (translate_ && translate_->route(msg)) continue;
        if (settings_ && settings_->route(msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (next == -1) {
        log_diagnostic_event(DiagnosticEvent::OperationFailed, GetLastError());
        return 2;
    }
    log_diagnostic_event(DiagnosticEvent::Exited, static_cast<uint32_t>(msg.wParam));
    return static_cast<int>(msg.wParam);
}

LRESULT CALLBACK App::dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* instance = static_cast<App*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(instance));
        instance->host_ = hwnd;
    }
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!app) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == WM_NCDESTROY) {
        app->host_ = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    try {
        return app->message(msg, wp, lp);
    } catch (...) {
        log_diagnostic_event(DiagnosticEvent::OperationFailed);
        app->report(L"操作未完成。", L"WSnip couldn't complete the operation.");
        return msg == WM_NCCREATE ? FALSE : 0;
    }
}

LRESULT App::message(UINT msg, WPARAM wp, LPARAM lp) {
    if (msg && msg == taskbar_created_) { if (prefs_.show_tray_icon) tray_icon(NIM_ADD); return 0; }
    if (clipboard_.message(msg, wp, lp)) return 0;
    switch (msg) {
    case show_release_check:
        if (settings_ && settings_->window() && reinterpret_cast<HWND>(lp) == settings_->window()) {
            if (wp && updates_.open_available_release(settings_->window())) return 0;
            show_updates(!wp);
        }
        return 0;
    case release_check_finished:
        updates_.finish();
        if (settings_) settings_->set_available_update(updates_.available_tag());
        return 0;
    case clipboard_preference_changed:
        clipboard_.set_adaptive(prefs_.adaptive_image_clipboard);
        clipboard_.set_filename_template(prefs_.image_template);
        return 0;
    case tray_icon_preference_changed:
        tray_icon(prefs_.show_tray_icon ? NIM_ADD : NIM_DELETE);
        if (!prefs_.show_tray_icon) {
            notice_.present(prefs_.label(L"托盘图标已隐藏，快捷键仍有效；再次运行 WSnip 可回到设置",
                                         L"Tray icon hidden. Shortcuts stay active; launch WSnip again to open Settings"),
                            screen_cursor(), prefs_.appearance, std::max(prefs_.notification_tenths, 30), prefs_.surface_style);
        }
        return 0;
    case tray_event:
        if (LOWORD(lp) == WM_CONTEXTMENU) menu(screen_cursor());
        else if (LOWORD(lp) == NIN_SELECT || LOWORD(lp) == NIN_KEYSELECT) act(Command::Region);
        return 0;
    case WM_INITMENUPOPUP:
        if (history_menu_) history_menu_->open(reinterpret_cast<HMENU>(wp));
        return 0;
    case WM_HOTKEY: {
        constexpr std::array commands{Command::Region, Command::DesktopPin, Command::Fullscreen,
            Command::Delay, Command::Repeat, Command::TogglePins, Command::Record, Command::OpenShelf,
            Command::Translation, Command::TranslateReplace, Command::Ocr, Command::ScreenshotTranslation,
            Command::Scroll, Command::Formula};
        static_assert(commands.size() == default_hotkeys.size());
        if (wp >= shortcut_base && wp - shortcut_base < commands.size()) {
            const auto index = wp - shortcut_base;
            const auto command = commands[index];
            const Hotkey key{LOWORD(lp) & hotkey_modifiers, HIWORD(lp)};
            // The desktop pin hotkey also works inside a capture (including the Alt+T preset).
            if (registered_[index] && key == prefs_.hotkeys[index] &&
                (!settings_ || !settings_->capture_registered_shortcut(key)) &&
                (command == Command::DesktopPin || !popup_ || !popup_->consume_registered_shortcut(key))) act(command);
        }
        return 0;
    }
    case double_tap_key_event: {
        constexpr std::array commands{Command::Region, Command::DesktopPin, Command::Fullscreen,
            Command::Delay, Command::Repeat, Command::TogglePins, Command::Record, Command::OpenShelf,
            Command::Translation, Command::TranslateReplace, Command::Ocr, Command::ScreenshotTranslation,
            Command::Scroll, Command::Formula};
        static_assert(commands.size() == default_hotkeys.size());
        if (wp >= commands.size() || !prefs_.hotkeys_enabled || !registered_[wp]) return 0;
        if (wp == static_cast<WPARAM>(Shortcut::Translation) && copy_double_tap(prefs_.hotkeys[wp])) {
            const auto copy = std::exchange(shortcut_copy_, {});
            if (!copy.focus || copy.after != static_cast<DWORD>(lp) || foreground_text_focus(copy.window) != copy.focus)
                return 0;
            selection_bubble_.dismiss();
            open_translation({}, TextTask::Translate, copy);
        } else act(commands[wp]);
        return 0;
    }
    case selection_bubble_preference_changed: sync_selection_bubble(); return 0;
    case shelf_trigger_changed: sync_shelf_trigger(); return 0;
    case capture_behavior_changed:
        if (!prefs_.notification_tenths) notice_.close();
        if (wp) {
            if (history_preview_) SendMessageW(history_preview_->window(), WM_CLOSE, 0, 0);
            const bool trimmed = history_.set_limit(prefs_.capture_history_limit);
            if (shelf_) shelf_->history_changed();
            if (!trimmed) report(L"部分旧截图未能删除。", L"Some older captures couldn't be removed.");
        }
        return 0;
    case pin_glow_preference_changed:
        for (const auto& pin : pins_) pin->reload_glow_preference();
        return 0;
    case shelf_edge_pointer: shelf_edge_.pointer_changed(!shelf_ && can_open_shelf()); return 0;
    case WM_DISPLAYCHANGE:
        last_region_ = {};
        shelf_edge_.display_changed();
        break;
    case selection_speech_event:
        if (bubble_speech_.receive_events() != SpeechEnd::Pending) {
            bubble_speech_.stop();
            bubble_speaking_ = false;
        }
        return 0;
    case selection_bubble_pointer: selection_bubble_.pointer(wp, lp, suppress_selection_bubble()); return 0;
    case selection_bubble_ready: selection_bubble_.finish(suppress_selection_bubble(), prefs_); return 0;
    case selection_bubble_action:
        if (!selection_bubble_.owns(reinterpret_cast<HWND>(lp)) || suppress_selection_bubble()) return 0;
        if (wp == SelectionBubble::Translate || wp == SelectionBubble::CopyAppend ||
            wp == SelectionBubble::CopySingleLine || wp >= SelectionBubble::FirstSlot) {
            if (auto selection = selection_bubble_.take(wp)) execute_selection_action(std::move(*selection));
        } else if (wp == SelectionBubble::TogglePosition) {
            prefs_.selection_bubble_position = prefs_.selection_bubble_position == SelectionBubblePosition::Above
                ? SelectionBubblePosition::Below : SelectionBubblePosition::Above;
            prefs_.save();
            selection_bubble_.dismiss();
        } else if (wp == SelectionBubble::ToggleCompact) {
            prefs_.selection_bubble_compact = !prefs_.selection_bubble_compact;
            prefs_.save();
            selection_bubble_.dismiss();
        } else if (wp == SelectionBubble::Customize) {
            selection_bubble_.dismiss();
            if (edit_selection_actions(host_, prefs_)) prefs_.save();
        } else if (wp == SelectionBubble::Settings) {
            selection_bubble_.dismiss();
            open_settings(2);
        } else if (wp == SelectionBubble::Disable) {
            prefs_.selection_bubble = false;
            prefs_.save();
            sync_selection_bubble();
            if (settings_) settings_->refresh_selection_bubble();
        }
        return 0;
    case WM_TIMER:
        if (wp == recording_close_timer) {
            DestroyWindow(host_);
            return 0;
        }
        if (wp == shelf_edge_timer) on_shelf_edge_timer();
        if (wp == selection_bubble_probe_timer) selection_bubble_.probe(suppress_selection_bubble());
        if (wp == delay_timer && countdown_) {
            const auto now = GetTickCount64();
            if (now >= deadline_) end_countdown(true);
            else {
                const int value = static_cast<int>((deadline_ - now + 999) / 1000);
                if (seconds_left_ != value) {
                    seconds_left_ = value;
                    InvalidateRect(countdown_, nullptr, TRUE);
                }
            }
        }
        return 0;
    case overlay_done:
        if (popup_ && popup_->window() == reinterpret_cast<HWND>(lp)) finish_overlay();
        return 0;
    case ocr_window_closed:
        for (auto* slot : {&ocr_, &formula_, &silent_ocr_}) {
            if (*slot && (*slot)->window() == reinterpret_cast<HWND>(lp) && (*slot)->ready_to_release()) slot->reset();
        }
        return 0;
    case ocr_original_image_action:
        if (wp == static_cast<WPARAM>(OcrImageAction::Pin) || wp == static_cast<WPARAM>(OcrImageAction::Formula))
            act_ocr_image(reinterpret_cast<HWND>(lp), static_cast<OcrImageAction>(wp));
        return 0;
    case long_shot_done:
        if (long_shot_ && long_shot_->window() == reinterpret_cast<HWND>(lp)) finish_long_shot();
        return 0;
    case recording_process_request:
        if (recording_ && recording_->matches(wp)) {
            recording_->receive(prefs_, [this](Image frame) { return add_pin(std::move(frame)); },
                [this](const std::filesystem::path& path) { track_recording_file(path); },
                [this](const std::filesystem::path& path, bool gif) { return copy_recording_file(path, gif); });
        }
        return 0;
    case recording_process_done:
        if (recording_ && recording_->matches(wp)) finish_recording();
        return 0;
    case pin_closed:
        std::erase_if(pins_, [&](const auto& pin) { return pin->window() == reinterpret_cast<HWND>(lp); });
        return 0;
    case pin_close_all: act(Command::ClosePins); return 0;
    case pin_passthrough_changed:
        if (wp) notice(L"已开启鼠标穿透，可在托盘菜单恢复", L"Click-through enabled — turn off from tray menu", screen_cursor());
        return 0;
    case pin_edit: edit_pin(reinterpret_cast<HWND>(lp), wp != 0); return 0;
    case pin_ocr: case pin_formula: {
        if (popup_ || long_shot_ || recording_active() || countdown_ || reporting_) return 0;
        const auto window = reinterpret_cast<HWND>(lp);
        RECT bounds{};
        const auto mode = msg == pin_formula ? OcrMode::Formula : OcrMode::Text;
        if (const auto* pin = find_pin(window); pin && GetWindowRect(window, &bounds) &&
            !open_ocr(pin->image_snapshot(), handle_point(rect(bounds), Handle::None), wp != 0, mode, pin->source_dpi()))
            report(L"无法打开识别窗口。", L"Couldn't open the recognition window.");
        return 0;
    }
    case pin_translate: {
        if (popup_ || long_shot_ || recording_active() || countdown_ || reporting_) return 0;
        const auto window = reinterpret_cast<HWND>(lp);
        RECT bounds{};
        if (const auto* pin = find_pin(window); pin && GetWindowRect(window, &bounds) &&
            !open_screenshot_translation(pin->image_snapshot(), handle_point(rect(bounds), Handle::None), {}, pin->source_dpi()))
            report(L"无法打开截图翻译。", L"Couldn't open screenshot translation.");
        return 0;
    }
    case settings_closed:
        if (settings_ && settings_->window() == reinterpret_cast<HWND>(lp)) settings_.reset();
        return 0;
    case shelf_closed:
        if (shelf_ && shelf_->window() == reinterpret_cast<HWND>(lp)) {
            shelf_.reset();
            shelf_edge_.panel_closed();
        }
        return 0;
    case collage_closed:
        if (collage_ && collage_->window() == reinterpret_cast<HWND>(lp)) collage_.reset();
        return 0;
    case history_preview_closed:
        if (history_preview_ && history_preview_->window() == reinterpret_cast<HWND>(lp)) history_preview_.reset();
        return 0;
    case translate_window_closed:
        if (translate_ && translate_->window() == reinterpret_cast<HWND>(lp)) translate_.reset();
        return 0;
    case result_window_pin_changed:
        if (ocr_) ocr_->reload_pin();
        if (formula_) formula_->reload_pin();
        if (translate_) translate_->reload_pin();
        return 0;
    case input_translation_done: input_translation_.finish(translation_history_); return 0;
    case recognition_settings: open_settings(2, true); return 0;
    case translation_settings: open_settings(3, true); return 0;
    case appearance_changed: {
        const auto refresh = [](const auto& panel) {
            if (panel && panel->window()) SendMessageW(panel->window(), appearance_changed, 0, 0);
        };
        refresh(settings_);
        refresh(popup_);
        refresh(long_shot_);
        refresh(ocr_);
        refresh(formula_);
        refresh(silent_ocr_);
        refresh(translate_);
        refresh(shelf_);
        refresh(collage_);
        if (history_preview_) history_preview_->refresh_appearance();
        quick_preview_.refresh_appearance();
        return 0;
    }
    case translation_profiles_changed:
        if (ocr_) ocr_->reload_translation_services();
        if (translate_) translate_->reload_services();
        return 0;
    case instance_command:
        if (can_forward_launch_command(wp)) act(static_cast<Command>(wp));
        return 0;
    case WM_COPYDATA: {
        const auto data = reinterpret_cast<const COPYDATASTRUCT*>(lp);
        if (!data || data->dwData != 1 || !data->lpData || data->cbData < sizeof(wchar_t) ||
            data->cbData > 32768 * sizeof(wchar_t) || data->cbData % sizeof(wchar_t) != 0) return FALSE;
        const auto chars = static_cast<const wchar_t*>(data->lpData);
        const auto count = data->cbData / sizeof(wchar_t);
        if (chars[count - 1] != 0 || wmemchr(chars, 0, count - 1)) return FALSE;
        auto image = load_image(std::filesystem::path(chars));
        if (image.empty()) { report(L"无法打开图片。", L"Couldn't open the image."); return FALSE; }
        add_pin(std::move(image));
        return TRUE;
    }
    case WM_CLOSE:
        if (!recording_) DestroyWindow(host_);
        else if (!closing_) {
            closing_ = true;
            recording_->close();
            if (!SetTimer(host_, recording_close_timer, 4000, nullptr)) DestroyWindow(host_);
        }
        return 0;
    case WM_DESTROY:
        if (double_tap_hook_) UnhookWindowsHookEx(std::exchange(double_tap_hook_, nullptr));
        if (double_tap_owner_ == this) double_tap_owner_ = nullptr;
        bubble_speech_.stop();
        bubble_speaking_ = false;
        shelf_edge_.enable(nullptr, false);
        selection_bubble_.enable(nullptr, false);
        input_translation_.cancel();
        clipboard_.close(host_);
        tray_icon(NIM_DELETE);
        for (size_t i = 0; i < registered_.size(); ++i)
            if (registered_[i]) UnregisterHotKey(host_, shortcut_base + static_cast<int>(i));
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(host_, msg, wp, lp);
}

void App::tray_icon(DWORD operation) {
    NOTIFYICONDATAW item{};
    item.cbSize = sizeof(item);
    item.hWnd = host_;
    item.uID = 1;
    item.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    item.uCallbackMessage = tray_event;
    item.hIcon = icon_;
    wcscpy_s(item.szTip, L"WSnip");
    if (Shell_NotifyIconW(operation, &item) && operation == NIM_ADD) {
        item.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &item);
    }
}

void App::menu(Point location) {
    updates_.enter(host_);
    if (history_menu_) return;
    selection_bubble_.dismiss();
    std::unique_ptr<std::remove_pointer_t<HMENU>, decltype(&DestroyMenu)> owner(CreatePopupMenu(), DestroyMenu);
    const auto popup = owner.get();
    if (!popup) return;
    const auto entry = [&](Command id, const wchar_t* zh, const wchar_t* en,
                           std::optional<Shortcut> shortcut = std::nullopt, UINT flags = MF_STRING) {
        std::wstring caption = prefs_.label(zh, en);
        if (shortcut && prefs_.hotkeys_enabled) {
            const auto key_text = shortcut_text(prefs_.hotkeys[static_cast<size_t>(*shortcut)]);
            if (!key_text.empty()) {
                caption += L'\t';
                caption += key_text;
            }
        }
        AppendMenuW(popup, flags, static_cast<UINT>(id), caption.c_str());
    };
    entry(Command::Region, L"区域截图", L"Region capture", Shortcut::Region);
    entry(Command::NewPin, L"框选并贴图", L"Select and pin");
    entry(Command::Scroll, L"滚动长截图", L"Scrolling capture", Shortcut::Scroll);
    if (recording_active()) entry(Command::Record, L"录屏控制", L"Recording controls", Shortcut::Recording);
    else if (recording_) entry(Command::Record, L"裁剪录屏", L"Trim recording", Shortcut::Recording);
    else entry(Command::Record, L"区域录屏", L"Region recording", Shortcut::Recording);
    entry(Command::Fullscreen, L"截取当前显示器", L"Capture current display", Shortcut::Fullscreen);
    entry(Command::Delay, L"延时截图", L"Delayed capture", Shortcut::Delay);
    entry(Command::Repeat, L"重截上次选区", L"Repeat last region", Shortcut::LastRegion);
    AppendMenuW(popup, MF_SEPARATOR, 0, nullptr);
    entry(Command::DesktopPin, L"桌面贴图", L"Pin to desktop", Shortcut::Pin);
    entry(Command::OpenImage, L"打开图片为贴图…", L"Open image as a pin…");
    if (!pins_.empty()) {
        const auto pin_count = std::to_wstring(pins_.size());
        std::wstring toggle_label = hidden_
            ? (prefs_.chinese() ? L"显示贴图（" + pin_count + L"）" : L"Show pins (" + pin_count + L")")
            : (prefs_.chinese() ? L"隐藏贴图（" + pin_count + L"）" : L"Hide pins (" + pin_count + L")");
        if (prefs_.hotkeys_enabled) {
            const auto key_text = shortcut_text(prefs_.hotkeys[static_cast<size_t>(Shortcut::TogglePins)]);
            if (!key_text.empty()) { toggle_label += L'\t'; toggle_label += key_text; }
        }
        AppendMenuW(popup, MF_STRING, static_cast<UINT>(Command::TogglePins), toggle_label.c_str());
        if (std::any_of(pins_.begin(), pins_.end(), [](const auto& p) { return p->passing_mouse(); }))
            entry(Command::ReleasePins, L"关闭贴图的鼠标穿透", L"Turn off click-through");
        if (!hidden_ && std::any_of(pins_.begin(), pins_.end(), [](const auto& pin) {
                return IsWindowVisible(pin->window()) && !pin->passing_mouse();
            })) entry(Command::SelectPinText, L"选中最近贴图的文字", L"Select text on latest pin");
        const auto close_label = prefs_.chinese() ? L"关闭所有贴图（" + pin_count + L"）" : L"Close all pins (" + pin_count + L")";
        AppendMenuW(popup, MF_STRING, static_cast<UINT>(Command::ClosePins), close_label.c_str());
    }
    AppendMenuW(popup, MF_SEPARATOR, 0, nullptr);
    entry(Command::OpenShelf, L"顶部暂存架", L"Capture shelf", Shortcut::Shelf);
    AppendMenuW(popup, MF_STRING, tray_open_collage, prefs_.label(L"拼图…", L"Collage…"));
    entry(Command::Ocr, L"截图识字", L"Capture text (OCR)", Shortcut::Ocr);
    entry(Command::Formula, L"公式转 LaTeX", L"Formula to LaTeX", Shortcut::Formula);
    entry(Command::ScreenshotTranslation, L"截图翻译", L"Screenshot translation", Shortcut::ScreenshotTranslation);
    entry(Command::Translation, L"划词与文本翻译", L"Text translation", Shortcut::Translation);
    entry(Command::TranslateReplace, L"翻译并原地替换", L"Translate and replace", Shortcut::TranslateReplace);
    HistoryMenu history_menu(popup, history_, prefs_, monitor_dpi(location));
    if (quick_preview_.visible()) entry(Command::FocusQuickPreview, L"打开速览卡", L"Focus quick preview");
    entry(Command::Settings, L"设置…", L"Settings…");
    if (const auto tag = updates_.available_tag(); !tag.empty()) {
        const auto caption = prefs_.label(L"有新版本 ", L"Update available ") + std::wstring(tag) + L"…";
        AppendMenuW(popup, MF_STRING, static_cast<UINT>(Command::Updates), caption.c_str());
    } else entry(Command::Updates, L"检查更新…", L"Check for updates…");
    entry(Command::Quit, L"退出 WSnip", L"Quit WSnip");
    history_menu_ = &history_menu;
    const auto before_menu = GetForegroundWindow();
    const auto before_focus = foreground_text_focus(before_menu);
    SetForegroundWindow(host_);
    const auto selected = track_themed_popup_menu(popup, TPM_RETURNCMD | TPM_RIGHTBUTTON, location.x, location.y,
                                                  host_, prefs_.appearance, prefs_.surface_style, {draw_tray_glyph, prefs_.chinese()});
    const bool pin = GetKeyState(VK_CONTROL) < 0;
    const bool preview = GetKeyState(VK_SHIFT) < 0;
    history_menu_ = nullptr;
    owner.reset();
    PostMessageW(host_, WM_NULL, 0, 0);
    if (act_history(static_cast<UINT>(selected), history_menu, pin, preview)) return;
    if (selected == tray_open_collage) {
        if (collage_) { collage_->focus(); return; }
        const auto recent = history_.recent();
        std::vector<CollageSource> sources;
        const auto& dir = history_.directory();
        for (size_t i = 0; i < std::min<size_t>(recent.size(), 2); ++i) {
            auto path = dir.empty() ? std::filesystem::path{} : dir / recent[i].name;
            auto title = std::to_wstring(recent[i].size.x) + L" × " + std::to_wstring(recent[i].size.y);
            sources.push_back({std::move(title), std::move(path), history_.pending_image(recent[i])});
        }
        if (sources.size() < 2) {
            notice(L"最近截图不足 2 张，可先截图或在暂存架拖入图片。", L"Need at least 2 recent captures or drop images into Shelf.", location);
        } else if (!open_collage(std::move(sources))) {
            report(L"无法打开拼图工作室。", L"Couldn't open the collage studio.");
        }
        return;
    }
    if (selected == static_cast<UINT>(Command::Translation)) {
        // The tray menu temporarily owns focus. Never send Copy to the tray or to a newly focused app.
        const auto active = GetForegroundWindow();
        const bool restored = before_focus && before_menu != GetShellWindow() && before_menu != GetDesktopWindow() &&
            (active == before_menu || (active == host_ && SetForegroundWindow(before_menu))) &&
            foreground_text_focus(before_menu) == before_focus;
        open_translation({}, TextTask::Translate, {}, restored ? before_menu : nullptr);
        return;
    }
    if (selected == static_cast<UINT>(Command::Record) && recording_) recording_->activate(true);
    else if (selected) {
        if (selected == static_cast<UINT>(Command::Repeat)) DwmFlush();
        act(static_cast<Command>(selected));
    }
}

void App::preview_history(const std::vector<CaptureEntry>& entries, size_t index) {
    if (entries.empty() || (history_preview_ && history_preview_->closing())) return;
    if (!history_preview_) history_preview_ = std::make_unique<HistoryPreview>(host_, history_, clipboard_, prefs_,
        [this](std::shared_ptr<const Image> image, Point where, bool alternate) {
            return open_ocr(std::move(image), where, alternate, OcrMode::Text, 0);
        },
        [this](std::shared_ptr<const Image> image, Point where) {
            return add_pin(std::move(image), {}, std::nullopt, Pin::CenterOnMonitor{where, 0});
        },
        [this](std::shared_ptr<const Image> image, Point where) {
            if (!add_pin(std::move(image), {}, std::nullopt, Pin::CenterOnMonitor{where, 0})) return false;
            edit_pin(pins_.back()->window(), false);
            return true;
        },
        [this](std::shared_ptr<const Image> image, Point where) {
            return image && stage_capture_to_shelf(*image, where, false);
        });
    if (!history_preview_->present(entries, index)) {
        history_preview_.reset();
        report(L"无法打开截图预览。", L"Couldn't open the capture preview.");
    }
}

bool App::act_history(UINT command, const HistoryMenu& menu, bool pin, bool preview) {
    if (command == HistoryMenu::preview) preview_history(menu.entries(), 0);
    else if (const auto* entry = menu.selected(command)) {
        if (preview) {
            preview_history(menu.entries(), static_cast<size_t>(entry - menu.entries().data()));
            return true;
        }
        auto image = history_.snapshot(*entry);
        if (!image) report(L"无法读取这张截图。", L"Couldn't read this capture.");
        else if (pin) add_pin(std::move(image));
        else if (!clipboard_.copy(host_, image)) report(L"无法写入剪贴板。", L"Couldn't write to the clipboard.");
        else notice(L"已复制历史截图", L"Recent capture copied", screen_cursor());
    } else if (command == HistoryMenu::clear_history) {
        if (history_preview_) SendMessageW(history_preview_->window(), WM_CLOSE, 0, 0);
        if (!history_.clear()) report(L"部分截图未能删除。", L"Some captures couldn't be removed.");
        else notice(L"已清空截图记录", L"Capture history cleared", screen_cursor());
        if (shelf_) shelf_->history_changed();
    } else if (command == HistoryMenu::toggle_history) {
        prefs_.capture_history = !prefs_.capture_history;
        prefs_.save();
    } else if (command == HistoryMenu::open_folder) {
        const auto& folder = history_.directory();
        std::error_code error;
        if (!folder.empty()) std::filesystem::create_directories(folder, error);
        if (folder.empty() || error || reinterpret_cast<INT_PTR>(ShellExecuteW(host_, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
            report(L"无法打开截图目录。", L"Couldn't open the capture folder.");
    } else return false;
    return true;
}

void App::act(Command command) {
    if (prefs_.selection_bubble) selection_bubble_.dismiss();
    switch (command) {
    case Command::Region: start_capture(); break;
    case Command::Scroll:
        if (long_shot_) long_shot_->focus_controls();
        else start_capture(false, Output::Scroll);
        break;
    case Command::Record: case Command::RecordControls:
        if (recording_) recording_->activate(command == Command::RecordControls);
        else start_capture(false, Output::Record);
        break;
    case Command::NewPin: start_capture(true); break;
    case Command::Fullscreen: full_screen(); break;
    case Command::Delay: delayed_capture(); break;
    case Command::Repeat: repeat_capture(); break;
    case Command::Settings:
        if (!popup_ && !long_shot_ && !recording_active()) open_settings();
        break;
    case Command::Updates: show_updates(); break;
    case Command::OpenShelf: toggle_shelf(); break;
    case Command::Ocr: start_capture(false, Output::Ocr); break;
    case Command::SilentOcr: start_capture(false, Output::SilentOcr); break;
    case Command::Formula: start_capture(false, Output::Formula); break;
    case Command::Translation: open_translation(); break;
    case Command::TranslateReplace:
        if (!popup_ && !long_shot_ && !recording_active() && !countdown_ && !reporting_) {
            input_translation_.invoke(host_, GetForegroundWindow(), screen_cursor(), prefs_,
                [this](std::string_view app_key, std::string_view draft_code) {
                    return resolve_reverse_source(app_key, draft_code);
                });
        }
        break;
    case Command::ScreenshotTranslation: start_capture(false, Output::Translate); break;
    case Command::FocusQuickPreview: quick_preview_.focus(); break;
    case Command::DesktopPin:
        if (long_shot_) { long_shot_->pin_current(); break; }
        if (popup_) { popup_->pin_current_selection(); break; }
        if (recording_active() || countdown_ || reporting_) break;
        [[fallthrough]];
    case Command::PastePin: {
        const auto anchor = screen_cursor();
        const int dpi = monitor_dpi(anchor);
        auto image = clipboard_.paste(host_);
        int source_dpi = 0;
        if (!image) {
            const auto text = clipboard_text(host_);
            Image card;
            if (const auto pixel = parse_clipboard_color(text)) card = render_color_card(*pixel, dpi);
            if (card.empty()) card = render_text_note(text, prefs_.chinese(), dpi);
            if (!card.empty()) image = std::make_shared<const Image>(std::move(card));
            source_dpi = dpi;
        }
        if (image) {
            const int offset = dip(22 * static_cast<int>(pins_.size() % 6), dpi);
            add_pin(std::move(image), {}, source_dpi, Pin::CenterOnMonitor{anchor, offset});
        } else {
            report(L"剪贴板中没有可贴出的图片、色值或文字。", L"The clipboard doesn't contain an image, color or text to pin.");
        }
        break;
    }
    case Command::OpenImage: open_image(); break;
    case Command::TogglePins:
        if (!pins_.empty()) {
            hidden_ = !hidden_;
            for (const auto& pin : pins_) if (pin->window() != edit_owner_) pin->show(!hidden_);
            notice(hidden_ ? L"已隐藏全部贴图" : L"已显示全部贴图", hidden_ ? L"All pins hidden" : L"All pins shown", screen_cursor());
        }
        break;
    case Command::ReleasePins:
        if (std::any_of(pins_.begin(), pins_.end(), [](const auto& p) { return p->passing_mouse(); })) {
            for (const auto& pin : pins_) pin->set_passthrough(false);
            notice(L"已关闭贴图鼠标穿透", L"Pin click-through disabled", screen_cursor());
        }
        break;
    case Command::ClosePins: pins_.clear(); hidden_ = false; break;
    case Command::SelectPinText:
        for (auto pin = pins_.rbegin(); pin != pins_.rend(); ++pin) {
            if (IsWindowVisible((*pin)->window()) && !(*pin)->passing_mouse()) {
                (*pin)->select_text();
                break;
            }
        }
        break;
    case Command::Quit: DestroyWindow(host_); break;
    case Command::None: case Command::Tray: break;
    }
}

void App::start_capture(bool pin, std::optional<Output> start_action) {
    if (popup_ || long_shot_ || recording_active() || countdown_ || reporting_) return;
    if (shelf_ && shelf_trigger_ != ShelfTrigger::Always) shelf_->close();
    dismiss_capture_feedback();
    last_capture_app_key_ = app_memory_key(GetForegroundWindow());
    const auto screen = desktop_bounds();
    popup_ = std::make_unique<Overlay>(host_, screen, capture_candidates(screen), prefs_, pin, start_action);
    popup_->set_last_region(last_region_);
    popup_->set_reverse_language_recorder(last_capture_app_key_,
        [this](std::string_view app_key, std::string_view code) { record_reverse_source(app_key, code); });
    const auto opened = popup_->open_capture();
    if (opened == Overlay::CaptureResult::Ready) return;
    popup_.reset();
    if (opened == Overlay::CaptureResult::NoImage) {
        log_diagnostic_event(DiagnosticEvent::CaptureFailed);
        report(L"无法截取桌面。", L"Couldn't capture the desktop.");
    } else {
        log_diagnostic_event(DiagnosticEvent::OverlayFailed);
        report(L"无法打开截图选区。", L"Couldn't open the screenshot overlay.");
    }
}

void App::repeat_capture() {
    if (popup_ || long_shot_ || recording_active() || countdown_ || reporting_) return;
    const auto region = intersect(last_region_, desktop_bounds());
    if (region.empty()) {
        start_capture();
        return;
    }
    const bool dismiss_shelf = shelf_ && shelf_trigger_ != ShelfTrigger::Always;
    if (dismiss_shelf) shelf_->close();
    dismiss_capture_feedback();
    if (dismiss_shelf) DwmFlush();
    auto image = std::make_shared<const Image>(capture_screen(region));
    if (image->empty()) {
        log_diagnostic_event(DiagnosticEvent::CaptureFailed);
        report(L"无法重截上次选区。", L"Couldn't capture the last region.");
        return;
    }
    uint64_t ticket{};
    const bool copied = clipboard_.copy(host_, image, &ticket);
    finish_image_output(std::move(image), region, capture_dpi(region), ticket, {}, true);
    if (!copied) {
        log_diagnostic_event(DiagnosticEvent::ClipboardWriteFailed);
        report(L"无法写入剪贴板。", L"Couldn't write to the clipboard.");
    } else if (prefs_.quick_preview == QuickPreviewMode::Off)
        notice(L"已重截并复制上次选区", L"Last region captured and copied", handle_point(region, Handle::None));
}

void App::full_screen() {
    if (popup_ || long_shot_ || recording_active() || countdown_ || reporting_) return;
    dismiss_capture_feedback();
    const auto region = monitor_bounds(screen_cursor());
    auto image = std::make_shared<const Image>(capture_screen(region));
    if (image->empty()) {
        log_diagnostic_event(DiagnosticEvent::CaptureFailed);
        report(L"无法截取当前显示器。", L"Couldn't capture the current display.");
        return;
    }

    const auto action = prefs_.fullscreen_action;
    const bool copy = action != FullscreenAction::Save;
    const bool save = action != FullscreenAction::Copy;
    uint64_t ticket{};
    std::filesystem::path path;
    const bool copied = copy && clipboard_.copy(host_, image, &ticket);
    const int dpi = capture_dpi(region);
    const int resize_from_dpi = prefs_.save_at_100_percent ? dpi : 96;
    const bool saved = save && quick_save_image(*image, prefs_.format, prefs_.folder, prefs_.image_template, resize_from_dpi, &path);
    finish_image_output(std::move(image), region, dpi, ticket, std::move(path), true);
    if (copied || saved) last_region_ = region;

    if (copy && !copied) log_diagnostic_event(DiagnosticEvent::ClipboardWriteFailed);
    if (save && !saved) log_diagnostic_event(DiagnosticEvent::ImageSaveFailed);
    if (copy && !copied && save && !saved)
        report(L"无法复制或保存截图。", L"Couldn't copy or save the screenshot.");
    else if (copy && !copied) report(L"无法写入剪贴板。", L"Couldn't write to the clipboard.");
    else if (save && !saved) report(L"无法保存截图。", L"Couldn't save the screenshot.");
}

bool App::can_open_shelf() const {
    return !popup_ && !countdown_ && !long_shot_ && !recording_active() && !reporting_ && !history_menu_;
}

void App::toggle_shelf() {
    if (!can_open_shelf()) return;
    if (shelf_) { shelf_->close(); return; }
    open_shelf(true);
}

void App::open_shelf(bool activate) {
    if (shelf_ || !can_open_shelf()) return;
    shelf_ = std::make_unique<Shelf>(host_, history_, clipboard_, prefs_,
        [this](std::shared_ptr<const Image> image, int dpi) { add_pin(std::move(image), {}, dpi); },
        [this](std::vector<CollageSource> sources) { return open_collage(std::move(sources)); },
        [this](std::shared_ptr<const Image> image, Point where, bool alternate) {
            return open_ocr(std::move(image), where, alternate, OcrMode::Text, 0);
        },
        [this](std::vector<CaptureEntry> entries, size_t index) { preview_history(entries, index); });
    if (!shelf_->open(activate, shelf_trigger_ == ShelfTrigger::Always)) {
        shelf_.reset();
        if (activate) report(L"无法打开暂存架。", L"Couldn't open the capture shelf.");
    } else if (!activate && shelf_trigger_ == ShelfTrigger::Hover) {
        shelf_edge_.watch_panel(shelf_->window());
    }
}

void App::sync_shelf_trigger(bool show_always) {
    if (!shelf_edge_.enable(host_, prefs_.shelf_trigger == ShelfTrigger::Hover)) {
        prefs_.shelf_trigger = ShelfTrigger::Manual;
        prefs_.save();
        if (settings_) {
            settings_->refresh_shelf_trigger();
            report(L"无法启用暂存架悬停。", L"Couldn't enable the edge-hover shelf.");
        }
    }
    if (shelf_) shelf_->history_changed();
    if (shelf_trigger_ == prefs_.shelf_trigger) return;
    shelf_trigger_ = prefs_.shelf_trigger;
    if (shelf_) {
        shelf_->set_persistent(shelf_trigger_ == ShelfTrigger::Always);
        if (shelf_trigger_ == ShelfTrigger::Hover) shelf_edge_.watch_panel(shelf_->window());
        if (shelf_trigger_ == ShelfTrigger::Manual && !shelf_->stay_open()) shelf_->close();
    } else if (show_always && shelf_trigger_ == ShelfTrigger::Always) open_shelf(false);
}

bool App::stage_capture_to_shelf(const Image& image, Point anchor, bool show_notice) {
    if (image.empty()) return false;
    bool added{};
    try {
        if (shelf_) added = shelf_->stage_capture(image);
        else {
            ShelfItems items(shelf_items_path(history_.directory()));
            items.load();
            added = items.add_capture(image);
        }
    } catch (...) {}
    if (added && show_notice) notice(L"已加入暂存架", L"Added to shelf", anchor);
    return added;
}

bool App::stage_text_to_shelf(std::wstring text, Point anchor) {
    bool added{};
    try {
        if (shelf_) added = shelf_->stage_text(std::move(text));
        else {
            ShelfItems items(shelf_items_path(history_.directory()));
            items.load();
            added = items.add_text(std::move(text));
        }
    } catch (...) {}
    if (added) notice(L"已加入暂存架", L"Added to shelf", anchor);
    else notice(L"无法加入暂存架。", L"Couldn't add to shelf.", anchor);
    return added;
}

void App::on_shelf_edge_timer() {
    const auto action = shelf_edge_.timer(!shelf_ && can_open_shelf());
    if (action == ShelfEdge::Action::Open) {
        GUITHREADINFO info{};
        info.cbSize = sizeof(info);
        constexpr auto menu_flags = GUI_INMENUMODE | GUI_SYSTEMMENUMODE | GUI_POPUPMENUMODE;
        if (!GetGUIThreadInfo(0, &info) || !(info.flags & menu_flags)) open_shelf(false);
    }
    if (action != ShelfEdge::Action::Close || !shelf_ || shelf_->stay_open() || GetForegroundWindow() == shelf_->window()) return;
    if (shelf_->interacting()) shelf_edge_.defer_close();
    else shelf_->close();
}

bool App::open_collage(std::vector<CollageSource> sources) {
    if (collage_) {
        if (collage_->closing()) return false;
        const bool added = collage_->append_sources(std::move(sources));
        if (added) collage_->focus();
        return added;
    }
    auto studio = std::make_unique<CollageStudio>(host_, prefs_, clipboard_, std::move(sources),
        [this](Image image) { return add_pin(std::move(image)); });
    if (!studio->open()) return false;
    collage_ = std::move(studio);
    return true;
}

bool App::suppress_selection_bubble() const {
    return popup_ || long_shot_ || recording_active() || countdown_ || reporting_ || history_menu_ || translate_;
}

App* App::double_tap_owner_{};

void App::sync_double_tap_hook(bool allow) {
    const bool needed = allow && host_ && prefs_.hotkeys_enabled &&
        std::ranges::any_of(prefs_.hotkeys, [](Hotkey hk) { return hk.key != 0 && hk.double_tap; });
    if (!needed) {
        if (double_tap_hook_) UnhookWindowsHookEx(std::exchange(double_tap_hook_, nullptr));
        if (double_tap_owner_ == this) double_tap_owner_ = nullptr;
        double_tap_detector_.cancel_pending();
        double_tap_held_chord_vk_ = 0;
        shortcut_copy_ = {};
        return;
    }
    if (double_tap_hook_) return;
    double_tap_owner_ = this;
    double_tap_hook_ = SetWindowsHookExW(WH_KEYBOARD_LL, double_tap_hook_proc, GetModuleHandleW(nullptr), 0);
    if (!double_tap_hook_ && double_tap_owner_ == this) double_tap_owner_ = nullptr;
}

LRESULT CALLBACK App::double_tap_hook_proc(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && double_tap_owner_ && double_tap_owner_->host_ && lp &&
        (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN || wp == WM_KEYUP || wp == WM_SYSKEYUP)) {
        const auto& kb = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp);
        if ((kb.flags & LLKHF_INJECTED) == 0) {
            const bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
            if (double_tap_owner_->handle_double_tap_key(kb.vkCode, down)) return 1;
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

bool App::handle_double_tap_key(UINT vk, bool key_down) {
    if (!prefs_.hotkeys_enabled) return false;
    // Let Settings' own shortcut recorder capture double-taps without firing global actions.
    if (settings_ && settings_->window() && GetForegroundWindow() == settings_->window()) {
        double_tap_detector_.cancel_pending();
        double_tap_held_chord_vk_ = 0;
        return false;
    }
    if ((GetAsyncKeyState(VK_LBUTTON) < 0) || (GetAsyncKeyState(VK_RBUTTON) < 0)) {
        double_tap_detector_.cancel_pending();
    }
    const auto active_mods = DoubleTapCombo::modifiers_after_hook(vk, key_down, [](uint32_t key) {
        return GetAsyncKeyState(static_cast<int>(key)) < 0;
    });

    const ULONGLONG now = GetTickCount64();
    std::optional<DoubleTapCombo> triggered;
    bool swallow_chord = false;
    const uint32_t mod_mask = DoubleTapCombo::single_modifier_mask_for_vk(vk);
    if (mod_mask != 0) {
        const auto step = double_tap_detector_.feed_modifier_event(vk, key_down, active_mods, now);
        if (step.kind == DoubleTapModifierResult::Kind::DoubleTapped) triggered = step.combo;
    } else if (key_down) {
        const bool is_repeat = (double_tap_held_chord_vk_ == vk);
        double_tap_held_chord_vk_ = vk;
        const auto sequence = GetClipboardSequenceNumber();
        const auto chord = double_tap_detector_.feed_chord_key_down(vk, active_mods, is_repeat, now, sequence);
        if (vk == 'C' && active_mods == MOD_CONTROL && !is_repeat &&
            copy_double_tap(prefs_.hotkeys[static_cast<size_t>(Shortcut::Translation)])) {
            const auto source = GetForegroundWindow();
            if (!chord.combo) {
                shortcut_copy_ = {source, foreground_text_focus(source), sequence, 0};
            } else if (shortcut_copy_.window == source && shortcut_copy_.before == chord.first_tap_clipboard_seq) {
                shortcut_copy_.after = sequence;
            } else shortcut_copy_ = {};
        }
        if (chord.combo) {
            triggered = chord.combo;
            swallow_chord = true;
        }
    } else if (double_tap_held_chord_vk_ == vk) {
        double_tap_held_chord_vk_ = 0;
    }

    if (!triggered) return false;
    const Hotkey target{triggered->modifiers, triggered->vk, true};
    for (size_t i = 0; i < prefs_.hotkeys.size(); ++i) {
        if (registered_[i] && prefs_.hotkeys[i] == target) {
            const auto sequence = copy_double_tap(target) ? shortcut_copy_.after : 0;
            PostMessageW(host_, double_tap_key_event, static_cast<WPARAM>(i), sequence);
            // Swallow the 2nd chord key press so the foreground app doesn't receive a redundant chord;
            // never swallow modifier-only keys so OS modifier state stays consistent.
            return swallow_chord;
        }
    }
    return false;
}

void App::sync_selection_bubble() {
    const bool ready = selection_bubble_.enable(host_, prefs_.selection_bubble);
    if (!ready) prefs_.selection_bubble = false;
    if (translate_) translate_->refresh_selection_availability();
    if (ready) return;
    prefs_.save();
    if (settings_) {
        settings_->refresh_selection_bubble();
        report(L"无法启用悬浮译标。", L"Couldn't enable the selection translation button.");
    }
}

void App::open_translation(std::optional<SelectionBubble::Source> selection, TextTask task, std::optional<ShortcutCopy> user_copy,
                           std::optional<HWND> tray_source) {
    if (popup_ || long_shot_ || recording_active() || countdown_ || reporting_) return;
    const auto anchor = selection ? selection->anchor : screen_cursor();
    if (translate_) {
        translate_->activate(anchor);
        return;
    }
    auto window = std::make_unique<TranslateWindow>(host_, prefs_, &translation_history_,
        [this](std::string_view app_key, std::string_view code) { record_reverse_source(app_key, code); });
    const auto source = selection ? selection->window : user_copy ? user_copy->window : tray_source.value_or(GetForegroundWindow());
    const auto verified = selection ? selection->verified_clipboard_sequence : 0;
    if (window->open(source, anchor, selection ? std::move(selection->text) : std::wstring{}, task, verified, user_copy))
        translate_ = std::move(window);
    else report(L"无法打开翻译窗口。", L"Couldn't open text translation.");
}

void App::execute_selection_action(SelectionBubble::Source selection) {
    const auto& action = selection.action;
    const auto anchor = selection.anchor;
    const int dpi = monitor_dpi(anchor);
    const auto pin_card = [&](Image card, std::optional<int> source_dpi) {
        if (card.empty()) return false;
        const int offset = dip(22 * static_cast<int>(pins_.size() % 6), dpi);
        return add_pin(std::move(card), {}, source_dpi, Pin::CenterOnMonitor{anchor, offset});
    };

    switch (action.kind) {
    case ResolvedActionKind::OpenUrl: {
        const auto url = detect_selection_url(action.payload);
        if (!url.empty()) ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    case ResolvedActionKind::OpenFile:
    case ResolvedActionKind::OpenDirectory: {
        const auto verified = SelectionBubble::revalidate_local_path(action.payload, selection.window);
        if (!verified || verified->is_executable_or_restricted) {
            notice(L"路径已失效或受限，未直接打开。", L"Path unavailable or restricted.", anchor);
            return;
        }
        // Alt+Click reveals the path in Explorer (matching MSnip's Option+Click).
        if (GetKeyState(VK_MENU) < 0) {
            const std::wstring params = L"/select,\"" + verified->path + L"\"";
            ShellExecuteW(nullptr, L"open", L"explorer.exe", params.c_str(), nullptr, SW_SHOWNORMAL);
            return;
        }
        if (action.kind == ResolvedActionKind::OpenFile && !action.source_location.empty()) {
            if (const auto loc = parse_source_location(action.source_location)) {
                // Prefer the file extension's registered default opener over the source app
                // so selecting `foo.cpp:42` in Terminal, Chrome, or Slack jumps in VS Code / Cursor / JetBrains.
                std::wstring opener;
                const auto ext = std::filesystem::path(verified->path).extension().wstring();
                if (!ext.empty()) {
                    DWORD chars = 0;
                    if (AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_EXECUTABLE, ext.c_str(), nullptr, nullptr, &chars) == S_FALSE &&
                        chars > 1 && chars < 1024) {
                        std::wstring exe_path(chars, L'\0');
                        if (SUCCEEDED(AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_EXECUTABLE, ext.c_str(), nullptr, exe_path.data(), &chars))) {
                            exe_path.resize(wcsnlen(exe_path.c_str(), exe_path.size()));
                            opener = std::filesystem::path(exe_path).filename().wstring();
                        }
                    }
                }
                auto jump = !opener.empty() ? editor_jump_url(verified->path, *loc, opener) : std::wstring{};
                if (jump.empty()) jump = editor_jump_url(verified->path, *loc, selection.source_process);
                if (!jump.empty()) {
                    ShellExecuteW(nullptr, L"open", jump.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    return;
                }
            }
        }
        ShellExecuteW(nullptr, L"open", verified->path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    case ResolvedActionKind::RevealInExplorer: {
        const auto verified = SelectionBubble::revalidate_local_path(action.payload, selection.window);
        if (!verified) {
            notice(L"本地路径已不存在。", L"Local path no longer exists.", anchor);
            return;
        }
        const std::wstring params = L"/select,\"" + verified->path + L"\"";
        ShellExecuteW(nullptr, L"open", L"explorer.exe", params.c_str(), nullptr, SW_SHOWNORMAL);
        return;
    }
    case ResolvedActionKind::PinImageFile: {
        const auto verified = SelectionBubble::revalidate_local_path(action.payload);
        if (!verified || !verified->is_image) {
            notice(L"图片文件已不可用。", L"Image file is no longer available.", anchor);
            return;
        }
        auto img = load_image(verified->path);
        if (!pin_card(std::move(img), std::nullopt))
            notice(L"无法加载该图片。", L"Couldn't load the image.", anchor);
        return;
    }
    case ResolvedActionKind::PinColor:
        pin_card(render_color_card(action.color, dpi), dpi);
        return;
    case ResolvedActionKind::CopyMenu:
        return;
    case ResolvedActionKind::Standard:
        break;
    }

    switch (action.standard) {
    case SelectionActionKind::Translate:
        open_translation(std::move(selection), TextTask::Translate);
        break;
    case SelectionActionKind::Polish:
        open_translation(std::move(selection), TextTask::Polish);
        break;
    case SelectionActionKind::Explain:
        open_translation(std::move(selection), TextTask::Explain);
        break;
    case SelectionActionKind::Copy:
        if (selection.copy_mode == SelectionCopyMode::Append) {
            bool ok = false;
            if (!selection.text.empty()) {
                const DWORD seq_before = GetClipboardSequenceNumber();
                const UINT exclude_fmt = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
                const UINT ignore_fmt = RegisterClipboardFormatW(L"Clipboard Viewer Ignore");
                bool opened = false;
                for (int attempt = 0; attempt < 5 && !opened; ++attempt) {
                    opened = OpenClipboard(host_) != FALSE;
                    if (!opened) Sleep(10);
                }
                if (opened) {
                    const bool has_non_text = IsClipboardFormatAvailable(CF_BITMAP) || IsClipboardFormatAvailable(CF_DIB) ||
                        IsClipboardFormatAvailable(CF_DIBV5) || IsClipboardFormatAvailable(CF_HDROP) ||
                        (exclude_fmt && IsClipboardFormatAvailable(exclude_fmt)) ||
                        (ignore_fmt && IsClipboardFormatAvailable(ignore_fmt));
                    const bool is_empty = EnumClipboardFormats(0) == 0;
                    std::wstring previous;
                    bool plain_text_ok = false;
                    if (!has_non_text) {
                        if (is_empty) {
                            plain_text_ok = true;
                        } else if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
                            if (const auto handle = GetClipboardData(CF_UNICODETEXT)) {
                                if (const auto* raw = static_cast<const wchar_t*>(GlobalLock(handle))) {
                                    previous.assign(raw, wcsnlen(raw, GlobalSize(handle) / sizeof(wchar_t)));
                                    GlobalUnlock(handle);
                                    plain_text_ok = true;
                                }
                            }
                        }
                    }
                    CloseClipboard();
                    if (plain_text_ok && GetClipboardSequenceNumber() == seq_before) {
                        ok = copy_text(host_, append_selection_text(previous, selection.text));
                    }
                }
            }
            if (ok) notice(L"已追加到剪贴板", L"Appended to clipboard", anchor);
            else notice(L"无法追加，请先复制普通文本", L"Can't append — copy plain text first", anchor);
        } else if (selection.copy_mode == SelectionCopyMode::SingleLine) {
            const auto merged = single_line_for_copy(selection.text);
            if (!merged.empty() && copy_text(host_, merged))
                notice(L"已复制为一行", L"Copied as one line", anchor);
        } else if (copy_text(host_, selection.text)) {
            notice(L"已复制选中文字", L"Copied selection", anchor);
        }
        break;
    case SelectionActionKind::Shelf:
        stage_text_to_shelf(std::move(selection.text), anchor);
        break;
    case SelectionActionKind::Search: {
        const auto url = selection_search_url(prefs_.selection_search_engine, selection.text);
        if (!url.empty()) ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    }
    case SelectionActionKind::Pin:
        pin_card(render_text_note(selection.text, prefs_.chinese(), dpi), dpi);
        break;
    case SelectionActionKind::Speak: {
        if (bubble_speaking_) {
            bubble_speech_.stop();
            bubble_speaking_ = false;
            notice(L"已停止朗读。", L"Stopped reading aloud.", anchor);
            break;
        }
        bubble_speech_.stop();
        const auto started = bubble_speech_.start(host_, selection_speech_event, selection.text, nullptr, prefs_.preferred_speech_voice);
        bubble_speaking_ = (started == SpeechStart::Started);
        if (started == SpeechStart::Started) notice(L"正在朗读…", L"Reading aloud…", anchor);
        else if (started == SpeechStart::NoVoice) notice(L"未找到可用的系统语音。", L"No system voice available.", anchor);
        else notice(L"无法开始朗读。", L"Couldn't start reading aloud.", anchor);
        break;
    }
    default:
        open_translation(std::move(selection), TextTask::Translate);
        break;
    }
}

void App::show_updates(bool check_now) {
    if (!popup_ && !long_shot_ && !recording_active() &&
        updates_.show(host_, settings_ && settings_->window() ? settings_->window() : host_, prefs_, [this] {
            return !popup_ && !long_shot_ && !recording_ && !countdown_ && !collage_;
        }, check_now)) PostMessageW(host_, WM_CLOSE, 0, 0);
}

void App::open_settings(int tab, bool above_results) {
    updates_.enter(host_);
    if (!settings_) {
        settings_ = std::make_unique<win::Settings>(host_, prefs_, registered_,
            [this](Preferences draft) {
                const auto outcome = apply_preferences(host_, shortcut_base, registered_, prefs_, std::move(draft));
                sync_double_tap_hook();
                return outcome;
            },
            [this] {
                register_missing_hotkeys(host_, shortcut_base, prefs_.hotkeys, registered_);
                sync_double_tap_hook();
            });
    }
    settings_->set_available_update(updates_.available_tag());
    if (!settings_->open(tab, above_results)) { settings_.reset(); return; }
    if (!prefs_.has_seen_quick_tips && !above_results && settings_->window()) {
        prefs_.has_seen_quick_tips = true;
        prefs_.save();
        show_quick_tips(settings_->window(), prefs_);
    }
}

void App::finish_overlay() {
    auto result = popup_->take_result();
    popup_.reset();
    const auto edited = edit_owner_;
    edit_owner_ = nullptr;
    auto pin = edited ? find_pin(edited) : nullptr;
    if (pin) pin->show(!hidden_);
    if (!result) return;
    if (result->action == Output::Scroll) { start_long_shot(result->region); return; }
    if (result->action == Output::Record) { start_recording(result->region); return; }
    if (!edited && !result->image.empty()) last_region_ = result->region;
    output_selection(std::move(*result), pin);
}

void App::start_long_shot(Rect region) {
    last_region_ = region;
    const auto center = handle_point(region, Handle::None);
    if (const auto target = GetAncestor(WindowFromPoint({center.x, center.y}), GA_ROOT); target && target != host_)
        SetForegroundWindow(target);
    long_shot_ = std::make_unique<LongShot>(host_, region, prefs_);
    if (!long_shot_->open()) {
        long_shot_.reset();
        log_diagnostic_event(DiagnosticEvent::ScrollStartFailed);
        report(L"无法打开长截图。请在单个显示器内框选，并给操作栏留出位置。",
               L"Couldn't start scrolling capture. Leave room for the controls on one display.");
    }
}

void App::finish_long_shot() {
    const bool failed = long_shot_->capture_failed();
    auto result = long_shot_->take_result();
    long_shot_.reset();
    if (result) output_selection(std::move(*result));
    else if (failed) {
        log_diagnostic_event(DiagnosticEvent::ScrollCaptureFailed);
        report(L"无法读取长截图选区。", L"Couldn't read the scrolling capture region.");
    }
}

void App::start_recording(Rect region) {
    if (recording_) { recording_->activate(true); return; }
    const auto center = handle_point(region, Handle::None);
    const auto target = GetAncestor(WindowFromPoint({center.x, center.y}), GA_ROOT);
    auto recording = std::make_unique<RecordingProcess>();
    if (!recording->start(host_, region, prefs_)) {
        log_diagnostic_event(DiagnosticEvent::RecordingStartFailed);
        report(L"无法打开录屏操作栏。", L"Couldn't open the recording controls.");
        return;
    }
    recording_ = std::move(recording);
    if (!prefs_.show_tray_icon) {
        tray_icon(NIM_ADD);
        temp_tray_icon_ = true;
    }
    if (target && target != host_) SetForegroundWindow(target);
}

void App::finish_recording() {
    const auto status = recording_->result();
    if (FAILED(status)) log_diagnostic_event(DiagnosticEvent::RecordingFailed, static_cast<uint32_t>(status));
    recording_.reset();
    if (std::exchange(temp_tray_icon_, false) && !prefs_.show_tray_icon) tray_icon(NIM_DELETE);
    if (closing_) {
        KillTimer(host_, recording_close_timer);
        DestroyWindow(host_);
        return;
    }
    if (SUCCEEDED(status)) return;
    switch (status) {
    case recording_no_default_output:
        report(L"未找到默认声音输出设备。请在 Windows 声音设置中选择输出设备，或重新录制并关闭系统声音。",
               L"No default audio output device. Choose an output device in Windows Sound settings, or record again with system audio off.");
        return;
    case recording_no_default_microphone:
        report(L"未找到默认麦克风。请在 Windows 声音设置中选择输入设备，或重新录制并关闭麦克风。",
               L"No default microphone. Choose an input device in Windows Sound settings, or record again with the microphone off.");
        return;
    case recording_microphone_access_denied:
        report(L"无法访问麦克风。请在 Windows 麦克风隐私设置中允许桌面应用访问麦克风。",
               L"Microphone access denied. Allow desktop apps to access the microphone in Windows microphone privacy settings.");
        return;
    }
    wchar_t code[24]{};
    swprintf_s(code, L" (0x%08lX)", static_cast<unsigned long>(status));
    const auto zh = std::wstring(L"录屏失败。") + code;
    const auto en = std::wstring(L"Screen recording failed.") + code;
    report(zh.c_str(), en.c_str());
}

HRESULT App::copy_recording_file(const std::filesystem::path& file, bool gif) {
    ComPtr<IDataObject> object;
    const auto status = put_recording_on_clipboard(file, gif, object);
    if (SUCCEEDED(status)) {
        try { track_recording_file(file, true, gif); }
        catch (...) { /* The clipboard owns the file once OleSetClipboard succeeds. */ }
    }
    return status;
}

void App::track_recording_file(const std::filesystem::path& file, bool copied, bool gif) {
    bool added{};
    std::filesystem::path archived;
    try {
        if (shelf_) added = shelf_->track_file(file, copied, gif, &archived);
        else {
            ShelfItems items(shelf_items_path(history_.directory()));
            items.load();
            added = copied ? items.add_recording_copy(file, gif, &archived) : items.add_files(std::span(&file, 1));
        }
    } catch (...) {}
    if (!added && host_) report(L"无法将录屏加入暂存架。", L"Couldn't add the recording to the shelf.");
    if (prefs_.quick_preview != QuickPreviewMode::Off && (!copied || !archived.empty())) {
        QuickPreviewItem item;
        item.recording = true;
        item.copied = copied;
        item.file = copied ? std::move(archived) : file;
        quick_preview_.present(std::move(item), {}, screen_cursor());
    }
}

void App::output_selection(SelectionResult result, Pin* pin) {
    auto& [action, image, region, alternate, translation, scrolling_capture, pin_canvas, pin_crop, save_folder] = result;
    if (action == Output::Apply && pin_canvas) {
        if (pin) {
            const auto bytes = pin_canvas->base->pixels().size_bytes() + image.pixels().size_bytes();
            if (!pin_pixels_fit(bytes, pin)) {
                report(L"贴图已达到内存上限。关闭一些贴图后再试。", L"The pin memory limit was reached. Close some pins and try again.");
                return;
            }
            pin->apply_annotations(std::move(*pin_canvas), std::move(image));
        }
        return;
    }
    if (image.empty()) { report(L"无法生成图片。", L"Couldn't render the image."); return; }
    const int dpi = pin ? pin->source_dpi() : capture_dpi(region);
    switch (action) {
    case Output::Apply: if (pin && !pin_crop.empty()) pin->apply_crop(std::move(image), pin_crop); return;
    case Output::Ocr: case Output::SilentOcr: case Output::Formula:
        if (!open_ocr(std::move(image), handle_point(region, Handle::None), alternate,
                      action == Output::Formula ? OcrMode::Formula : OcrMode::Text, dpi, scrolling_capture, action == Output::SilentOcr))
            report(L"无法打开识别窗口。", L"Couldn't open the recognition window.");
        return;
    case Output::Translate:
        if (!open_screenshot_translation(std::make_shared<const Image>(std::move(image)), handle_point(region, Handle::None),
                                         std::move(translation), dpi))
            report(L"无法打开截图翻译。", L"Couldn't open screenshot translation.");
        return;
    case Output::Copy: case Output::CopyWithPath: {
        auto pixels = std::make_shared<const Image>(std::move(image));
        uint64_t ticket{};
        const auto mode = action == Output::CopyWithPath ? CaptureClipboard::Copy::WithPath : CaptureClipboard::Copy::Adaptive;
        if (!clipboard_.copy(host_, pixels, &ticket, mode)) {
            log_diagnostic_event(DiagnosticEvent::ClipboardWriteFailed);
            report(L"无法写入剪贴板。", L"Couldn't write to the clipboard.");
        } else if (action == Output::CopyWithPath && prefs_.quick_preview != QuickPreviewMode::All)
            notice(L"已复制截图与临时 PNG 路径", L"Capture and temporary PNG path copied", handle_point(region, Handle::None));
        finish_image_output(std::move(pixels), region, dpi, ticket, {}, false);
        return;
    }
    case Output::Pin: case Output::PinAndEdit: {
        auto pixels = std::make_shared<const Image>(std::move(image));
        if (prefs_.capture_history && history_.record_shared(pixels) && shelf_) shelf_->history_changed();
        if (add_pin(std::move(pixels), region) && action == Output::PinAndEdit)
            edit_pin(pins_.back()->window(), false);
        return;
    }
    case Output::Save: case Output::SaveAs: {
        std::filesystem::path path;
        const int resize_from_dpi = prefs_.save_at_100_percent ? dpi : 96;
        const bool saved = action == Output::Save
            ? quick_save_image(image, prefs_.format, save_folder.empty() ? prefs_.folder : save_folder,
                               prefs_.image_template, resize_from_dpi, &path)
            : save_dialog(host_, image, save_dialog_folder(prefs_.folder, prefs_.recent_save_folders),
                          prefs_.format, prefs_.chinese(), prefs_.image_template, resize_from_dpi, &path);
        if (!saved) {
            log_diagnostic_event(DiagnosticEvent::ImageSaveFailed);
            report(L"无法保存截图。", L"Couldn't save the screenshot.");
        } else if (!path.empty() && (action == Output::SaveAs || !save_folder.empty())) {
            if (record_save_folder(prefs_.recent_save_folders, path.parent_path())) prefs_.save();
        }
        finish_image_output(std::make_shared<const Image>(std::move(image)), region, dpi, 0, std::move(path), false);
        return;
    }
    case Output::Shelve: {
        const auto anchor = handle_point(region, Handle::None);
        if (!stage_capture_to_shelf(image, anchor)) {
            report(L"无法将截图加入暂存架。", L"Couldn't add the screenshot to the shelf.");
        }
        return;
    }
    case Output::Scroll: case Output::Record: case Output::Rotate: case Output::Flip: return;
    }
}

void App::finish_image_output(std::shared_ptr<const Image> image, Rect region, int dpi, uint64_t clipboard_ticket,
                              std::filesystem::path saved, bool display) {
    const auto entry = prefs_.capture_history ? history_.record_shared(image) : std::nullopt;
    if (entry && shelf_) shelf_->history_changed();
    const bool show = prefs_.quick_preview != QuickPreviewMode::Off &&
        (!saved.empty() || (clipboard_ticket && (display || prefs_.quick_preview == QuickPreviewMode::All)));
    if (!show) {
        if (!saved.empty()) notice(L"已保存截图", L"Screenshot saved", handle_point(region, Handle::None));
        return;
    }
    QuickPreviewItem item;
    item.region = region;
    item.pixels = {image->width(), image->height()};
    item.dpi = dpi;
    item.file = std::move(saved);
    item.copied = clipboard_ticket != 0;
    item.clipboard_ticket = clipboard_ticket;
    item.entry = entry;
    auto thumb = quick_preview_thumbnail(*image);
    quick_preview_.present(std::move(item), std::move(thumb), handle_point(region, Handle::None));
}

void App::act_quick_preview(QuickPreview::Action action, QuickPreviewItem& item) {
    using Action = QuickPreview::Action;
    const auto failed = [] { MessageBeep(MB_ICONWARNING); };
    if (action == Action::SaveOrReveal && !item.file.empty()) {
        PIDLIST_ABSOLUTE path{};
        const auto status = SHParseDisplayName(item.file.c_str(), nullptr, &path, 0, nullptr);
        std::unique_ptr<std::remove_pointer_t<PIDLIST_ABSOLUTE>, decltype(&CoTaskMemFree)> shell_item(path, CoTaskMemFree);
        if (FAILED(status) || FAILED(SHOpenFolderAndSelectItems(path, 0, nullptr, 0))) failed();
        return;
    }
    if (item.recording) {
        if (action == Action::Copy) {
            if (!copy_attachment(host_, {AttachmentKind::File, item.file.native(), {}})) failed();
        } else if (action == Action::Drag && FAILED(drag_shelf_file(host_, item.file))) failed();
        return;
    }
    if (action == Action::Drag && !item.file.empty()) {
        if (FAILED(drag_shelf_file(host_, item.file))) failed();
        return;
    }
    auto image = item.pin_image.lock();
    if (!image) image = clipboard_.snapshot(host_, item.clipboard_ticket);
    if (!image && item.entry) image = history_.snapshot(*item.entry);
    if (!image && !item.file.empty()) {
        image = std::make_shared<const Image>(load_image(item.file));
        item.dpi = 0;
    }
    if (!image || image->empty()) { failed(); return; }
    switch (action) {
    case Action::Copy:
        if (!clipboard_.copy(host_, image, &item.clipboard_ticket)) failed();
        break;
    case Action::Pin: case Action::Annotate:
        if (add_pin(std::move(image), item.region, item.dpi) && action == Action::Annotate)
            edit_pin(pins_.back()->window(), false);
        break;
    case Action::Ocr:
        if (!open_ocr(std::move(image), handle_point(item.region, Handle::None), GetKeyState(VK_MENU) < 0, OcrMode::Text, item.dpi)) failed();
        break;
    case Action::SaveOrReveal: {
        const int dpi = prefs_.save_at_100_percent ? item.dpi : 96;
        if (!quick_save_image(*image, prefs_.format, prefs_.folder, prefs_.image_template, dpi, &item.file)) { failed(); break; }
        quick_preview_.present(std::move(item), quick_preview_thumbnail(*image), screen_cursor());
        break;
    }
    case Action::Drag: {
        ComPtr<IDataObject> data;
        if (FAILED(make_image_clipboard_data(image, data)) || FAILED(drag_copy(*data.Get()))) failed();
        break;
    }
    case Action::Dismiss: break;
    }
}

bool App::open_ocr(Image image, Point where, bool alternate, OcrMode mode, int source_dpi, bool scrolling_capture, bool force_copy) {
    if (image.empty()) return false;
    return open_ocr(std::make_shared<const Image>(std::move(image)), where, alternate, mode, source_dpi, scrolling_capture, force_copy);
}

bool App::open_ocr(std::shared_ptr<const Image> image, Point where, bool alternate, OcrMode mode, int source_dpi,
                   bool scrolling_capture, bool force_copy) {
    if (!image || image->empty() || popup_ || long_shot_ || recording_active() || countdown_ || reporting_) return false;
    const bool review = OcrWindow::presentation(prefs_, *image, where, alternate, mode, source_dpi, scrolling_capture, force_copy).opens_review;
    auto& slot = mode == OcrMode::Formula ? formula_ : review ? ocr_ : silent_ocr_;
    if (slot) {
        if (mode == OcrMode::Text)
            slot->set_reverse_language_recorder(last_capture_app_key_,
                [this](std::string_view app_key, std::string_view code) { record_reverse_source(app_key, code); });
        return slot->open(std::move(image), where, alternate, source_dpi, scrolling_capture, force_copy);
    }
    OcrWindow::ReviewAction review_action;
    if (!review) review_action = [this](OcrWindow& compact) -> OcrWindow& { return review_silent_ocr(compact); };
    auto window = std::make_unique<OcrWindow>(host_, prefs_, notice_, ocr_text_flow_, mode, std::move(review_action));
    if (mode == OcrMode::Text)
        window->set_reverse_language_recorder(last_capture_app_key_,
            [this](std::string_view app_key, std::string_view code) { record_reverse_source(app_key, code); });
    if (!window->open(std::move(image), where, alternate, source_dpi, scrolling_capture, force_copy)) return false;
    slot = std::move(window);
    return true;
}

bool App::open_screenshot_translation(std::shared_ptr<const Image> image, Point where,
                                      std::optional<ScreenshotTranslationReview> seed, int source_dpi) {
    if (!image || image->empty() || popup_ || long_shot_ || recording_active() || countdown_ || reporting_) return false;
    if (ocr_) {
        ocr_->set_reverse_language_recorder(last_capture_app_key_,
            [this](std::string_view app_key, std::string_view code) { record_reverse_source(app_key, code); });
        return ocr_->open_translation(std::move(image), where, std::move(seed), source_dpi);
    }
    auto window = std::make_unique<OcrWindow>(host_, prefs_, notice_, ocr_text_flow_);
    window->set_reverse_language_recorder(last_capture_app_key_,
        [this](std::string_view app_key, std::string_view code) { record_reverse_source(app_key, code); });
    if (!window->open_translation(std::move(image), where, std::move(seed), source_dpi)) return false;
    ocr_ = std::move(window);
    return true;
}

void App::act_ocr_image(HWND result, OcrImageAction action) {
    if (popup_ || long_shot_ || recording_active() || countdown_ || reporting_) return;
    auto* panel = ocr_ && ocr_->window() == result ? ocr_.get() : nullptr;
    if (!panel && action == OcrImageAction::Pin && formula_ && formula_->window() == result) panel = formula_.get();
    auto source = panel ? panel->original_image() : std::nullopt;
    if (!source) return;
    if (action == OcrImageAction::Pin) {
        add_pin(std::move(source->pixels), {}, source->dpi, Pin::CenterOnMonitor{source->anchor, 0});
    } else if (!open_ocr(std::move(source->pixels), source->anchor, false, OcrMode::Formula, source->dpi)) {
        report(L"无法打开公式识别。", L"Couldn't open formula recognition.");
    }
}

OcrWindow& App::review_silent_ocr(OcrWindow& compact) {
    if (ocr_) ocr_->review_from(compact);
    else {
        ocr_ = std::move(silent_ocr_);
        ocr_->show_review();
    }
    return *ocr_;
}

bool App::pin_pixels_fit(size_t bytes, const Pin* replacing) const {
    for (const auto& pin : pins_) {
        if (pin.get() != replacing) bytes += pin->retained_pixel_bytes();
    }
    return bytes <= pin_byte_budget;
}

bool App::add_pin(Image image, Rect region, std::optional<int> source_dpi, std::optional<Pin::CenterOnMonitor> centered) {
    return add_pin(std::make_shared<const Image>(std::move(image)), region, source_dpi, centered);
}

bool App::add_pin(std::shared_ptr<const Image> image, Rect region, std::optional<int> source_dpi,
                  std::optional<Pin::CenterOnMonitor> centered) {
    if (!image || image->empty()) return false;
    if (pins_.size() >= max_pins || !pin_pixels_fit(image->pixels().size_bytes())) {
        report(L"贴图已达到数量或内存上限。关闭一些贴图后再试。", L"The pin count or memory limit was reached. Close some pins and try again.");
        return false;
    }
    auto pin = std::make_unique<Pin>(host_, std::move(image), prefs_, [this](const Pin& saved, std::filesystem::path path) {
        if (prefs_.quick_preview == QuickPreviewMode::Off) return;
        RECT frame{};
        if (!GetWindowRect(saved.window(), &frame)) return;
        QuickPreviewItem item;
        item.region = rect(frame);
        item.pixels = {saved.image().width(), saved.image().height()};
        item.dpi = saved.source_dpi();
        item.pin_image = saved.image_snapshot();
        item.file = std::move(path);
        quick_preview_.present(std::move(item), quick_preview_thumbnail(saved.image()), screen_cursor());
    }, [this](std::shared_ptr<const Image> pixels, bool with_path) {
        const auto mode = with_path ? CaptureClipboard::Copy::WithPath : CaptureClipboard::Copy::Adaptive;
        return clipboard_.copy(host_, std::move(pixels), nullptr, mode);
    }, [this](int percent) {
        if (prefs_.pin_glow_percent == percent) return;
        const auto previous = std::exchange(prefs_.pin_glow_percent, percent);
        if (!prefs_.save()) prefs_.pin_glow_percent = previous;
    });
    if (!pin->open(region, source_dpi, centered)) { report(L"无法创建贴图。", L"Couldn't create a pin."); return false; }
    if (hidden_) for (const auto& other : pins_) other->show(true);
    hidden_ = false;
    pins_.push_back(std::move(pin));
    return true;
}

Pin* App::find_pin(HWND window) const {
    for (const auto& pin : pins_) if (pin->window() == window) return pin.get();
    return nullptr;
}

void App::edit_pin(HWND window, bool crop) {
    if (popup_ || long_shot_ || recording_active() || countdown_ || reporting_) return;
    auto pin = find_pin(window);
    if (!pin) return;
    const auto pixels = pin->image().bounds();
    const auto full_width = pixels.width();
    const auto full_height = pixels.height();
    RECT pin_frame{};
    const bool located = GetWindowRect(window, &pin_frame) != FALSE;
    const auto center = located ? handle_point(rect(pin_frame), Handle::None) : screen_cursor();
    const auto area = work_area(center);
    // Show pins that fit at 1:1. Larger pins use a scrollable canvas on the same monitor.
    Rect viewport;
    Rect region;
    if (full_width > area.width() || full_height > area.height()) {
        const auto dpi = monitor_dpi(center);
        const int width = std::min(area.width() * 9 / 10, dip(1040, dpi));
        const int height = std::min(area.height() * 9 / 10, dip(840, dpi));
        const int left = area.left + (area.width() - width) / 2;
        const int top = area.top + (area.height() - height) / 2;
        viewport = {left, top, left + width, top + height};
        region = pixels.offset(pin_frame.left, pin_frame.top);
    } else {
        const int x = area.left + (area.width() - full_width) / 2;
        const int y = area.top + (area.height() - full_height) / 2;
        region = pixels.offset(x, y);
    }
    auto canvas = crop ? AnnotationCanvas{pin->image_snapshot(), pixels, {}, 0, {}} : pin->annotation_canvas();
    auto editor = std::make_unique<Overlay>(host_, region, std::move(canvas), prefs_, viewport, crop);
    pin->show(false);
    if (editor->open(region)) {
        edit_owner_ = window;
        popup_ = std::move(editor);
    } else {
        editor.reset();
        pin->show(!hidden_);
        report(L"无法打开贴图编辑器。", L"Couldn't open the pin editor.");
    }
}

void App::open_image() {
    if (popup_ || long_shot_ || recording_active() || reporting_) return;
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return;
    const COMDLG_FILTERSPEC format[]{{prefs_.label(L"图片", L"Images"), L"*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tiff;*.tif;*.webp;*.heic"},
                                    {prefs_.label(L"所有文件", L"All files"), L"*.*"}};
    dialog->SetFileTypes(static_cast<UINT>(std::size(format)), format);
    dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
    if (FAILED(dialog->Show(host_))) return;
    ComPtr<IShellItem> choice;
    if (FAILED(dialog->GetResult(&choice))) return;
    PWSTR path{};
    if (FAILED(choice->GetDisplayName(SIGDN_FILESYSPATH, &path))) return;
    auto name = std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)>(path, CoTaskMemFree);
    auto image = load_image(name.get());
    if (image.empty()) report(L"无法打开图片。", L"Couldn't open the image.");
    else add_pin(std::move(image));
}

void App::report(const wchar_t* zh, const wchar_t* en) {
    if (reporting_) return;
    reporting_ = true;
    MessageBoxW(host_, prefs_.label(zh, en), L"WSnip", MB_OK | MB_ICONWARNING);
    reporting_ = false;
}

void App::notice(const wchar_t* zh, const wchar_t* en, Point anchor) {
    notice_.present(prefs_.label(zh, en), anchor, prefs_.appearance, prefs_.notification_tenths, prefs_.surface_style);
}

void App::dismiss_capture_feedback() {
    const bool dismissed_ocr = silent_ocr_ && silent_ocr_->dismiss_copy_notice();
    if (!dismissed_ocr && !quick_preview_.visible() && !notice_.visible()) return;
    notice_.close();
    quick_preview_.close();
    DwmFlush();
}

void App::delayed_capture() {
    if (popup_ || long_shot_ || recording_active() || reporting_) return;
    if (countdown_) { end_countdown(false); return; }
    const auto cursor = screen_cursor();
    const auto area = work_area(cursor);
    const auto size = dip(initial_countdown_size, monitor_dpi(cursor));
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = dispatch_countdown;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_HAND);
    cls.lpszClassName = countdown_class;
    RegisterClassExW(&cls);
    countdown_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, countdown_class,
                                 prefs_.label(L"WSnip 截图倒计时", L"WSnip capture countdown"), WS_POPUP,
                                 area.left + (area.width() - size) / 2, area.top + size, size, size,
                                 host_, nullptr, cls.hInstance, this);
    if (!countdown_) return;
    if (auto region = CreateEllipticRgn(0, 0, size, size)) {
        if (!SetWindowRgn(countdown_, region, FALSE)) DeleteObject(region);
    }
    set_excluded_from_capture(countdown_);
    seconds_left_ = prefs_.delay_seconds;
    deadline_ = GetTickCount64() + static_cast<ULONGLONG>(seconds_left_) * 1000;
    if (!SetTimer(host_, delay_timer, 100, nullptr)) { end_countdown(false); return; }
    ShowWindow(countdown_, SW_SHOWNOACTIVATE);
}

LRESULT CALLBACK App::dispatch_countdown(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE)
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (app) {
        if (msg == WM_PAINT) { app->paint_countdown(hwnd); return 0; }
        if (msg == WM_ERASEBKGND) return 1;
        if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
        if (msg == WM_LBUTTONUP || msg == WM_RBUTTONUP) { app->end_countdown(msg == WM_LBUTTONUP); return 0; }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void App::paint_countdown(HWND hwnd) {
    PAINTSTRUCT paint{};
    const auto dc = BeginPaint(hwnd, &paint);
    RECT pixels{};
    GetClientRect(hwnd, &pixels);
    const auto background = CreateSolidBrush(RGB(20, 30, 46));
    FillRect(dc, &pixels, background);
    DeleteObject(background);
    const auto radius = pixels.right / 2;
    const auto line = CreatePen(PS_SOLID, std::max(2L, radius / 9), RGB(66, 151, 255));
    const auto old_pen = SelectObject(dc, line);
    const auto old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Ellipse(dc, radius / 7, radius / 7, pixels.right - radius / 7, pixels.bottom - radius / 7);
    SelectObject(dc, old_brush);
    SelectObject(dc, old_pen);
    DeleteObject(line);
    const auto font = CreateFontW(-radius, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    const auto old_font = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    wchar_t label[8]{};
    swprintf_s(label, L"%d", seconds_left_);
    DrawTextW(dc, label, -1, &pixels, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, old_font);
    DeleteObject(font);
    EndPaint(hwnd, &paint);
}

void App::end_countdown(bool capture) {
    KillTimer(host_, delay_timer);
    const auto window = countdown_;
    countdown_ = nullptr;
    if (window) DestroyWindow(window);
    if (capture) {
        DwmFlush();
        PostMessageW(host_, instance_command, static_cast<WPARAM>(Command::Region), 0);
    }
}
} // namespace

int run_application() {
    const auto args = read_arguments();
    if (args.intent == Arguments::Intent::Invalid) return ERROR_BAD_ARGUMENTS;
    if (args.intent == Arguments::Intent::Register || args.intent == Arguments::Intent::Unregister)
        return set_launch_protocol(args.intent == Arguments::Intent::Register);
    const auto mutex = CreateMutexW(nullptr, FALSE, instance_mutex);
    const auto prior = GetLastError();
    if (!mutex) {
        log_diagnostic_event(DiagnosticEvent::StartupFailed, prior);
        return 2;
    }
    struct Close { HANDLE value; ~Close() { CloseHandle(value); } } close{mutex};
    if (prior == ERROR_ALREADY_EXISTS) return send_to_running(args) ? 0 : 2;
    const HRESULT initialized = OleInitialize(nullptr);
    if (FAILED(initialized)) {
        log_diagnostic_event(DiagnosticEvent::StartupFailed, static_cast<uint32_t>(initialized));
        return 2;
    }
    struct Apartment { ~Apartment() { OleUninitialize(); } } apartment;
    return App{}.run(args);
}

} // namespace wsnip::win

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR command_line, int) {
    if (const auto ocr = wsnip::win::run_ocr_worker(command_line)) return *ocr;
    if (const auto capture = wsnip::win::run_capture_worker(command_line)) return *capture;
    if (const auto recording = wsnip::win::run_hdr_recording_worker(command_line)) return *recording;
    if (const auto recording = wsnip::win::run_recording_process(command_line)) return *recording;
    if (const auto thumb = wsnip::win::run_recording_thumbnail_process(command_line)) return *thumb;
    try {
        if (const auto restart = wsnip::win::finish_release_restart(command_line); restart && !*restart) return 2;
        wsnip::win::enable_ocr_worker();
        return wsnip::win::run_application();
    } catch (...) {
        wsnip::win::log_diagnostic_event(wsnip::win::DiagnosticEvent::StartupFailed);
        MessageBoxW(nullptr, L"WSnip couldn't start.", L"WSnip", MB_OK | MB_ICONERROR);
        return 2;
    }
}
