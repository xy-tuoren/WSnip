#pragma once

#include <optional>
#include <string_view>
#include <windows.h>

namespace wsnip::win {

enum class Command : UINT { None, Region, NewPin, PastePin, OpenImage, Fullscreen, Delay, Repeat, TogglePins,
                           ReleasePins, ClosePins, Settings, Scroll, Quit, Record, OpenShelf, Ocr, Formula, Translation,
                           ScreenshotTranslation, SelectPinText, FocusQuickPreview, TranslateReplace, Updates,
                           SilentOcr, RecordControls, Tray, DesktopPin };

bool has_launch_scheme(std::wstring_view argument);
std::optional<Command> launch_uri(std::wstring_view uri);
std::optional<Command> launch_flag(std::wstring_view flag);
bool can_forward_launch_command(WPARAM value);

// Opt-in association for the current user. Moving the portable executable requires registering again.
LSTATUS set_launch_protocol(bool enabled);

} // namespace wsnip::win
