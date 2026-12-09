#pragma once

#include <windows.h>

#include <cstdint>
#include <stop_token>
#include <string>
#include <string_view>

namespace wsnip::win {

std::wstring current_executable();
uintptr_t read_inherited_handle(std::wstring_view text);

// Returns the worker's exit code, or STILL_ACTIVE if it could not complete before the deadline.
DWORD run_isolated_worker(const std::wstring& executable, std::wstring_view mode, HANDLE mapping,
                          std::stop_token stop, ULONGLONG deadline);

} // namespace wsnip::win
