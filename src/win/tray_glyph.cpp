#include "win/tray_glyph.hpp"

#include "win/history_menu.hpp"
#include "win/launch_command.hpp"
#include "win/selection_view.hpp"

namespace wsnip::win {

// The menu has a 16-DIP icon column. Match the visible marks, leaving
// space at the edges for round caps and fractional DPI scaling.
void draw_tray_glyph(Painter& pen, ID2D1StrokeStyle* stroke, UINT command, bool submenu,
                     Point center, float scale, D2D1_COLOR_F ink) {
    auto& target = pen.target();
    auto* brush = pen.brush(ink);
    const auto pt = [&](float x, float y) {
        return D2D1::Point2F(center.x + (x - 8) * scale, center.y + (y - 8) * scale);
    };
    const auto line = [&](float x, float y, float end_x, float end_y) {
        target.DrawLine(pt(x, y), pt(end_x, end_y), brush, 1.35f * scale, stroke);
    };
    const auto icon = [&](UiGlyph glyph, float size = 18.0f, float weight = 1.35f) {
        const float r = size * scale / 2;
        draw_ui_glyph(target, brush, stroke, glyph,
                      {center.x - r, center.y - r, center.x + r, center.y + r}, ink, weight * scale);
    };
    const auto capture = [&](Item item) { draw_capture_glyph(pen, item, center, scale * (15.0f / 16), ink); };
    if (submenu) return icon(UiGlyph::History);
    if (command == HistoryMenu::clear_history) return icon(UiGlyph::Trash);
    if (command == HistoryMenu::open_folder) return icon(UiGlyph::Folder);
    if (command == HistoryMenu::preview) return icon(UiGlyph::Eye);
    if (command == HistoryMenu::toggle_history) return icon(UiGlyph::Save);
    if (command == tray_open_collage) {
        for (float x : {1.8f, 9.2f}) for (float y : {1.8f, 9.2f}) {
            const auto a = pt(x, y), b = pt(x + 5, y + 5);
            target.DrawRoundedRectangle(D2D1::RoundedRect({a.x, a.y, b.x, b.y}, scale, scale),
                                        brush, 1.12f * scale, stroke);
        }
        return;
    }
    switch (static_cast<Command>(command)) {
    case Command::Region:
        for (float x : {1.8f, 14.2f}) for (float y : {1.8f, 14.2f}) {
            line(x, y, x < 8 ? 5.8f : 10.2f, y);
            line(x, y, x, y < 8 ? 5.8f : 10.2f);
        }
        break;
    case Command::Fullscreen:
        for (float y : {2.8f, 13.2f}) {
            line(1.2f, y, 4.2f, y);
            line(6.6f, y, 9.4f, y);
            line(11.8f, y, 14.8f, y);
        }
        for (float x : {1.2f, 14.8f}) {
            line(x, 2.8f, x, 5.1f);
            line(x, 7.3f, x, 8.7f);
            line(x, 10.9f, x, 13.2f);
        }
        break;
    case Command::Delay:
        target.DrawEllipse(D2D1::Ellipse(pt(8, 9), 5.5f * scale, 5.5f * scale), brush, 1.35f * scale);
        line(6.5f, 1.3f, 9.5f, 1.3f);
        line(8, 9, 10.4f, 6.5f);
        line(12.5f, 4.9f, 13.7f, 3.7f);
        break;
    case Command::Scroll: capture(Item::LongShot); break;
    case Command::Record: capture(Item::Record); break;
    case Command::Ocr: capture(Item::Ocr); break;
    case Command::Formula: capture(Item::Formula); break;
    case Command::ScreenshotTranslation: capture(Item::Translate); break;
    case Command::DesktopPin: capture(Item::Pin); break;
    case Command::NewPin: icon(UiGlyph::PinFilled, 15); break;
    case Command::OpenImage: icon(UiGlyph::Folder); break;
    case Command::OpenShelf: capture(Item::Save); break;
    case Command::Repeat: icon(UiGlyph::Reset, 20); break;
    case Command::TogglePins: icon(UiGlyph::EyeOff, 16); break;
    case Command::SelectPinText: icon(UiGlyph::ScanText); break;
    case Command::ClosePins: icon(UiGlyph::Close, 22); break;
    case Command::ReleasePins: icon(UiGlyph::Pin, 15); break;
    case Command::Translation: icon(UiGlyph::Globe, 16, 1.2f); break;
    case Command::TranslateReplace: icon(UiGlyph::Swap); break;
    case Command::FocusQuickPreview: icon(UiGlyph::Eye); break;
    case Command::Settings: icon(UiGlyph::Sliders, 19); break;
    case Command::Updates:
        target.DrawEllipse(D2D1::Ellipse(pt(8, 8), 6.3f * scale, 6.3f * scale), brush, 1.35f * scale);
        line(8, 4.6f, 8, 11.1f);
        line(5.1f, 8.3f, 8, 11.1f);
        line(10.9f, 8.3f, 8, 11.1f);
        break;
    case Command::Quit:
        target.DrawEllipse(D2D1::Ellipse(pt(8, 8), 6.3f * scale, 6.3f * scale), brush, 1.35f * scale);
        line(5.4f, 5.4f, 10.6f, 10.6f);
        line(10.6f, 5.4f, 5.4f, 10.6f);
        break;
    default: break;
    }
}
} // namespace wsnip::win
