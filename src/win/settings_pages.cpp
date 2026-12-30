#include "win/settings.hpp"

#include "win/image_io.hpp"
#include "win/language_picker.hpp"
#include "win/ocr_engine.hpp"
#include "win/selection_action_settings.hpp"
#include "win/selection_view.hpp"
#include "win/settings_control_ids.hpp"
#include "win/speech_playback.hpp"

#include <commctrl.h>

namespace wsnip::win {
namespace {
constexpr DWORD dropdown = CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP;
constexpr Rect row_title(int y) { return {18, y + 8, -304, y + 36}; }
constexpr Rect toggle(int y) { return {18, y + 6, -16, y + 38}; }
constexpr Rect picker(int y, int width = 276) { return {-16 - width, y + 8, -16, y + 210}; }
constexpr Rect action(int y, int width = 128) { return {-16 - width, y + 8, -16, y + 36}; }

std::wstring selection_summary(const Preferences& prefs) {
    const auto actions = sanitize_selection_actions(prefs.selection_actions);
    const bool short_list = actions.size() <= 3;
    std::wstring summary;
    size_t shown = 0;
    for (const auto action : actions) {
        if (!short_list && selection_action_is_context_only(action)) continue;
        if (shown) summary += L" · ";
        summary += selection_action_title(action, prefs.chinese());
        if (++shown == 2 && !short_list) break;
    }
    if (!short_list)
        summary += prefs.chinese() ? L" 等 " + std::to_wstring(actions.size()) + L" 项"
                                   : L" +" + std::to_wstring(actions.size() - shown);
    return summary;
}
} // namespace

void Settings::capture_number(int top, int id, const wchar_t* title, const wchar_t* hint, const wchar_t* unit,
                              const std::wstring& value) {
    const auto* ids = capture_number_for(id);
    if (!ids) return;
    // Keep the same right alignment and full-size targets even on a narrow page.
    const auto previous = column_;
    column_ = Column::Number;
    const int left = -16 - (prefs_.chinese() ? 138 : 156);
    const int seam = prefs_.chinese() ? -85 : id == HistoryLimitId ? -98 : -94;
    child(WC_STATICW, title, {18, top + 8, -276, top + 36}, SS_CENTERIMAGE);
    child(WC_STATICW, hint, {-268, top + 8, left - 8, top + 36}, SS_RIGHT | SS_CENTERIMAGE, FormDetailId);
    const auto minus = child(WC_BUTTONW, L"−", {left, top + 8, left + 28, top + 36}, BS_PUSHBUTTON | WS_TABSTOP, ids->decrease);
    column_ = Column::NumberEdit;
    const auto edit = child(WC_EDITW, value.c_str(), {left + 28, top + 8, seam - 4, top + 36},
                            WS_TABSTOP | ES_AUTOHSCROLL | ES_RIGHT | (id == NotificationDurationId ? 0 : ES_NUMBER),
                            id, colors_.contrast ? WS_EX_CLIENTEDGE : 0);
    column_ = Column::Number;
    SendMessageW(edit, EM_SETLIMITTEXT, id == DelayId ? 2 : id == HistoryLimitId ? 3 : 9, 0);
    SendMessageW(edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(units(2), 0));
    SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(label_font_), FALSE);
    const auto suffix = child(WC_STATICW, unit, {seam, top + 10, -44, top + 34},
                              SS_CENTERIMAGE | SS_NOPREFIX | SS_NOTIFY, ids->unit);
    SendMessageW(suffix, WM_SETFONT, reinterpret_cast<WPARAM>(detail_font_), FALSE);
    const auto plus = child(WC_BUTTONW, L"+", {-44, top + 8, -16, top + 36}, BS_PUSHBUTTON | WS_TABSTOP, ids->increase);
    column_ = previous;
    if (header_.accessibility) {
        const std::wstring description = std::wstring(unit) + prefs_.label(L"，", L", ") + hint;
        const auto describe = [&](HWND control, const std::wstring& name) {
            header_.accessibility->SetHwndPropStr(control, msaa::client_id, CHILDID_SELF, msaa::name, name.c_str());
            header_.accessibility->SetHwndPropStr(control, msaa::client_id, CHILDID_SELF, msaa::description, description.c_str());
        };
        describe(edit, title);
        describe(minus, std::wstring(title) + prefs_.label(L"，减少", L", decrease"));
        describe(plus, std::wstring(title) + prefs_.label(L"，增加", L", increase"));
    }
}

