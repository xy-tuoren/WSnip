#include "win/overlay.hpp"
#include "win/barcode_actions.hpp"

#include <atomic>

namespace wsnip::win {
namespace {
constexpr UINT debounce_ms = 180;
constexpr UINT worker_poll_ms = 30;
std::atomic_flag decoder_busy;

Rect place_badge(Rect code, Rect work, int dpi, std::span<const Rect> blocked) {
    const int width = dip(96, dpi), height = dip(28, dpi), gap = dip(5, dpi);
    if (work.width() < width || work.height() < height) return {};
    const int center = code.left + (code.width() - width) / 2;
    for (int distance = 0; distance <= max_barcode_hits; ++distance) {
        for (const int top : {code.top - height - gap - distance * (height + gap), code.bottom + gap + distance * (height + gap)}) {
            if (top < work.top || top + height > work.bottom) continue;
            for (const int x : {center, code.left, code.right - width}) {
                const int left = std::clamp(x, work.left, work.right - width);
                const Rect frame{left, top, left + width, top + height};
                if (std::none_of(blocked.begin(), blocked.end(), [&](Rect obstacle) { return !intersect(frame, obstacle).empty(); }))
                    return frame;
            }
        }
    }
    return {};
}
} // namespace

struct Overlay::BarcodeJob {
    std::shared_ptr<const Image> source;
    Rect region;
    std::stop_source stop;
    std::atomic<bool> ready{};
    std::vector<BarcodeHit> hits;

