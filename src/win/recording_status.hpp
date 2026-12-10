#pragma once

#include <windows.h>

namespace wsnip::win {
// Recording child process exit statuses identify which endpoint could not open.
inline constexpr HRESULT recording_no_default_output = MAKE_HRESULT(SEVERITY_ERROR, FACILITY_ITF, 0x200);
inline constexpr HRESULT recording_no_default_microphone = MAKE_HRESULT(SEVERITY_ERROR, FACILITY_ITF, 0x201);
inline constexpr HRESULT recording_microphone_access_denied = MAKE_HRESULT(SEVERITY_ERROR, FACILITY_ITF, 0x202);
} // namespace wsnip::win
