#include "win/overlay.hpp"
#include "win/pin.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>

namespace {
using namespace wsnip;
using namespace wsnip::win;

void check(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }

Rect screen_frame(HWND window) {
    RECT frame{};
    check(GetWindowRect(window, &frame), "Read the pin frame on the desktop");
    return rect(frame);
}

void control_key(HWND window, UINT key) {
    std::array<BYTE, 256> saved{};
    check(GetKeyboardState(saved.data()), "Read the fixture thread's key state");
    auto keys = saved;
    keys[VK_CONTROL] = 0x80;
    check(SetKeyboardState(keys.data()), "Set Ctrl on the fixture thread");
    SendMessageW(window, WM_KEYDOWN, key, 1);
    SetKeyboardState(saved.data());
}

void exercise(HWND owner, bool tall) {
    Preferences prefs;
    const auto area = work_area(screen_cursor());
    const int width = std::min(480, area.width());
    const int height = tall ? area.height() + 300 : std::min(330, area.height());
    Pin pin(owner, Image(width, height, 0xff458683), prefs);
    check(pin.open({}), "Open the pin for a second annotation session");
    const auto original = pin.image_snapshot();
    const auto bytes = original->pixels().size_bytes();
    const auto region = original->bounds().offset(area.left, area.top);
    const auto viewport = tall ? area : Rect{};
    auto session = [&](AnnotationCanvas draft, bool crop, Rect selection, UINT key, UINT confirm = VK_RETURN) {
        Overlay editor(owner, region, std::move(draft), prefs, viewport, crop);
        check(editor.open(selection.offset(region.left, region.top)), "Open the real pin editor");
        if (key) control_key(editor.window(), key);
        SendMessageW(editor.window(), WM_KEYDOWN, confirm, 1);
        const auto deadline = GetTickCount64() + 4000;
        while (IsWindowVisible(editor.window()) && GetTickCount64() < deadline) {
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
        }
        check(!IsWindowVisible(editor.window()), "Pin editor did not finish");
        return editor.take_result();
    };
    auto apply = [&](AnnotationCanvas draft, UINT key = 0) {
        auto result = session(std::move(draft), false, original->bounds(), key);
        check(result && result->action == Output::Apply && result->pin_canvas, "Apply must return the edited document");
        pin.apply_annotations(std::move(*result->pin_canvas), std::move(result->image));
    };
    auto draft = pin.annotation_canvas();
    Mark rectangle;
    rectangle.from = {32, height - 100};
    rectangle.to = {91, height - 40};
    draft.document.push(rectangle);
    apply(std::move(draft));
    const auto drawn = pin.image_snapshot();
    check(pin.retained_pixel_bytes() == 2 * bytes && !std::ranges::equal(drawn->pixels(), original->pixels()),
          "An edited pin retains its base and its composited pixels");
    check(!session(pin.annotation_canvas(), false, original->bounds(), 'Z', VK_ESCAPE) && pin.image_snapshot() == drawn,
          "Cancelled undo must keep the applied pixels");
    apply(pin.annotation_canvas(), 'Z');
    check(pin.image_snapshot() == original && pin.retained_pixel_bytes() == bytes && pin.annotation_canvas().document.can_redo(),
          "Undo to an empty canvas must reuse the original allocation and preserve redo");
    apply(pin.annotation_canvas(), 'Y');
    check(std::ranges::equal(pin.image().pixels(), drawn->pixels()), "Redo on re-entry must reproduce the same raster");

    const Rect crop{20, height - 110, 120, height - 25};
    const auto expected = drawn->crop(crop);
    AnnotationCanvas flattened{pin.image_snapshot(), original->bounds(), {}, 0, {}};
    auto result = session(std::move(flattened), true, crop, 0);
    check(result && result->action == Output::Apply && result->pin_crop == crop && !result->pin_canvas &&
          result->image.bounds() == expected.bounds() && std::ranges::equal(result->image.pixels(), expected.pixels()),
          "Crop exports the marked pixels at full resolution");
    const auto before = screen_frame(pin.window());
    pin.apply_crop(std::move(result->image), result->pin_crop);
    const auto cropped = screen_frame(pin.window());
    check(cropped.left == before.left + MulDiv(crop.left, before.width(), width) &&
          cropped.top == before.top + MulDiv(crop.top, before.height(), height) &&
          cropped.right == before.left + MulDiv(crop.right, before.width(), width) &&
          cropped.bottom == before.top + MulDiv(crop.bottom, before.height(), height),
          "All four crop edges stay over the same desktop pixels");
    const auto after = pin.annotation_canvas();
    check(after.base == pin.image_snapshot() && !after.document.can_undo() && !after.document.can_redo() &&
          pin.retained_pixel_bytes() == expected.pixels().size_bytes(), "The crop becomes a fresh, single-allocation base");

    SendMessageW(pin.window(), WM_KEYDOWN, 'R', 1);
    const auto rotated = screen_frame(pin.window());
    check(rotated.width() == cropped.height() && rotated.height() == cropped.width() &&
          std::abs((rotated.left + rotated.right) - (cropped.left + cropped.right)) <= 1 &&
          std::abs((rotated.top + rotated.bottom) - (cropped.top + cropped.bottom)) <= 1,
          "R rotates the cropped pin about its center to the nearest physical pixel");
}
} // namespace

void verify_pin_annotation_desktop(HWND owner) {
    exercise(owner, false);
    exercise(owner, true);
}