    static void CALLBACK decode(PTP_CALLBACK_INSTANCE, void* context) noexcept {
        std::unique_ptr<std::shared_ptr<BarcodeJob>> owner(static_cast<std::shared_ptr<BarcodeJob>*>(context));
        auto& job = **owner;
        try { job.hits = read_barcodes(*job.source, job.region, job.stop.get_token()); }
        catch (...) { job.hits.clear(); }
        job.source.reset();
        job.ready.store(true, std::memory_order_release);
        decoder_busy.clear(std::memory_order_release);
    }
};

void Overlay::schedule_barcode_scan() {
    if (hwnd_ && !ended_ && !editing_pin_ && !embedded_ && !start_action_ && !selecting_region() &&
        selection_.width() >= 24 && selection_.height() >= 24) {
        if (SetTimer(hwnd_, barcode_scan_timer, debounce_ms, nullptr)) barcode_scan_after_ = GetTickCount64() + debounce_ms;
    }
}

void Overlay::clear_barcode_scan() {
    if (hwnd_) KillTimer(hwnd_, barcode_scan_timer);
    barcode_scan_after_ = 0;
    if (barcode_job_) {
        barcode_job_->stop.request_stop();
        barcode_job_.reset();
    }
    const bool had_codes = !barcodes_.empty();
    barcodes_.clear();
    dismissed_barcodes_.fill(false);
    std::erase_if(layout_.buttons, [](const ToolButton& b) { return is_barcode_item(b.item); });
    if (tools_.hover && is_barcode_item(*tools_.hover)) tools_.hover.reset();
    if (tools_.focus && is_barcode_item(*tools_.focus)) {
        tools_.focus.reset();
        if (hwnd_ && !ended_) announce_focus();
    }
    if (had_codes && hwnd_ && !ended_) announce_description();
}

void Overlay::advance_barcode_scan() {
    if (ended_ || selecting_region() || selection_.empty()) {
        clear_barcode_scan();
        return;
    }
    if (barcode_job_) {
        if (!barcode_job_->ready.load(std::memory_order_acquire)) return;
        KillTimer(hwnd_, barcode_scan_timer);
        if (barcode_job_->region == selection_) barcodes_ = std::move(barcode_job_->hits);
        barcode_job_.reset();
        if (barcodes_.empty()) return;
        refresh_layout();
        announce_description();
        invalidate(unite(selection_, ui_bounds()));
        return;
    }
    if (!barcode_scan_after_ || GetTickCount64() < barcode_scan_after_) return;
    auto job = std::make_shared<BarcodeJob>();
    job->source = frozen_;
    job->region = selection_;
    auto context = std::make_unique<std::shared_ptr<BarcodeJob>>(job);
    if (decoder_busy.test_and_set(std::memory_order_acquire)) return;
    auto* submitted = context.release();
    barcode_scan_after_ = 0;
    if (!TrySubmitThreadpoolCallback(BarcodeJob::decode, submitted, nullptr)) {
        context.reset(submitted);
        decoder_busy.clear(std::memory_order_release);
        KillTimer(hwnd_, barcode_scan_timer);
        return;
    }
    // The thread-pool callback takes the heap object. It holds the selected pixels until decode returns.
    barcode_job_ = std::move(job);
    SetTimer(hwnd_, barcode_scan_timer, worker_poll_ms, nullptr);
}

void Overlay::layout_barcodes() {
    if (barcodes_.empty() || selecting_region()) return;
    std::vector<Rect> blocked{layout_.main, layout_.style, layout_.side,
                             selection_label_bounds(selection_, available_, dpi(), false)};
    blocked.reserve(blocked.size() + 2 * barcodes_.size());
    for (size_t index = 0; index < barcodes_.size(); ++index)
        if (!dismissed_barcodes_[index]) blocked.push_back(barcodes_[index].bounds.inflated(3));
    for (size_t index = 0; index < barcodes_.size(); ++index) {
        if (dismissed_barcodes_[index]) continue;
        const auto& bounds = barcodes_[index].bounds;
        const auto center = global(handle_point(bounds, Handle::None));
        const auto work = intersect(frozen_->bounds(), local(work_area(center)));
        const auto scale = monitor_dpi(center);
        const auto badge = place_badge(bounds, work, scale, blocked);
        if (badge.empty()) continue;
        layout_.buttons.push_back({barcode_item(index), badge});
        blocked.push_back(badge.inflated(dip(3, scale)));
    }
}

std::wstring Overlay::barcode_label(Item item) const {
    const auto index = barcode_index(item);
    if (index >= barcodes_.size()) return {};
    std::wstring label = barcodes_[index].qr ? prefs_.label(L"二维码", L"QR code") : prefs_.label(L"条码", L"Barcode");
    if (barcodes_.size() > 1) label += L" " + std::to_wstring(index + 1);
    return label;
}

void Overlay::paint_barcodes(Painter& pen) const {
    for (const auto& [item, frame] : layout_.buttons) {
        if (!is_barcode_item(item)) continue;
        const auto& code = barcodes_[barcode_index(item)];
        const bool active = tools_.hover == item || tools_.focus == item;
        const auto scale = frame.height() / 28.0f;
        const float thickness = active ? 2.0f : 1.25f;
        auto box = code.bounds.inflated(static_cast<int>(2 * scale));
        // Linear codes can report a nearly flat quadrilateral. Keep the target visible.
        if (box.height() < 6 * scale) box = box.inflated(static_cast<int>(3 * scale));
        pen.round_border(box, 4 * scale, palette_.blue, thickness * scale);
        pen.round(frame.offset(0, static_cast<int>(2 * scale)), 6 * scale, color(0x4c000000));
        pen.round(frame, 6 * scale, active ? palette_.hover : palette_.panel);
        pen.round_border(frame, 6 * scale, tools_.focus == item ? palette_.blue : palette_.edge, thickness * scale);
        pen.centered(frame, barcode_label(item) + L"  …", 11.5f * scale, palette_.ink, true);
    }
}

void Overlay::show_barcode_menu(Item item) {
    const auto index = barcode_index(item);
    const auto frame = layout_.frame(item);
    if (index >= barcodes_.size() || frame.empty() || dismissed_barcodes_[index]) return;
    const auto selected = selection_;
    const auto owner = hwnd_;
    const auto is_current = [owner, identity = reinterpret_cast<LONG_PTR>(this)] {
        return GetWindowLongPtrW(owner, GWLP_USERDATA) == identity;
    };
    const auto choice = choose_barcode_action(owner, global({frame.left, frame.bottom}),
        std::span<const BarcodeHit>{barcodes_}.subspan(index, 1), prefs_.chinese(), true);
    if (!is_current() || ended_ || selected != selection_ || index >= barcodes_.size()) return;
    if (choice.command == BarcodeCommand::Copy) {
        const auto copied = run_barcode_action(owner, choice);
        if (!is_current() || ended_) return;
        if (!tools_.redacting) set_redaction_status(copied ? prefs_.label(L"已复制码内容", L"Code copied")
                                                         : prefs_.label(L"无法写入剪贴板", L"Could not write to clipboard"));
    } else if (choice.command == BarcodeCommand::Open) {
        const auto opened = run_barcode_action(owner, choice);
        if (!is_current() || ended_) return;
        if (opened) finish({});
        else if (!tools_.redacting) set_redaction_status(prefs_.label(L"无法打开链接", L"Could not open link"));
    } else if (choice.command == BarcodeCommand::Dismiss) {
        const auto old = ui_bounds();
        dismissed_barcodes_[index] = true;
        if (tools_.hover == item) tools_.hover.reset();
        if (tools_.focus == item) { tools_.focus.reset(); announce_focus(); }
        refresh_layout();
        announce_description();
        invalidate(unite(selection_, unite(old, ui_bounds())));
    }
}

} // namespace wsnip::win
