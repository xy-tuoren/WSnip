#include "win/clip_editor.hpp"
#include "win/msaa_properties.hpp"

#include "core/clip_crop.hpp"
#include "win/selection_view.hpp"

#include <windowsx.h>

namespace wsnip::win {
namespace {
constexpr std::array<Point, 4> aspects{{{0, 0}, {16, 9}, {4, 3}, {1, 1}}};

Rect client_rect(HWND window) {
    RECT area{};
    GetClientRect(window, &area);
    return rect(area);
}

Rect projected(Rect pixels, Rect media, Point source) {
    const int left = std::min(media.right - 1, media.left + MulDiv(pixels.left, media.width(), source.x));
    const int top = std::min(media.bottom - 1, media.top + MulDiv(pixels.top, media.height(), source.y));
    const int right = media.left + MulDiv(pixels.right, media.width(), source.x);
    const int bottom = media.top + MulDiv(pixels.bottom, media.height(), source.y);
    return {left, top, std::max(left + 1, right), std::max(top + 1, bottom)};
}

Point source_point(Point mouse, Rect media, Point source) {
    return {MulDiv(mouse.x - media.left, source.x, media.width()),
            MulDiv(mouse.y - media.top, source.y, media.height())};
}

MFVideoNormalizedRect normalized(Rect crop, Point source) {
    const auto width = static_cast<float>(source.x), height = static_cast<float>(source.y);
    return {static_cast<float>(crop.left) / width, static_cast<float>(crop.top) / height,
            static_cast<float>(crop.right) / width, static_cast<float>(crop.bottom) / height};
}

LPCWSTR cursor_for(Handle handle, bool inside) {
    switch (handle) {
    case Handle::NW: case Handle::SE: return IDC_SIZENWSE;
    case Handle::NE: case Handle::SW: return IDC_SIZENESW;
    case Handle::W: case Handle::E: return IDC_SIZEWE;
    case Handle::N: case Handle::S: return IDC_SIZENS;
    default: return inside ? IDC_SIZEALL : IDC_CROSS;
    }
}
} // namespace

Rect ClipEditor::crop_media_rect() const {
    if (!previews_.info) return {};
    return aspect_fit_rect(client_rect(viewport_).inflated(-dip(12, dpi_)), previews_.info->size);
}

void ClipEditor::resize_preview() {
    if (!viewport_) return;
    const auto inset = theme_.contrast ? 0 : dip(2, dpi_);
    const auto area = client_rect(viewport_).inflated(-inset);
    if (playback_viewport_) {
        const bool visible = playback_ && can_play_ && previews_.info && !cropping_;
        if (visible) {
            const auto source = previews_.info->size;
            const auto size = export_options_.crop ? Point{export_options_.crop->width(), export_options_.crop->height()} : source;
            const auto fit = aspect_fit_rect(area, size);
            const auto region = normalized(export_options_.crop.value_or(Rect{0, 0, source.x, source.y}), source);
            SetWindowPos(playback_viewport_, nullptr, fit.left, fit.top,
                         std::max(1, fit.width()), std::max(1, fit.height()),
                         SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW);
            playback_->resize({0, 0, std::max(1, fit.width()), std::max(1, fit.height())},
                              export_options_.crop ? &region : nullptr);
            displayed_frame_.Reset();
            frame_surface_.reset();
        } else ShowWindow(playback_viewport_, SW_HIDE);
    }
    InvalidateRect(viewport_, nullptr, FALSE);
}

void ClipEditor::paint_frame() {
    const float scale = dpi_ / 96.0f;
    const auto area = client_rect(viewport_);
    const auto paint_stage_backdrop = [&](ID2D1RenderTarget& target) {
        if (theme_.contrast) {
            target.Clear(color(0xff090b10u));
            return;
        }
        target.Clear(theme_.canvas_bg);
        Painter stage_pen(target, graphics_);
        const Rect stage = area.inflated(-1);
        const float cr = 8.0f * scale;
        stage_pen.round(stage, cr, theme_.dark ? color(0xff0b0d12u) : color(0xff141822u));
        stage_pen.round_border(stage, cr, theme_.border_hairline, std::max(1.0f, 1.0f * scale));
    };
    if (playback_viewport_ && (GetWindowLongPtrW(playback_viewport_, GWL_STYLE) & WS_VISIBLE)) {
        // Fill letterbox margins inside the rounded darkroom stage around the aspect-fitted video child window.
        if (frame_surface_.open(graphics_, viewport_, {}, false)) {
            auto& target = *frame_surface_.target.Get();
            target.BeginDraw();
            paint_stage_backdrop(target);
            if (FAILED(target.EndDraw())) frame_surface_.reset();
        }
        return;
    }
    const auto* previous_target = frame_surface_.target.Get();
    if (!frame_surface_.open(graphics_, viewport_, {}, false)) return;
    auto& target = *frame_surface_.target.Get();
    if (&target != previous_target) displayed_frame_.Reset();
    if (!displayed_frame_ && previews_.frame) displayed_frame_ = make_bitmap(target, *previews_.frame);
    target.BeginDraw();
    paint_stage_backdrop(target);
    if (previews_.info) {
        const auto original = previews_.info->size;
        const auto full = Rect{0, 0, original.x, original.y};
        const auto source = cropping_ ? full : export_options_.crop.value_or(full);
        const auto view = cropping_ ? crop_media_rect() : aspect_fit_rect(area, {source.width(), source.height()});
        if (displayed_frame_ && !view.empty()) {
            const auto crop = normalized(source, original);
            const auto scaled = displayed_frame_->GetSize();
            const auto sample = D2D1::RectF(crop.left * scaled.width, crop.top * scaled.height,
                                           crop.right * scaled.width, crop.bottom * scaled.height);
            const auto dest = box(view);
            target.DrawBitmap(displayed_frame_.Get(), &dest, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, &sample);
        }
        if (cropping_ && !view.empty()) {
            Painter pen(target, graphics_);
            const auto frame = projected(crop_draft_, view, original);
            const auto shade = color(0x99000000);
            pen.fill({view.left, view.top, view.right, frame.top}, shade);
            pen.fill({view.left, frame.bottom, view.right, view.bottom}, shade);
            pen.fill({view.left, frame.top, frame.left, frame.bottom}, shade);
            pen.fill({frame.right, frame.top, view.right, frame.bottom}, shade);
            pen.border(frame, color(0xff101010), 3.0f * dpi_ / 96.0f);
            pen.border(frame, palette_.blue, 1.6f * dpi_ / 96.0f);
            // Subtle rule-of-thirds composition guides inside the active crop frame.
            const auto guide = color(0x55ffffff);
            const float gw = std::max(1.0f, 1.0f * dpi_ / 96.0f);
            for (int i = 1; i <= 2; ++i) {
                const int gx = frame.left + frame.width() * i / 3;
                const int gy = frame.top + frame.height() * i / 3;
                pen.line({gx, frame.top}, {gx, frame.bottom}, guide, gw);
                pen.line({frame.left, gy}, {frame.right, gy}, guide, gw);
            }
            for (const auto handle : handles) {
                const auto center = handle_point(frame, handle);
                pen.circle(center, 4.3f * dpi_ / 96.0f, color(0xffffffff));
                pen.circle(center, 2.7f * dpi_ / 96.0f, palette_.blue);
            }
            if (GetFocus() == viewport_) pen.border(area.inflated(-dip(2, dpi_)), palette_.blue, 1.5f * dpi_ / 96.0f);
        }
    }
    if (FAILED(target.EndDraw())) { displayed_frame_.Reset(); frame_surface_.reset(); }
}

void ClipEditor::set_crop_accessibility(bool enabled) {
    // Dynamic MSAA properties label the focusable viewport without hiding
    // the standard accessibility of the neighboring native buttons.
    ComPtr<IAccPropServices> properties;
    if (FAILED(msaa::create(properties.GetAddressOf()))) return;
    if (enabled) {
        properties->SetHwndPropStr(viewport_, msaa::client_id, CHILDID_SELF, msaa::name, prefs_.label(L"画面裁剪选区", L"Video crop selection"));
        properties->SetHwndPropStr(viewport_, msaa::client_id, CHILDID_SELF, msaa::description, prefs_.label(
            L"方向键移动。按住 Shift 再按方向键调整大小。回车确认，Esc 取消。",
            L"Arrow keys move the selection. Shift and arrows resize it. Enter applies and Escape cancels."));
    } else {
        constexpr std::array keys{msaa::name, msaa::description};
        properties->ClearHwndProps(viewport_, msaa::client_id, CHILDID_SELF, keys.data(), static_cast<int>(keys.size()));
    }
}

void ClipEditor::show_crop_controls() {
    for (auto id : {Undo, Redo, Split, Delete, Crop, Snapshot}) ShowWindow(controls_[id], cropping_ ? SW_HIDE : SW_SHOWNA);
    for (int id = CropFree; id <= CropApply; ++id) ShowWindow(controls_[id], cropping_ ? SW_SHOWNA : SW_HIDE);
}

void ClipEditor::update_crop_status() {
    const auto caption = std::to_wstring(crop_draft_.width()) + L" × " + std::to_wstring(crop_draft_.height()) + prefs_.label(
        L" 像素   ·   方向键移动   ·   Shift + 方向键缩放", L" px   ·   Arrows move   ·   Shift + arrows resize");
    SetWindowTextW(controls_[Status], caption.c_str());
}

void ClipEditor::set_crop_draft(Rect draft) {
    if (draft.empty() || draft == crop_draft_) return;
    crop_draft_ = draft;
    update_crop_status();
    InvalidateRect(viewport_, nullptr, FALSE);
}

void ClipEditor::crop_action(Control command) {
    if (!ready_ || busy_ || !previews_.info) return;
    const auto size = previews_.info->size;
    const bool even = format_ == RecordingFormat::Mp4;
    const auto full = centered_clip_crop(size, {}, even);
    if (command == Crop && !cropping_ && !full.empty()) {
        if (GetCapture() == window_) ReleaseCapture();
        commit_gesture();
        pause();
        cropping_ = true;
        crop_draft_ = export_options_.crop.value_or(full);
        crop_aspect_ = {};
        for (int id = CropFree; id <= CropSquare; ++id) {
            const auto preset = aspects[static_cast<size_t>(id - CropFree)];
            EnableWindow(controls_[id], !centered_clip_crop(size, preset, even).empty());
        }
        CheckRadioButton(window_, GetDlgCtrlID(controls_[CropFree]), GetDlgCtrlID(controls_[CropSquare]),
                         GetDlgCtrlID(controls_[CropFree]));
        SetWindowLongPtrW(viewport_, GWL_STYLE, GetWindowLongPtrW(viewport_, GWL_STYLE) | WS_TABSTOP);
        set_crop_accessibility(true);
        preview_worker_.request(preview_source_time());
        show_crop_controls();
        SetFocus(viewport_);
        sync_output_controls();
        layout();
        update();
    } else if (cropping_ && (command == CropApply || command == CropCancel)) {
        if (GetCapture() == viewport_) ReleaseCapture();
        cropping_ = false;
        if (command == CropApply) {
            auto prior = edit_point();
            export_options_.crop = crop_draft_ == full ? std::nullopt : std::optional{crop_draft_};
            remember(std::move(prior));
        }
        set_crop_accessibility(false);
        SetWindowLongPtrW(viewport_, GWL_STYLE, GetWindowLongPtrW(viewport_, GWL_STYLE) & ~static_cast<LONG_PTR>(WS_TABSTOP));
        show_crop_controls();
        SetFocus(controls_[Crop]);
        sync_output_controls();
        layout();
        update();
    } else if (cropping_ && command == CropReset) {
        CheckRadioButton(window_, GetDlgCtrlID(controls_[CropFree]), GetDlgCtrlID(controls_[CropSquare]),
                         GetDlgCtrlID(controls_[CropFree]));
        crop_aspect_ = {};
        set_crop_draft(full);
    } else if (cropping_ && command >= CropFree && command <= CropSquare) {
        crop_aspect_ = aspects[static_cast<size_t>(command - CropFree)];
        if (command != CropFree) set_crop_draft(centered_clip_crop(size, crop_aspect_, even));
    }
}

void ClipEditor::drag_crop(Point mouse) {
    const auto media = crop_media_rect();
    if (!crop_gesture_ || media.empty()) return;
    const auto& gesture = *crop_gesture_;
    const auto size = previews_.info->size;
    const auto cursor = source_point(mouse, media, size);
    const bool even = format_ == RecordingFormat::Mp4;
    if (gesture.drawing) {
        set_crop_draft(draw_clip_crop(size, gesture.anchor, cursor, crop_aspect_, even));
    } else {
        const Point delta{cursor.x - gesture.anchor.x, cursor.y - gesture.anchor.y};
        set_crop_draft(resize_clip_crop(size, gesture.initial, gesture.handle, delta, crop_aspect_, even));
    }
}

bool ClipEditor::crop_keys(const MSG& message) {
    if (message.message != WM_KEYDOWN) return false;
    if (message.wParam == VK_ESCAPE) { crop_action(CropCancel); return true; }
    if (message.hwnd != viewport_ && message.hwnd != window_) return false;
    if (message.wParam == VK_RETURN) { crop_action(CropApply); return true; }
    if (GetCapture() == viewport_) return false;
    Point direction;
    switch (message.wParam) {
    case VK_LEFT: direction.x = -1; break;
    case VK_UP: direction.y = -1; break;
    case VK_RIGHT: direction.x = 1; break;
    case VK_DOWN: direction.y = 1; break;
    default: return false;
    }
    const bool resizing = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    const bool even = format_ == RecordingFormat::Mp4;
    const auto handle = resizing ? (direction.x ? Handle::E : Handle::S) : Handle::None;
    if (resizing) {
        direction.x *= std::max(1, crop_aspect_.x) * (even ? 2 : 1);
        direction.y *= std::max(1, crop_aspect_.y) * (even ? 2 : 1);
    }
    set_crop_draft(resize_clip_crop(previews_.info->size, crop_draft_, handle, direction, crop_aspect_, even));
    return true;
}

LRESULT ClipEditor::viewport_message(UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_ERASEBKGND) return TRUE;
    if (msg == WM_PAINT) {
        PAINTSTRUCT state{};
        BeginPaint(viewport_, &state);
        EndPaint(viewport_, &state);
        paint_frame();
        return 0;
    }
    if (cropping_) {
        const Point mouse{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        switch (msg) {
        case WM_GETDLGCODE: return DLGC_WANTARROWS;
        case WM_SETFOCUS:
        case WM_KILLFOCUS: InvalidateRect(viewport_, nullptr, FALSE); break;
        case WM_SETCURSOR:
        case WM_LBUTTONDOWN: {
            const auto media = crop_media_rect();
            if (media.empty()) break;
            const auto p = msg == WM_SETCURSOR ? client_cursor(viewport_) : mouse;
            const auto size = previews_.info->size;
            const auto frame = projected(crop_draft_, media, size);
            const auto handle = hit_handle(frame, p, dip(8, dpi_));
            const auto inside = frame.contains(p);
            if (msg == WM_SETCURSOR) {
                if (handle == Handle::None && !media.contains(p)) break;
                SetCursor(LoadCursorW(nullptr, cursor_for(handle, inside)));
                return TRUE;
            }
            if (handle == Handle::None && !media.contains(p)) break;
            SetFocus(viewport_);
            crop_gesture_ = CropGesture{crop_draft_, source_point(p, media, size), handle, handle == Handle::None && !inside};
            SetCapture(viewport_);
            return 0;
        }
        case WM_MOUSEMOVE:
            if (GetCapture() == viewport_) drag_crop(mouse);
            return 0;
        case WM_LBUTTONUP:
            if (GetCapture() == viewport_) { drag_crop(mouse); ReleaseCapture(); }
            return 0;
        case WM_CAPTURECHANGED:
            crop_gesture_.reset();
            return 0;
        }
    } else if (msg == WM_LBUTTONDOWN && ready_ && !busy_ && can_play_) {
        play_pause();
        return 0;
    }
    return DefWindowProcW(viewport_, msg, wp, lp);
}

} // namespace wsnip::win
