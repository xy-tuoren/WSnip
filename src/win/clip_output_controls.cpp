#include "win/clip_editor.hpp"

#include "win/selection_view.hpp"

namespace wsnip::win {
namespace {
constexpr std::array speed_labels{L"0.5×", L"1×", L"1.5×", L"2×"};
}

bool ClipEditor::output_controls() {
    constexpr DWORD label = SS_CENTERIMAGE | SS_NOPREFIX;
    constexpr DWORD list = WS_TABSTOP | CBS_DROPDOWNLIST;
    if (!make_control(FormatLabel, L"STATIC", prefs_.label(L"导出格式", L"Format"), label) ||
        !make_control(OutputFormat, L"COMBOBOX", L"", list) ||
        !make_control(QualityLabel, L"STATIC", prefs_.label(L"GIF 画质", L"GIF quality"), label) ||
        !make_control(GifQuality, L"COMBOBOX", L"", list) ||
        !make_control(SpeedLabel, L"STATIC", prefs_.label(L"倍速", L"Speed"), label) ||
        !make_control(Speed, L"COMBOBOX", L"", list) ||
        !make_control(Mute, L"BUTTON", prefs_.label(L"静音", L"Mute audio"), WS_TABSTOP | BS_AUTOCHECKBOX | BS_PUSHLIKE)) return false;
    const auto add = [this](Control control, const wchar_t* text) {
        return SendMessageW(controls_[control], CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text)) >= 0;
    };
    if (!add(OutputFormat, L"MP4") || !add(OutputFormat, L"GIF")) return false;
    for (const auto* text : speed_labels) if (!add(Speed, text)) return false;
    if (format_ == RecordingFormat::Gif && !add(GifQuality, prefs_.label(L"原画质", L"Original"))) return false;
    return add(GifQuality, prefs_.label(L"轻巧 · 640 px", L"Small · 640 px")) &&
           add(GifQuality, prefs_.label(L"标准 · 960 px", L"Standard · 960 px")) &&
           add(GifQuality, prefs_.label(L"清晰 · 1280 px", L"Sharp · 1280 px"));
}

void ClipEditor::layout_output_controls(int top, int left) {
    const auto place = [&](Control id, int x, int width, int height) {
        SetWindowPos(controls_[id], nullptr, left + dip(x, dpi_), top, dip(width, dpi_), dip(height, dpi_),
                     SWP_NOACTIVATE | SWP_NOZORDER);
    };
    const bool gif = output_gif();
    const int extra = format_ == RecordingFormat::Mp4 ? 156 : 0;
    place(FormatLabel, 0, 64, 26);
    place(OutputFormat, 68, 76, 104);
    place(QualityLabel, extra, 66, 26);
    place(GifQuality, extra + 68, 140, 130);
    place(Mute, extra, 92, 26);
    const int speed_x = gif ? (extra + 220) : (extra + 108);
    place(SpeedLabel, speed_x, 42, 26);
    place(Speed, speed_x + 44, 74, 130);
}

bool ClipEditor::output_gif() const {
    return export_options_.output_format.value_or(format_) == RecordingFormat::Gif;
}

void ClipEditor::sync_output_controls() {
    const bool gif = output_gif();
    const bool source_mp4 = format_ == RecordingFormat::Mp4;
    const bool editable = ready_ && !busy_ && !cropping_;
    const auto show = [&](Control id, bool visible) {
        ShowWindow(controls_[id], visible && !cropping_ ? SW_SHOWNA : SW_HIDE);
    };
    for (auto id : {FormatLabel, OutputFormat}) show(id, source_mp4);
    for (auto id : {QualityLabel, GifQuality}) show(id, gif);
    for (auto id : {SpeedLabel, Speed}) show(id, true);
    show(Mute, source_mp4 && !gif);
    EnableWindow(controls_[OutputFormat], editable && source_mp4);
    EnableWindow(controls_[GifQuality], editable && gif);
    EnableWindow(controls_[Speed], editable);
    EnableWindow(controls_[Mute], editable && !gif && previews_.info && previews_.info->audio);
    SendMessageW(controls_[OutputFormat], CB_SETCURSEL, gif ? 1 : 0, 0);
    const auto quality = export_options_.gif_quality;
    const auto index = source_mp4 ? static_cast<int>(quality.value_or(ClipGifQuality::Balanced))
                                  : quality ? static_cast<int>(*quality) + 1 : 0;
    SendMessageW(controls_[GifQuality], CB_SETCURSEL, static_cast<WPARAM>(index), 0);
    SendMessageW(controls_[Speed], CB_SETCURSEL, static_cast<WPARAM>(export_options_.speed), 0);
    SendMessageW(controls_[Mute], BM_SETCHECK, export_options_.mute_audio ? BST_CHECKED : BST_UNCHECKED, 0);
    if (playback_) playback_->mute(export_options_.mute_audio || gif);
}

void ClipEditor::change_output(Control command) {
    if (!ready_ || busy_ || cropping_ || closing_) return;
    commit_gesture();
    auto prior = edit_point();
    if (command == OutputFormat) {
        if (format_ != RecordingFormat::Mp4) return;
        const auto index = SendMessageW(controls_[OutputFormat], CB_GETCURSEL, 0, 0);
        if (index == CB_ERR) return;
        export_options_.output_format = index == 1 ? std::optional{RecordingFormat::Gif} : std::nullopt;
        layout();
    } else if (command == GifQuality) {
        if (!output_gif()) return;
        auto index = SendMessageW(controls_[GifQuality], CB_GETCURSEL, 0, 0);
        if (index == CB_ERR) return;
        if (format_ == RecordingFormat::Gif) --index;
        export_options_.gif_quality = index >= 0 ? std::optional{static_cast<ClipGifQuality>(index)} : std::nullopt;
    } else if (command == Speed) {
        const auto index = SendMessageW(controls_[Speed], CB_GETCURSEL, 0, 0);
        if (index < 0 || static_cast<size_t>(index) >= speed_labels.size()) return;
        export_options_.speed = static_cast<ClipSpeed>(index);
        if (export_options_.speed == prior.output.speed) return;
        feedback_ = nullptr;
        if (playing_) {
            if (playback_) {
                if (!active_seek_) apply_playback_speed();
            } else {
                playback_start_ = playhead_;
                playback_tick_ = GetTickCount64();
            }
        }
    } else if (command == Mute && !output_gif() && previews_.info->audio) {
        export_options_.mute_audio = SendMessageW(controls_[Mute], BM_GETCHECK, 0, 0) == BST_CHECKED;
    }
    sync_output_controls();
    remember(std::move(prior));
}

bool ClipEditor::apply_playback_speed() {
    if (!playback_ || playback_->set_speed(export_options_.speed)) return true;
    pause();
    feedback_ = prefs_.label(L"无法以此倍速预览，仍可导出", L"Speed preview unavailable");
    update();
    return false;
}

} // namespace wsnip::win
