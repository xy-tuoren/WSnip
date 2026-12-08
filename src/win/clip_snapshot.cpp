#include "win/clip_editor.hpp"

#include <utility>

namespace wsnip::win {

int64_t ClipEditor::preview_source_time() const {
    const auto clip = edit_timeline_.ranges()[preview_segment_];
    const auto edited = edit_timeline_.edited_range(preview_segment_);
    return clip.start + std::clamp(playhead_ - edited.start, int64_t{0}, clip.duration() - 1);
}

void ClipEditor::snapshot_menu() {
    if (!ready_ || busy_ || closing_ || cropping_) return;
    pause();
    const auto menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, 1, prefs_.label(L"复制当前帧", L"Copy frame"));
    if (pin_frame_) AppendMenuW(menu, MF_STRING, 2, prefs_.label(L"贴到桌面", L"Pin frame to desktop"));
    RECT anchor{};
    GetWindowRect(controls_[Snapshot], &anchor);
    const auto choice = TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD | TPM_NONOTIFY,
                                      anchor.left, anchor.bottom, 0, window_, nullptr);
    DestroyMenu(menu);
    if (choice == 1) take_snapshot(FrameOutput::Copy);
    else if (choice == 2) take_snapshot(FrameOutput::Pin);
}

void ClipEditor::take_snapshot(FrameOutput action) {
    if (!ready_ || busy_ || closing_ || cropping_) return;
    const auto time = preview_source_time();
    feedback_ = nullptr;
    frame_action_ = action;
    busy_ = true;
    sync_output_controls();
    update();
    try {
        worker_ = std::jthread([this, time, crop = export_options_.crop](std::stop_token stop) {
            HRESULT status = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            if (SUCCEEDED(status)) {
                try { status = read_clip_frame(source_, format_, time, extracted_frame_, stop, crop); }
                catch (const std::bad_alloc&) { status = E_OUTOFMEMORY; }
                catch (...) { status = E_FAIL; }
                CoUninitialize();
            }
            PostMessageW(window_, snapshot_done, static_cast<WPARAM>(status), 0);
        });
    } catch (...) { snapshot_complete(E_FAIL); }
}

void ClipEditor::snapshot_complete(HRESULT result) {
    if (worker_.joinable()) worker_.join();
    const auto action = std::exchange(frame_action_, std::nullopt);
    auto frame = std::exchange(extracted_frame_, {});
    busy_ = false;
    sync_output_controls();
    if (close_after_work_) { close(); return; }
    if (!action) return;
    if (FAILED(result) || frame.empty()) {
        update();
        MessageBoxW(window_, prefs_.label(L"无法读取当前帧。", L"Couldn't read the current frame."), L"WSnip", MB_OK | MB_ICONWARNING);
    } else if (*action == FrameOutput::Copy) {
        if (copy_image(window_, frame)) {
            feedback_ = prefs_.label(L"已复制当前帧", L"Frame copied");
            update();
        } else {
            update();
            MessageBoxW(window_, prefs_.label(L"无法复制当前帧。", L"Couldn't copy the current frame."), L"WSnip", MB_OK | MB_ICONWARNING);
        }
    } else {
        update();
        pin_frame_(std::move(frame));
    }
}

} // namespace wsnip::win