int Settings::section(const wchar_t* zh, const wchar_t* en, int rows) {
    const int top = sections_.empty() ? 42 : sections_.back().bottom + 44;
    const int bottom = top + rows * row_height;
    sections_.push_back({prefs_.label(zh, en), top, bottom, row_height});
    page_height_ = bottom + 24;
    return top;
}

void Settings::refresh_integrations() {
    int conflicts = 0;
    for (size_t i = 0; i < prefs_.hotkeys.size(); ++i) {
        const auto status = shortcut_status(prefs_.hotkeys, shortcut_registrations_, i);
        if (status == ShortcutStatus::Duplicate || status == ShortcutStatus::Unavailable) ++conflicts;
    }
    const auto state = [&](int id, bool enabled, bool conflict) {
        integrations_[id == HotkeyStatusId ? 0 : 1] = !enabled ? Integration::Off :
            conflict ? Integration::Conflict : Integration::On;
        const auto caption = !enabled ? prefs_.label(L"已关闭", L"Off") :
            conflict ? prefs_.label(L"有冲突", L"Conflict") : prefs_.label(L"已开启", L"On");
        SetDlgItemTextW(hwnd_, id, caption);
        if (header_.accessibility) {
            std::wstring name = id == HotkeyStatusId ? prefs_.label(L"全局快捷键", L"Global shortcuts")
                                                    : prefs_.label(L"划词工具条", L"Selection action bar");
            name += L" · ";
            name += caption;
            header_.accessibility->SetHwndPropStr(GetDlgItem(hwnd_, id), msaa::client_id, CHILDID_SELF, msaa::name, name.c_str());
        }
    };
    state(HotkeyStatusId, prefs_.hotkeys_enabled, conflicts > 0);
    state(SelectionStatusId, prefs_.selection_bubble, false);
}

