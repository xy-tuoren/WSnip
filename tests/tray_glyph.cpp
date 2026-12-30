#include "win/history_menu.hpp"
#include "win/launch_command.hpp"
#include "win/save_folders.hpp"
#include "win/selection_view.hpp"
#include "win/tray_glyph.hpp"
#include "win/ui_theme.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <stdexcept>

using namespace wsnip;
using namespace wsnip::win;

void tray_glyph_tests() {
    constexpr auto id = [](Command command) { return static_cast<UINT>(command); };
    constexpr std::array commands{
        id(Command::Region), id(Command::NewPin), id(Command::Scroll), id(Command::Record),
        id(Command::Fullscreen), id(Command::Delay), id(Command::Repeat), id(Command::DesktopPin),
        id(Command::OpenImage), id(Command::OpenShelf), tray_open_collage, id(Command::Ocr),
        id(Command::Formula), id(Command::ScreenshotTranslation), id(Command::Translation),
        id(Command::TranslateReplace), 0u, id(Command::Settings), id(Command::Updates), id(Command::Quit),
        id(Command::TogglePins), id(Command::ClosePins), id(Command::SelectPinText), id(Command::ReleasePins),
        id(Command::FocusQuickPreview), HistoryMenu::clear_history, HistoryMenu::open_folder, HistoryMenu::preview,
        HistoryMenu::toggle_history};
    constexpr std::array save_symbols{SaveSymbol::Preferred, SaveSymbol::Desktop, SaveSymbol::Downloads,
                                      SaveSymbol::Pictures, SaveSymbol::Documents, SaveSymbol::Folder, SaveSymbol::SaveAs};
    constexpr size_t count = commands.size() + save_symbols.size();
    Graphics graphics;
    if (!graphics.open()) throw std::runtime_error("Open tray icon test target");
    BgraDib bitmap;
    UiControlPainter painter;
    for (int dpi : {96, 120, 144, 192, 288}) for (bool dark : {false, true}) {
        const float scale = dpi / 96.0f;
        const int side = MulDiv(24, dpi, 96);
        const int height = side * static_cast<int>(count);
        if (!bitmap.resize({side, height})) throw std::runtime_error("Allocate tray icon test bitmap");
        auto* target = painter.begin(bitmap.dc(), {0, 0, side, height}, graphics.d2d.Get());
        if (!target) throw std::runtime_error("Bind tray icon test bitmap");
        Painter pen(*target, graphics);
        target->Clear(D2D1::ColorF(dark ? D2D1::ColorF::Black : D2D1::ColorF::White));
        for (size_t i = 0; i < count; ++i) {
            const Point center{side / 2, static_cast<int>(i) * side + side / 2};
            const auto ink = D2D1::ColorF(dark ? D2D1::ColorF::White : D2D1::ColorF::Black);
            if (i < commands.size())
                draw_tray_glyph(pen, painter.round_stroke(), commands[i], commands[i] == 0, center, scale, ink);
            else
                draw_save_glyph(pen, save_symbols[i - commands.size()], center, scale, ink);
        }
        painter.end();
        GdiFlush();
        for (size_t i = 0; i < count; ++i) {
            Rect bounds;
            int coverage = 0;
            for (int y = 0; y < side; ++y) for (int x = 0; x < side; ++x) {
                const int gray = bitmap.pixels()[(i * side + y) * side + x] & 255;
                const int ink = dark ? gray : 255 - gray;
                coverage += ink;
                if (ink >= 75) bounds = unite(bounds, {x, y, x + 1, y + 1});
            }
            const float longest = std::max(bounds.width(), bounds.height()) / scale;
            const float dx = std::abs(bounds.left + bounds.right - side) / (2 * scale);
            const float dy = std::abs(bounds.top + bounds.bottom - side) / (2 * scale);
            const float weight = coverage / (255 * scale * scale);
            // Compare visible ink on the same grid as the MSnip status-menu audit.
            if (longest < 12 || longest > 18 || bounds.height() < 11 * scale || bounds.height() > 15 * scale ||
                dx > 1 || dy > 1 || weight < 20 || weight > 105) {
                std::fprintf(stderr, "Menu icon index %zu at %d DPI size %.1f offset %.1f %.1f coverage %.1f\n",
                             i, dpi, longest, dx, dy, weight);
                throw std::runtime_error("Keep tray and save menu icons legible, balanced and centered");
            }
        }
    }
}
