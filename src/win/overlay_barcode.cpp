#include "win/overlay.hpp"

#include <atomic>

namespace wsnip::win {
namespace {
constexpr UINT debounce_ms = 180;
constexpr UINT worker_poll_ms = 30;
std::atomic_flag decoder_busy;

Rect place_badge(Rect code, Rect work, int width, int height, int gap, std::span<const Rect> blocked) {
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
    std::vector<BarcodeBadge> badges;

    static void CALLBACK decode(PTP_CALLBACK_INSTANCE, void* context) noexcept {
        std::unique_ptr<std::shared_ptr<BarcodeJob>> owner(static_cast<std::shared_ptr<BarcodeJob>*>(context));
        auto& job = **owner;
        try {
            for (auto& hit : read_barcodes(*job.source, job.region, job.stop.get_token())) {
                auto payload = parse_barcode_payload(hit.payload);
                if (!payload.raw.empty()) job.badges.push_back({std::move(hit), std::move(payload)});
            }
        } catch (...) { job.badges.clear(); }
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
        if (barcode_job_->region == selection_) barcodes_ = std::move(barcode_job_->badges);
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

bool Overlay::dragging_mask() const {
    return (drag_ == Drag::Draw || drag_ == Drag::ResizeMark || drag_ == Drag::MoveMark) &&
           mask_tool(tools_.style_tool());
}

bool Overlay::has_barcode_actions() const {
    return !barcodes_.empty() && std::any_of(layout_.buttons.begin(), layout_.buttons.end(),
        [](const ToolButton& button) { return is_barcode_item(button.item); });
}

void Overlay::layout_barcodes() {
    if (barcodes_.empty() || selecting_region() || dragging_mask()) return;
    std::vector<Rect> blocked{layout_.main, layout_.style, layout_.side,
                             selection_label_bounds(selection_, available_, dpi(), false)};
    blocked.reserve(blocked.size() + 2 * barcodes_.size());
    // Decoding uses the frozen image. Never offer its original payload under
    // a mask, including when a late scan arrives after the mark was drawn.
    // Keep explicit dismissals separate so undoing a mask restores only its codes.
    std::array<bool, max_barcode_hits> visible{};
    for (size_t index = 0; index < barcodes_.size(); ++index) {
        const auto& code = barcodes_[index];
        if (code.dismissed || std::any_of(document_.marks().begin(), document_.marks().end(), [&](const auto& mark) {
                return mask_tool(mark->tool) && !intersect(mark->bounds(), code.hit.bounds).empty();
            })) continue;
        visible[index] = true;
        blocked.push_back(code.hit.bounds.inflated(3));
    }
    for (size_t index = 0; index < barcodes_.size(); ++index) {
        const auto& code = barcodes_[index];
        if (!visible[index]) continue;
        const auto& bounds = code.hit.bounds;
        const auto center = global(handle_point(bounds, Handle::None));
        const auto work = intersect(frozen_->bounds(), local(work_area(center)));
        const auto scale = monitor_dpi(center);
        const int button_width = dip(28, scale);
        const bool has_copy = !code.payload.link.empty();
        const int actions_width = button_width * (has_copy ? 2 : 1);
        const int width = std::min(work.width(), dip(120, scale) + actions_width);
        if (width < dip(68, scale) + actions_width) continue;
        const auto badge = place_badge(bounds, work, width, button_width, dip(5, scale), blocked);
        if (badge.empty()) continue;
        const int split = badge.right - actions_width;
        layout_.buttons.push_back({barcode_item(index, BarcodeButton::Primary), {badge.left, badge.top, split, badge.bottom}});
        if (has_copy) layout_.buttons.push_back({barcode_item(index, BarcodeButton::Copy), {split, badge.top, split + button_width, badge.bottom}});
        layout_.buttons.push_back({barcode_item(index, BarcodeButton::Dismiss),
                                   {badge.right - button_width, badge.top, badge.right, badge.bottom}});
        blocked.push_back(badge.inflated(dip(3, scale)));
    }
}

std::wstring Overlay::barcode_label(Item item) const {
    const auto index = barcode_index(item);
    if (index >= barcodes_.size()) return {};
    const auto& code = barcodes_[index];
    std::wstring label;
    if (barcode_button(item) == BarcodeButton::Dismiss) label = prefs_.label(L"隐藏码提示", L"Hide code");
    else if (barcode_button(item) == BarcodeButton::Primary && !code.payload.link.empty())
        label = barcode_open_label(code.payload, prefs_.chinese());
    else label = barcode_copy_label(code.payload, prefs_.chinese());
    if (!code.payload.preview.empty()) label += L" · " + code.payload.preview;
    return label;
}

void Overlay::paint_barcodes(Painter& pen) const {
    for (size_t index = 0; index < barcodes_.size(); ++index) {
        const auto primary = barcode_item(index, BarcodeButton::Primary);
        const auto frame = layout_.frame(primary);
        if (frame.empty()) continue;
        const auto& code = barcodes_[index];
        const auto copy = barcode_item(index, BarcodeButton::Copy);
        const auto dismiss = barcode_item(index, BarcodeButton::Dismiss);
        const auto group = unite(frame, layout_.frame(dismiss));
        const auto scale = frame.height() / 28.0f;
        const float thickness = 1.25f * scale;
        const auto active = [index](std::optional<Item> item) { return item && is_barcode_item(*item) && barcode_index(*item) == index; };
        auto box = code.hit.bounds.inflated(static_cast<int>(2 * scale));
        // Linear codes can report a nearly flat quadrilateral. Keep the target visible.
        if (box.height() < 6 * scale) box = box.inflated(static_cast<int>(3 * scale));
        if (palette_.contrast) pen.round_border(box, 4 * scale, palette_.panel, 4 * scale);
        pen.round_border(box, 4 * scale, palette_.contrast ? palette_.ink : palette_.blue,
                         active(tools_.hover) || active(tools_.focus) ? 2 * scale : thickness);
        pen.round(group.offset(0, static_cast<int>(2 * scale)), 6 * scale, color(0x4c000000));
        pen.round(group, 6 * scale, palette_.panel);
        pen.round_border(group, 6 * scale, palette_.edge, thickness);
        for (const auto item : {primary, copy, dismiss}) {
            const auto slot = layout_.frame(item);
            if (slot.empty()) continue;
            const auto inset = slot.inflated(-static_cast<int>(2 * scale));
            if (tools_.hover == item) {
                if (palette_.contrast) pen.round_border(inset, 5 * scale, palette_.ink, scale);
                else pen.round(inset, 5 * scale, palette_.hover);
            }
            if (tools_.focus == item)
                pen.round_border(palette_.contrast ? slot.inflated(-1) : inset, 5 * scale,
                                 palette_.contrast ? palette_.ink : palette_.blue, 1.5f * scale);
            if (item == primary) continue;
            const auto center = handle_point(slot, Handle::None);
            const int glyph = std::max(1, static_cast<int>(4 * scale));
            if (item == copy) {
                const Rect sheet{center.x - glyph, center.y - glyph, center.x + glyph, center.y + glyph};
                const int offset = std::max(1, static_cast<int>(2 * scale));
                pen.round_border(sheet.offset(offset, -offset), scale, palette_.ink, thickness);
                pen.round(sheet, scale, tools_.hover == item ? palette_.hover : palette_.panel);
                pen.round_border(sheet, scale, palette_.ink, thickness);
            } else {
                pen.line({center.x - glyph, center.y - glyph}, {center.x + glyph, center.y + glyph}, palette_.ink, thickness);
                pen.line({center.x + glyph, center.y - glyph}, {center.x - glyph, center.y + glyph}, palette_.ink, thickness);
            }
        }
        const auto caption = code.payload.preview.empty() ?
            (code.hit.qr ? prefs_.label(L"二维码", L"QR code") : prefs_.label(L"条码", L"Barcode")) : code.payload.preview;
        const int padding = static_cast<int>(8 * scale);
        int text_width = frame.width() - 2 * padding;
        if (!code.payload.link.empty()) {
            const int glyph = std::max(1, static_cast<int>(4 * scale));
            const Point corner{frame.right - padding, handle_point(frame, Handle::None).y - glyph};
            pen.line({corner.x - 2 * glyph, corner.y + 2 * glyph}, corner, palette_.ink, thickness);
            pen.line({corner.x - glyph, corner.y}, corner, palette_.ink, thickness);
            pen.line(corner, {corner.x, corner.y + glyph}, palette_.ink, thickness);
            text_width -= 3 * glyph;
        }
        const auto text = pen.graphics().layout(caption, 11.5f * scale, true,
                                                static_cast<float>(text_width), static_cast<float>(frame.height()));
        if (!text) continue;
        text->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        ComPtr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(pen.graphics().type->CreateEllipsisTrimmingSign(text.Get(), &ellipsis)))
            text->SetTrimming(&trimming, ellipsis.Get());
        pen.target().DrawTextLayout(D2D1::Point2F(static_cast<float>(frame.left + padding), static_cast<float>(frame.top)),
                                   text.Get(), pen.brush(palette_.ink), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
}

void Overlay::activate_barcode(Item item) {
    const auto index = barcode_index(item);
    if (index >= barcodes_.size() || layout_.frame(item).empty() || barcodes_[index].dismissed) return;
    const auto& payload = barcodes_[index].payload;
    if (barcode_button(item) == BarcodeButton::Dismiss) apply_barcode_choice({BarcodeCommand::Dismiss, index, {}});
    else if (barcode_button(item) == BarcodeButton::Primary && !payload.link.empty())
        apply_barcode_choice({BarcodeCommand::Open, index, payload.link});
    else apply_barcode_choice({BarcodeCommand::Copy, index, payload.primary_copy});
}

void Overlay::show_barcode_menu(Item item) {
    const auto index = barcode_index(item);
    const auto frame = layout_.frame(item);
    if (index >= barcodes_.size() || frame.empty() || barcodes_[index].dismissed) return;
    const auto selected = selection_;
    const auto owner = hwnd_;
    auto choice = choose_barcode_action(owner, global({frame.left, frame.bottom}),
        std::span(&barcodes_[index].hit, 1), prefs_.chinese(), true);
    if (GetWindowLongPtrW(owner, GWLP_USERDATA) != reinterpret_cast<LONG_PTR>(this) || ended_ || selected != selection_) return;
    choice.index = index;
    apply_barcode_choice(choice);
}

void Overlay::apply_barcode_choice(const BarcodeChoice& choice) {
    const auto index = choice.index;
    if (index >= barcodes_.size() || barcodes_[index].dismissed ||
        layout_.frame(barcode_item(index, BarcodeButton::Primary)).empty()) return;
    if (choice.command == BarcodeCommand::Dismiss) {
        const auto same_code = [index](std::optional<Item> item) {
            return item && is_barcode_item(*item) && barcode_index(*item) == index;
        };
        barcodes_[index].dismissed = true;
        if (same_code(tools_.hover)) tools_.hover.reset();
        if (same_code(tools_.focus)) { tools_.focus.reset(); announce_focus(); }
        refresh_layout();
        announce_description();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    if (choice.command == BarcodeCommand::None) return;
    const auto owner = hwnd_;
    const auto done = run_barcode_action(owner, choice);
    if (GetWindowLongPtrW(owner, GWLP_USERDATA) != reinterpret_cast<LONG_PTR>(this) || ended_) return;
    if (choice.command == BarcodeCommand::Open) {
        if (done) finish({});
        else if (!tools_.redacting) set_redaction_status(prefs_.label(L"无法打开链接", L"Could not open link"));
    } else if (!tools_.redacting) {
        set_redaction_status(done ? prefs_.label(L"已复制码内容", L"Code copied")
                                   : prefs_.label(L"无法写入剪贴板", L"Could not write to clipboard"));
    }
}

} // namespace wsnip::win