void Settings::build_general() {
    const int system = section(L"系统集成", L"System integration", 2);
    label(L"全局快捷键", L"Global shortcuts", {36, system + 8, -148, system + 36});
    button(HotkeyStatusId, L"", L"", action(system));
    label(L"划词工具条", L"Selection action bar", {36, system + 52, -148, system + 80});
    button(SelectionStatusId, L"", L"", action(system + 44));
    refresh_integrations();

    const int base = section(L"基础", L"General", 9);
    label(L"外观模式", L"Appearance", row_title(base));
    choice(AppearanceId, picker(base), {prefs_.label(L"跟随系统", L"System"), prefs_.label(L"明亮", L"Light"),
           prefs_.label(L"暗黑", L"Dark")}, static_cast<int>(prefs_.appearance));
    label(L"界面质感", L"Surface style", row_title(base + 44));
    choice(SurfaceStyleId, picker(base + 44), {prefs_.label(L"经典", L"Classic"), prefs_.label(L"磨砂", L"Frosted"),
           prefs_.label(L"晶透", L"Glass")}, static_cast<int>(prefs_.surface_style));
    label(L"截图时自动识别", L"Detect when capturing", row_title(base + 88));
    choice(SnapId, picker(base + 88), {prefs_.label(L"关闭", L"Off"), prefs_.label(L"仅窗口", L"Windows"),
           prefs_.label(L"窗口与控件", L"With controls")}, static_cast<int>(prefs_.auto_snap_mode));
    label(L"框选后默认工具", L"Tool after selection", row_title(base + 132));
    const auto tool = child(WC_COMBOBOXW, L"", picker(base + 132, 160), dropdown, CaptureToolId);
    SendMessageW(tool, CB_SETDROPPEDWIDTH, units(200), 0);
    for (const auto& choice : capture_tool_choices) {
        std::wstring name;
        if (choice.id == no_capture_tool) name = prefs_.label(L"无（默认）", L"None (default)");
        else if (choice.id == last_capture_tool) name = prefs_.label(L"上次使用的工具", L"Last used tool");
        else {
            name = item_label(static_cast<Item>(choice.tool), prefs_.chinese(), false, nullptr, false);
            if (const auto hint = name.find(L" · "); hint != name.npos) name.resize(hint);
        }
        const auto row = SendMessageW(tool, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
        if (row < 0) continue;
        SendMessageW(tool, CB_SETITEMDATA, row, choice.id);
        if (choice.id == prefs_.capture_tool_id) SendMessageW(tool, CB_SETCURSEL, row, 0);
    }
    label(L"界面语言", L"Language", row_title(base + 176));
    choice(LanguageId, picker(base + 176, 160), {prefs_.label(L"跟随系统", L"System"), L"简体中文", L"English"},
           static_cast<int>(prefs_.language));
    check(LaunchId, L"开机自动启动", L"Start at sign-in", toggle(base + 220), launches_at_sign_in());
    check(ShowTrayIconId, L"在系统托盘中显示", L"Show in system tray", toggle(base + 264), prefs_.show_tray_icon);
    check(HintsId, L"截图时显示快捷键提示", L"Show shortcut hints during capture", toggle(base + 308), prefs_.hints);
    const int save = base + 352;
    label(L"截图保存位置", L"Screenshot folder", {18, save + 8, 152, save + 36});
    folder_ = child(WC_EDITW, prefs_.folder.c_str(), {158, save + 11, -178, save + 34},
                    ES_READONLY | ES_RIGHT | ES_AUTOHSCROLL | WS_TABSTOP, FolderId);
    button(BrowseId, L"更改", L"Change", {-168, save + 8, -96, save + 36});
    button(OpenFolderId, L"打开", L"Open", action(save, 72));

    const int capture = section(L"截图与保存", L"Capture and saving", 6);
    label(L"截图保存格式", L"Image format", row_title(capture));
    const auto format = child(WC_COMBOBOXW, L"", picker(capture), dropdown, FormatId);
    for (const auto& item : image_export_formats()) {
        const auto index = SendMessageW(format, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item.name));
        if (index < 0) continue;
        SendMessageW(format, CB_SETITEMDATA, index, static_cast<LPARAM>(item.format));
        if (item.format == effective_image_format(prefs_.format)) SendMessageW(format, CB_SETCURSEL, index, 0);
    }
    label(L"截取当前显示器后", L"After capturing the display", row_title(capture + 44));
    choice(FullscreenActionId, picker(capture + 44), {prefs_.label(L"仅复制", L"Copy"), prefs_.label(L"仅保存", L"Save"),
           prefs_.label(L"复制并保存", L"Copy & save")}, static_cast<int>(prefs_.fullscreen_action));
    check(SaveAt100PercentId, L"按 100% 缩放尺寸保存截图", L"Save at 100% display scale", toggle(capture + 88), prefs_.save_at_100_percent);
    check(ClipboardPathsId, L"终端粘贴路径", L"Paste paths in terminals", toggle(capture + 132), prefs_.adaptive_image_clipboard);
    capture_number(capture + 176, DelayId, prefs_.label(L"延时截图倒计时", L"Capture delay"),
                   L"1–60", prefs_.label(L"秒", L"sec"), std::to_wstring(prefs_.delay_seconds));
    label(L"快捷水印", L"Watermark", row_title(capture + 220));
    watermark_ = child(WC_EDITW, prefs_.watermark.c_str(), action(capture + 220, 276),
                       ES_AUTOHSCROLL | WS_TABSTOP, WatermarkId, WS_EX_CLIENTEDGE);
    SendMessageW(watermark_, EM_SETLIMITTEXT, watermark_text_limit, 0);

    const int recording = section(L"录屏参数", L"Recording", 5);
    const auto recording_choice = [&](int row, int id, const wchar_t* title, std::initializer_list<const wchar_t*> options,
                                      int selected, const wchar_t* description) {
        const int y = recording + 44 * row;
        child(WC_STATICW, title, row_title(y), SS_CENTERIMAGE | SS_NOPREFIX);
        choice(id, picker(y), options, selected);
        if (header_.accessibility) {
            const auto field = GetDlgItem(hwnd_, id);
            header_.accessibility->SetHwndPropStr(field, msaa::client_id, CHILDID_SELF, msaa::name, title);
            header_.accessibility->SetHwndPropStr(field, msaa::client_id, CHILDID_SELF, msaa::description, description);
        }
    };
    const auto& defaults = prefs_.recording_defaults;
    const auto gif_label = [](size_t index) {
        const auto profile = gif_recording_profiles[index];
        return std::to_wstring(profile.long_side) + L" px · " + std::to_wstring(profile.fps);
    };
    const std::array gif_labels{gif_label(0), gif_label(1), gif_label(2)};
    recording_choice(0, GifRecordingPresetId, prefs_.label(L"GIF 清晰度与帧率", L"GIF size and FPS"),
                     {gif_labels[0].c_str(), gif_labels[1].c_str(), gif_labels[2].c_str()}, static_cast<int>(defaults.gif),
                     prefs_.label(L"最长边像素数和每秒帧数。GIF 不录音。", L"Maximum long edge in pixels and frames per second. GIFs are silent."));
    recording_choice(1, Mp4QualityId, prefs_.label(L"MP4 清晰度", L"MP4 quality"),
                     {prefs_.label(L"标准", L"Standard"), prefs_.label(L"高清", L"High"), prefs_.label(L"原画", L"Original")},
                     static_cast<int>(defaults.mp4), prefs_.label(L"标准最长边 1280 像素，高清 1920 像素。原画受编码尺寸限制。",
                     L"Standard limits the long edge to 1280 pixels and High to 1920. Original respects encoder limits."));
    recording_choice(2, Mp4RateId, prefs_.label(L"MP4 录制帧率", L"MP4 frame rate"),
                     {L"30 fps", L"60 fps", prefs_.label(L"跟随屏幕", L"Display")}, static_cast<int>(defaults.rate),
                     prefs_.label(L"跟随屏幕最高 120 帧，输出长边大于 2560 像素时最高 60 帧。",
                                  L"Display uses up to 120 fps, or 60 fps for output longer than 2560 pixels."));
    check(RecordingCursorId, L"录屏显示鼠标光标", L"Show cursor in recordings", toggle(recording + 132), prefs_.recording_cursor);
    check(RecordingAudioTracksId, L"MP4 双音轨分轨", L"Separate MP4 audio tracks", toggle(recording + 176),
          prefs_.recording_audio_tracks == RecordingAudioTrackMode::SeparateTracks);

    const int shelf = section(L"命名、贴图与反馈", L"Naming, pins and feedback", 7);
    label(L"保存文件名模板", L"Filename template", row_title(shelf));
    button(FilenameTemplateId, L"编辑模板…", L"Edit template…", action(shelf));
    label(L"贴图默认发光边", L"Pin glow", row_title(shelf + 44));
    button(PinGlowId, L"调整光晕…", L"Adjust glow…", action(shelf + 44));
    check(ShelfIncludesRecentId, L"截图自动加入暂存架", L"Add captures to the shelf", toggle(shelf + 88), prefs_.shelf_includes_recent);
    label(L"顶部暂存架显示方式", L"Capture shelf", row_title(shelf + 132));
    choice(ShelfTriggerId, picker(shelf + 132), {prefs_.label(L"快捷键切换", L"Shortcut"), prefs_.label(L"悬停展开", L"Hover"),
           prefs_.label(L"常驻显示", L"Always")}, static_cast<int>(prefs_.shelf_trigger));
    label(L"右下角预览速览卡", L"Quick preview", row_title(shelf + 176));
    choice(QuickPreviewId, picker(shelf + 176), {prefs_.label(L"关闭", L"Off"),
           prefs_.label(L"保存与录屏", L"Saves & video"), prefs_.label(L"全部截图", L"All captures")}, static_cast<int>(prefs_.quick_preview));
    capture_number(shelf + 220, HistoryLimitId, prefs_.label(L"保留历史截图数量", L"Captures to keep"),
                   prefs_.label(L"0 清空历史", L"0 clears history"), prefs_.label(L"张", L"shots"), std::to_wstring(prefs_.capture_history_limit));
    capture_number(shelf + 264, NotificationDurationId, prefs_.label(L"通知停留时间", L"Notification duration"),
                   prefs_.label(L"0 关闭", L"0 turns off"), prefs_.label(L"秒", L"sec"), duration_field_text(prefs_.notification_tenths));

    const int config = section(L"配置与诊断", L"Configuration and diagnostics", 2);
    label(L"备份与迁移配置", L"Backup and migration", row_title(config));
    button(ExportSettings, L"导出配置", L"Export…", { -252, config + 8, -138, config + 36});
    button(ImportSettings, L"导入配置", L"Import…", action(config, 114));
    label(L"诊断信息与日志", L"Diagnostics and logs", row_title(config + 44));
    button(DiagnosticSettings, L"诊断报告…", L"Diagnostics…", action(config + 44, 114));
}

