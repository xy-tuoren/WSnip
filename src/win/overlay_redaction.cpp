#include "win/overlay.hpp"

namespace wsnip::win {

void Overlay::start_redaction() {
    if (ended_ || drag_ != Drag::None || !mask_tool(tools_.style_tool())) return;
    if (tools_.redacting) {
        cancel_redaction();
        return;
    }
    if (selection_.width() < 16 || selection_.height() < 16) {
        set_redaction_status(prefs_.label(L"请框选至少 16 × 16 像素", L"Select at least 16 × 16 pixels."));
        return;
    }
    if (redaction_worker_.joinable()) {
        set_redaction_status(prefs_.label(L"正在取消上一次扫描", L"Finishing cancellation…"));
        return;
    }

    end_text(true);
    redaction_selection_ = selection_;
    redaction_tool_ = tools_.style_tool();
    redaction_color_ = tools_.selected_color | 0xff000000u;
    redaction_size_ = mark_size(redaction_tool_, tools_.thickness);
    const auto language = prefs_.ocr_language;
    const auto window = hwnd_;
    try {
        redaction_worker_ = std::jthread([this, area = selection_, language, window](std::stop_token stop) {
            try {
                const std::wstring_view tag = language == OcrLanguage::Chinese ? L"zh-Hans"
                                            : language == OcrLanguage::English ? L"en-US" : L"";
                redaction_result_ = scan_sensitive_text(*frozen_, area, stop, tag);
            } catch (...) {
                redaction_result_ = {};
            }
            PostMessageW(window, redaction_done, 0, 0);
        });
    } catch (...) {
        set_redaction_status(prefs_.label(L"无法开始扫描", L"Could not start the scan."));
        return;
    }
    tools_.redacting = true;
    if (tools_.focus == Item::Redact) announce_focus();
    set_redaction_status(prefs_.label(L"正在离线扫描敏感信息…", L"Scanning for sensitive text offline…"));
}

void Overlay::cancel_redaction() {
    redaction_worker_.request_stop();
    tools_.redacting = false;
    if (tools_.focus == Item::Redact) announce_focus();
    set_redaction_status({});
}

void Overlay::complete_redaction() {
    if (!redaction_worker_.joinable()) return;
    redaction_worker_.join();
    const bool current = tools_.redacting && !ended_ && selection_ == redaction_selection_;
    auto result = std::move(redaction_result_);
    tools_.redacting = false;
    if (tools_.focus == Item::Redact) announce_focus();
    if (!current) return;

    switch (result.status) {
    case OcrStatus::Unavailable:
        set_redaction_status(prefs_.label(L"请安装对应的 Windows 识字语言包", L"Install the Windows OCR language pack."));
        return;
    case OcrStatus::InputTooLarge:
        set_redaction_status(prefs_.label(L"选区过大，请缩小选区", L"Choose a smaller region."));
        return;
    case OcrStatus::Canceled: set_redaction_status({}); return;
    case OcrStatus::Failed:
        set_redaction_status(prefs_.label(L"离线扫描失败", L"Offline scan failed."));
        return;
    case OcrStatus::Complete: break;
    }
    if (result.boxes.empty()) {
        set_redaction_status(prefs_.label(L"未检测到敏感信息，请核对选区", L"No matches found. Check the selection."));
        return;
    }

    std::vector<Mark> masks;
    masks.reserve(result.boxes.size());
    for (const auto box : result.boxes) {
        Mark mark;
        mark.tool = redaction_tool_;
        if (redaction_tool_ == Tool::SolidRedaction) mark.color = redaction_color_;
        mark.from = {box.left, box.top};
        mark.to = {box.right, box.bottom};
        mark.size = redaction_size_;
        masks.push_back(std::move(mark));
    }
    const auto count = document_.marks().size();
    document_.push_batch(std::move(masks));
    if (regular_capture() && document_.marks().size() > count) remember_tool(redaction_tool_);
    annotation_changed();
    set_redaction_status(std::to_wstring(result.boxes.size()) + prefs_.label(L" 处已遮盖，请核对 · Ctrl+Z 撤销",
                                                                           L" masked. Review the result · Ctrl+Z to undo"));
}

} // namespace wsnip::win
