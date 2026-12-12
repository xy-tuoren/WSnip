#pragma once

#include <windows.h>

#include <optional>
#include <vector>

namespace wsnip::win {

struct AppFault {
    SYSTEMTIME utc{};
    bool hang{};
};

// Only the timestamp and kind of the last five Windows reports for WSnip.exe.
std::optional<std::vector<AppFault>> recent_application_faults() noexcept;

} // namespace wsnip::win