void Settings::refresh_selection_options() {
    if (selected_tab_ != 2 || built_tab_ != 2 || selection_section_.index >= sections_.size()) return;
    const bool enabled = prefs_.selection_bubble;
    const bool search = enabled && std::ranges::find(prefs_.selection_actions, SelectionActionKind::Search) !=
                                   prefs_.selection_actions.end();
    const auto toggle = GetDlgItem(hwnd_, SelectionBubbleId);
    SendMessageW(toggle, BM_SETCHECK, enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    CheckDlgButton(hwnd_, SelectionCompactId, prefs_.selection_bubble_compact ? BST_CHECKED : BST_UNCHECKED);
    SendDlgItemMessageW(hwnd_, SelectionPositionId, CB_SETCURSEL, static_cast<WPARAM>(prefs_.selection_bubble_position), 0);
    SendDlgItemMessageW(hwnd_, SelectionSearchId, CB_SETCURSEL, static_cast<WPARAM>(prefs_.selection_search_engine), 0);
    const auto summary = selection_summary(prefs_);
    SetDlgItemTextW(hwnd_, SelectionActionsSummaryId, summary.c_str());
    if (const auto button = GetDlgItem(hwnd_, CustomizeSelectionActionsId); header_.accessibility && button)
        header_.accessibility->SetHwndPropStr(button, msaa::client_id, CHILDID_SELF, msaa::description, summary.c_str());
    const auto& range = selection_section_;
    auto& section = sections_[range.index];
    const int rows = !enabled ? 1 : search ? 5 : 4;
    const int delta = section.top + rows * row_height - section.bottom;
    if (!delta) return;
    hide_selection_help();
    const auto show = [&](HWND field, bool visible) {
        if (!visible && GetFocus() == field) SetFocus(toggle);
        ShowWindow(field, visible ? SW_SHOWNOACTIVATE : SW_HIDE);
    };
    show(GetDlgItem(hwnd_, SelectionHelpId), enabled);
    for (size_t i = range.options; i < range.end; ++i)
        show(children_[i].window, i < range.search ? enabled : search);
    // Move the existing controls. Recreating the page would lose focus
    // and any unfinished OCR or formula settings farther down the page.
    section.bottom += delta;
    for (size_t i = range.index + 1; i < sections_.size(); ++i) {
        sections_[i].top += delta;
        sections_[i].bottom += delta;
    }
    for (size_t i = range.end; i < children_.size(); ++i) {
        auto& field = children_[i];
        if (field.column == Column::Body) field.bounds = field.bounds.offset(0, delta);
    }
    page_height_ += delta;
    if (!building_) {
        update_viewport();
        if (auto focus = GetFocus(); IsChild(hwnd_, focus)) reveal(focus);
    }
}

void Settings::build_recognition() {
    const int trans = section(L"翻译", L"Translation", 5);
    label(L"默认翻译引擎", L"Default translation service", row_title(trans));
    const auto& profiles = prefs_.translation_profiles;
    const auto active = profiles.primary < profiles.entries.size() ? describe_service(profiles.primary) : ServiceRow{};
    const auto service = active.active ? active.title : std::wstring(prefs_.label(L"配置翻译服务…", L"Configure services…"));
    child(WC_BUTTONW, service.c_str(), action(trans, 276), WS_TABSTOP | BS_PUSHBUTTON, ServiceSettingsId);
    label(L"默认目标语言", L"Default target language", row_title(trans + 44));
    const auto language = child(WC_COMBOBOXW, L"", picker(trans + 44), dropdown, DefaultTargetId);
    initialize_language_combo(language, prefs_.chinese(), LanguageMenu::Target, prefs_.translation_target_choice(), prefs_.translation_style);
    label(L"原地替换目标语言", L"Replace target language", row_title(trans + 88));
    const auto target = child(WC_COMBOBOXW, L"", picker(trans + 88), dropdown, InputTranslationTarget);
    initialize_language_combo(target, prefs_.chinese(), LanguageMenu::InputTarget, prefs_.input_translation_target, prefs_.input_translation_style);
    label(L"截图翻译展示方式", L"Screenshot translation", row_title(trans + 132));
    choice(ScreenshotTranslationReviewId, picker(trans + 132),
           {prefs_.label(L"原位译文", L"In place"), prefs_.label(L"双栏面板", L"Side-by-side review")},
           prefs_.screenshot_translation_review ? 1 : 0);
    label(L"翻译窗口显示位置", L"Window position", row_title(trans + 176));
    choice(TranslateWindowPositionId, picker(trans + 176),
           {prefs_.label(L"跟随鼠标", L"Follow cursor"), prefs_.label(L"固定位置", L"Fixed position")},
           static_cast<int>(prefs_.translate_window_position));

    selection_section_.index = sections_.size();
    const int selection = section(L"划词", L"Text selection", 5);
    const auto key = prefs_.hotkeys[static_cast<size_t>(Shortcut::Translation)];
    std::wstring link = prefs_.label(L"划词快捷键", L"Selection shortcut");
    if (key.key) link += L" · " + shortcut_text(key);
    link += L"  ›";
    child(WC_BUTTONW, link.c_str(), {-306, selection - 33, -16, selection - 3}, WS_TABSTOP | BS_PUSHBUTTON, SelectionShortcutId);
    header_.selection_help = selection_bar_help(prefs_, shortcut_registrations_);
    const int help_x = prefs_.chinese() ? 180 : 222;
    const auto info = child(WC_BUTTONW, L"?", {help_x, selection + 9, help_x + 26, selection + 35},
                            WS_TABSTOP | BS_PUSHBUTTON, SelectionHelpId);
    // The help button precedes the full-row switch in z order so the switch clips around it.
    check(SelectionBubbleId, L"选中文字后显示划词工具条", L"Show action bar after selection", toggle(selection), prefs_.selection_bubble);
    if (header_.accessibility && info)
        header_.accessibility->SetHwndPropStr(info, msaa::client_id, CHILDID_SELF, msaa::name, header_.selection_help.c_str());
    selection_section_.options = children_.size();
    check(SelectionCompactId, L"工具条折叠为小图标", L"Collapse the bar to an icon", toggle(selection + 44),
          prefs_.selection_bubble_compact);
    label(L"划词工具条位置", L"Action bar position", row_title(selection + 88));
    choice(SelectionPositionId, picker(selection + 88), {prefs_.label(L"上方", L"Above"), prefs_.label(L"下方", L"Below")},
           static_cast<int>(prefs_.selection_bubble_position));
    label(L"划词工具条动作", L"Selection actions", row_title(selection + 132));
    child(WC_STATICW, L"", {-292, selection + 140, -134, selection + 168},
          SS_RIGHT | SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOPREFIX, SelectionActionsSummaryId);
    button(CustomizeSelectionActionsId, L"自定义…", L"Customize…", action(selection + 132, 108));
    selection_section_.search = children_.size();
    label(L"划词搜索引擎", L"Search engine", row_title(selection + 176));
    choice(SelectionSearchId, picker(selection + 176), {L"Bing", L"Google", prefs_.label(L"百度", L"Baidu")},
           static_cast<int>(prefs_.selection_search_engine));
    selection_section_.end = children_.size();

    const bool automatic = prefs_.ocr_presentation == OcrPresentation::Automatic;
    const int ocr = section(L"识字 (OCR)", L"Text recognition (OCR)", automatic ? 8 : 4);
    child(WC_STATICW, prefs_.label(L"默认云引擎会自动上传当前图片。", L"Cloud defaults auto-upload images."),
          {-346, ocr - 30, -16, ocr - 6}, SS_RIGHT | SS_CENTERIMAGE | SS_NOPREFIX, OcrCloudNotice);
    label(L"识字结果", L"OCR presentation", row_title(ocr));
    choice(OcrPresentationId, picker(ocr), {prefs_.label(L"自动", L"Automatic"), prefs_.label(L"静默直拷", L"Copy text"),
           prefs_.label(L"双栏对照", L"Review")}, static_cast<int>(prefs_.ocr_presentation));
    label(L"默认识字引擎", L"Default OCR engine", row_title(ocr + 44));
    child(WC_COMBOBOXW, L"", picker(ocr + 44), dropdown, DefaultOcrEngine);
    load_recognition_engines(OcrMode::Text);
    label(L"离线识字语言", L"Offline OCR language", row_title(ocr + 88));
    choice(OcrLanguageId, picker(ocr + 88), {prefs_.label(L"跟随 Windows", L"Follow Windows"),
           prefs_.label(L"简体中文", L"Chinese (Simplified)"), L"English"}, static_cast<int>(prefs_.ocr_language));
    label(L"识字服务与测试", L"OCR services and testing", row_title(ocr + 132));
    button(CloudOcrSettings, L"云识字服务…", L"Cloud OCR services…", {-292, ocr + 140, -130, ocr + 168});
    button(TestOcr, L"测试识字", L"Test OCR", action(ocr + 132, 106));
    if (automatic) build_ocr_rules(ocr + 176);

    build_formula_settings(section(L"公式 (LaTeX)", L"Formula (LaTeX)", 3));
    const int speech = section(L"朗读", L"Speech", 1);
    label(L"朗读语音", L"Speech voice", row_title(speech));
    const auto voice = child(WC_COMBOBOXW, L"", picker(speech), dropdown, SpeechVoiceId);
    if (speech_voices_.empty()) speech_voices_ = enumerate_speech_voices();
    SendMessageW(voice, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(prefs_.label(L"自动（按语种）", L"Auto (by language)")));
    int selected_voice = 0;
    for (size_t i = 0; i < speech_voices_.size(); ++i) {
        SendMessageW(voice, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(speech_voices_[i].c_str()));
        if (!prefs_.preferred_speech_voice.empty() && _wcsicmp(speech_voices_[i].c_str(), prefs_.preferred_speech_voice.c_str()) == 0)
            selected_voice = static_cast<int>(i + 1);
    }
    SendMessageW(voice, CB_SETCURSEL, selected_voice, 0);
    refresh_selection_options();
}

void Settings::build_footer() {
    column_ = Column::Footer;
    if (selected_tab_ == 2) build_recognition_test_status();
    else button(FooterFolderId, L"打开截图目录", L"Open screenshot folder", {0, 6, 186, 36});
    button(QuickTipsId, L"?", L"?", {-28, 7, -1, 35});
    if (header_.accessibility)
        header_.accessibility->SetHwndPropStr(GetDlgItem(hwnd_, QuickTipsId), msaa::client_id, CHILDID_SELF,
                                              msaa::name, prefs_.label(L"使用提示", L"Quick tips"));
    column_ = Column::Body;
}

void Settings::draw_shortcut_page(Painter& pen, int left, int right) {
    const auto& t = colors_;
    const float scale = dpi_ / 96.0f;
    const auto card = [&](int top, int bottom) {
        paint_surface_card(pen, {left, units(top), right, units(bottom)}, 11 * scale, t, scale);
    };
    const int extra = extra_page_height();
    card(16, 64 + extra);
    if (!canvas_shortcuts_page_) card(76 + extra, 120 + extra);
    if (sections_.empty()) return;
    card(sections_.front().top + extra - 30, sections_.back().bottom + extra + 6);
    for (const auto& item : sections_) {
        const int start = item.top + extra;
        if (item.top != sections_.front().top)
            pen.line({left + units(16), units(start - 30)}, {right - units(16), units(start - 30)}, t.divider);
        pen.text({left + units(18), units(start - 24)}, item.title, 12 * scale, t.accent, true);
        for (int top = item.top + item.stride; top < item.bottom; top += item.stride)
            pen.line({left + units(16), units(top + extra)}, {right - units(16), units(top + extra)}, t.divider);
    }
    constexpr std::array global_icons{
        Item::Crop, Item::Pin, Item::MatchWindow, Item::Undo, Item::Redo, Item::Pin, Item::Record, Item::Shelve,
        Item::Translate, Item::Text, Item::Ocr, Item::Translate, Item::LongShot, Item::Formula};
    constexpr std::array canvas_icons{
        Item::Copy, Item::Save, Item::Pin, Item::Ocr, Item::Translate, Item::LongShot, Item::Record, Item::Cancel,
        Item::Rectangle, Item::Arrow, Item::Pen, Item::Text, Item::Number, Item::Mosaic, Item::Blur, Item::Eraser,
        Item::Capsule, Item::Radius, Item::Watermark, Item::MatchWindow, Item::Color0, Item::Pointer, Item::MatchWindow,
        Item::Text, Item::Spotlight, Item::Crop, Item::Pointer};
    static_assert(global_icons.size() == default_hotkeys.size() && canvas_icons.size() == default_canvas_keys.size());
    const auto view = body_view();
    for (const auto& field : children_) {
        const int index = GetDlgCtrlID(field.window) - (canvas_shortcuts_page_ ? CanvasShortcutFirst : ShortcutFirst);
        const auto count = canvas_shortcuts_page_ ? canvas_icons.size() : global_icons.size();
        if (index < 0 || static_cast<size_t>(index) >= count) continue;
        const int y = units((field.bounds.top + field.bounds.bottom) / 2 + extra);
        if (y + units(14) <= offset_.y || y - units(14) >= offset_.y + view.height()) continue;
        const Point center{left + units(30), y};
        const Rect tile{center.x - units(14), y - units(14), center.x + units(14), y + units(14)};
        pen.round(tile, 7 * scale, t.control_bg);
        pen.round_border(tile, 7 * scale, t.border_hairline, 1);
        if (!canvas_shortcuts_page_ && index == static_cast<int>(Shortcut::Delay)) {
            pen.ring(center, 6.5f * scale, t.ink_secondary, 1.2f * scale);
            pen.line(center, {center.x, center.y - units(4)}, t.ink_primary, 1.25f * scale);
            pen.line(center, {center.x + units(3), center.y + units(2)}, t.ink_primary, 1.25f * scale);
        } else {
            draw_tool_icon(pen, canvas_shortcuts_page_ ? canvas_icons[index] : global_icons[index], center, dpi_, t.ink_primary);
        }
    }
}

void Settings::draw_page(ID2D1RenderTarget& target) {
    const auto& t = colors_;
    const float scale = dpi_ / 96.0f;
    const auto view = body_view();
    const int left = side_inset(), right = page_width() - left;
    target.SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    target.SetTransform(D2D1::Matrix3x2F::Identity());
    target.Clear(t.canvas_bg);
    Painter pen(target, graphics_);
    pen.fill({0, 0, view.right, view.top}, t.bar_bg);
    pen.fill({0, view.bottom, view.right, view.bottom + units(footer_height)}, t.bar_bg);
    pen.fill({0, view.top - 1, view.right, view.top}, t.border_hairline);
    pen.fill({0, view.bottom, view.right, view.bottom + 1}, t.border_hairline);
    if (selected_tab_ != 3 && view.width() > units(500)) {
        const int end = view.right - left - units(36);
        pen.centered({end - units(prefs_.chinese() ? 52 : 118), view.bottom, end, view.bottom + units(footer_height)},
                     prefs_.label(L"自动保存", L"Saves automatically"), 12 * scale, t.ink_muted);
    }
    target.PushAxisAlignedClip(box(view), D2D1_ANTIALIAS_MODE_ALIASED);
    target.SetTransform(D2D1::Matrix3x2F::Translation(-static_cast<float>(offset_.x), static_cast<float>(view.top - offset_.y)));
    const auto line = [&](int x, int end, int y) {
        if (!t.contrast) pen.fill({x, units(y), end, units(y) + 1}, t.divider);
    };
    if (selected_tab_ == 1) {
        draw_shortcut_page(pen, left, right);
    } else if (selected_tab_ == 3) {
        const int extra = extra_page_height();
        const int side_end = extra ? right : left + sidebar_width();
        const int detail = extra ? left : side_end + units(14);
        paint_surface_card(pen, {left, units(16), side_end, units(470)}, 11 * scale, t, scale);
        paint_surface_card(pen, {detail, units(16 + extra), right, units(512 + extra)}, 11 * scale, t, scale);
        pen.text({left + units(14), units(28)}, prefs_.label(L"服务列表", L"Services"), 12 * scale, t.ink_secondary, true);
        line(left + units(10), side_end - units(10), 58);
        line(left + units(10), side_end - units(10), 370);
        line(detail, right, 76 + extra);
        line(detail, right, 452 + extra);
    } else {
        for (const auto& section : sections_) {
            if (units(section.bottom) < offset_.y || units(section.top - 28) > offset_.y + view.height()) continue;
            pen.text({left + units(18), units(section.top - 24)}, section.title, 12 * scale, t.ink_secondary, true);
            paint_surface_card(pen, {left, units(section.top), right, units(section.bottom)}, 11 * scale, t, scale);
            for (int y = section.top + section.stride; y < section.bottom; y += section.stride)
                line(left + units(16), right - units(16), y);
        }
        if (selected_tab_ == 0 && !sections_.empty()) {
            if (!t.contrast) {
                for (const auto& field : children_) {
                    if (field.column != Column::NumberEdit) continue;
                    const auto bounds = field.bounds;
                    const Rect middle{right + units(bounds.left), units(bounds.top), right - units(44), units(bounds.bottom)};
                    pen.fill(middle, t.input_bg);
                    const auto ink = GetFocus() == field.window ? t.accent : t.border_hairline;
                    pen.fill({middle.left, middle.top, middle.right, middle.top + 1}, ink);
                    pen.fill({middle.left, middle.bottom - 1, middle.right, middle.bottom}, ink);
                }
            }
            for (int index = 0; index < 2; ++index) {
                const auto ink = integrations_[index] == Integration::On ? t.success :
                                 integrations_[index] == Integration::Conflict ? t.warning : t.ink_muted;
                const Point center{left + units(22), units(sections_[0].top + index * row_height + 22)};
                auto halo = ink;
                halo.a = 0.22f;
                pen.circle(center, 6 * scale, halo);
                pen.circle(center, 3.2f * scale, ink);
            }
        }
    }
    target.SetTransform(D2D1::Matrix3x2F::Identity());
    target.PopAxisAlignedClip();
}

} // namespace wsnip::win
