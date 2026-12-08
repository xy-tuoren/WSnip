#include "win/clip_editor.hpp"

#include "win/selection_view.hpp"

namespace wsnip::win {

bool ClipEditor::output_controls() {
    constexpr DWORD label = SS_CENTERIMAGE | SS_NOPREFIX;
    constexpr DWORD list = WS_TABSTOP | CBS_DROPDOWNLIST;
    if (!make_control(FormatLabel, L"STATIC", prefs_.label(L"导出格式", L"Format"), label) ||
        !make_control(OutputFormat, L"COMBOBOX", L"", list) ||
        !make_control(QualityLabel, L"STATIC", prefs_.label(L"GIF 画质", L"GIF quality"), label) ||
        !make_control(GifQuality, L"COMBOBOX", L"", list) ||
        !make_control(Mute, L"BUTTON", prefs_.label(L"静音", L"Mute audio"), WS_TABSTOP | BS_AUTOCHECKBOX | BS_PUSHLIKE)) return false;
    const auto add = [this](Control control, const wchar_t* text) {
        return SendMessageW(controls_[control], CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text)) >= 0;
    };
    if (!add(OutputFormat, L"MP4") || !add(OutputFormat, L"GIF")) return false;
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
    const int extra = format_ == RecordingFormat::Mp4 ? 150 : 0;
    place(FormatLabel, 0, 54, 26);
    place(OutputFormat, 58, 78, 104);
    place(QualityLabel, extra, 76, 26);
    place(GifQuality, extra + 79, 130, 130);
    place(Mute, extra, 89, 26);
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
    show(Mute, source_mp4 && !gif);
    EnableWindow(controls_[OutputFormat], editable && source_mp4);
    EnableWindow(controls_[GifQuality], editable && gif);
    EnableWindow(controls_[Mute], editable && !gif && previews_.info && previews_.info->audio);
    SendMessageW(controls_[OutputFormat], CB_SETCURSEL, gif ? 1 : 0, 0);
    const auto quality = export_options_.gif_quality;
    const auto index = source_mp4 ? static_cast<int>(quality.value_or(ClipGifQuality::Balanced))
                                  : quality ? static_cast<int>(*quality) + 1 : 0;
    SendMessageW(controls_[GifQuality], CB_SETCURSEL, static_cast<WPARAM>(index), 0);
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
    } else if (command == GifQuality) {
        if (!output_gif()) return;
        auto index = SendMessageW(controls_[GifQuality], CB_GETCURSEL, 0, 0);
        if (index == CB_ERR) return;
        if (format_ == RecordingFormat::Gif) --index;
        export_options_.gif_quality = index >= 0 ? std::optional{static_cast<ClipGifQuality>(index)} : std::nullopt;
    } else if (command == Mute && !output_gif() && previews_.info->audio) {
        export_options_.mute_audio = SendMessageW(controls_[Mute], BM_GETCHECK, 0, 0) == BST_CHECKED;
    }
    sync_output_controls();
    remember(std::move(prior));
}

} // namespace wsnip::win
