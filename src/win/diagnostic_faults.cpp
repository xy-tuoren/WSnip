#include "win/diagnostic_faults.hpp"

#include <winevt.h>

#include <array>
#include <memory>

namespace wsnip::win {
namespace {
constexpr wchar_t search[] =
    L"*[System[((Provider[@Name='Application Error'] and EventID=1000) or "
    L"(Provider[@Name='Application Hang'] and EventID=1002)) and "
    L"TimeCreated[timediff(@SystemTime) <= 1209600000]] and EventData[Data[1]='WSnip.exe']]";

struct CloseEvent {
    void operator()(EVT_HANDLE handle) const noexcept { EvtClose(handle); }
};
using EventHandle = std::unique_ptr<void, CloseEvent>;

std::optional<AppFault> describe(EVT_HANDLE render, EVT_HANDLE event) {
    std::array<EVT_VARIANT, 2> fields{};
    DWORD used{}, count{};
    if (!EvtRender(render, event, EvtRenderEventValues, static_cast<DWORD>(sizeof(fields)), fields.data(), &used, &count) ||
        count != fields.size() || fields[0].Type != EvtVarTypeUInt16 || fields[1].Type != EvtVarTypeFileTime) return {};
    const auto id = fields[0].UInt16Val;
    if (id != 1000 && id != 1002) return {};
    ULARGE_INTEGER ticks{};
    ticks.QuadPart = fields[1].FileTimeVal;
    const FILETIME time{ticks.LowPart, ticks.HighPart};
    AppFault fault{{}, id == 1002};
    if (!FileTimeToSystemTime(&time, &fault.utc)) return {};
    return fault;
}
} // namespace

std::optional<std::vector<AppFault>> recent_application_faults() noexcept try {
    const EventHandle query(EvtQuery(nullptr, L"Application", search, EvtQueryChannelPath | EvtQueryReverseDirection));
    if (!query) return {};
    LPCWSTR paths[]{L"Event/System/EventID", L"Event/System/TimeCreated/@SystemTime"};
    const EventHandle render(EvtCreateRenderContext(static_cast<DWORD>(std::size(paths)), paths, EvtRenderContextValues));
    if (!render) return {};
    std::vector<AppFault> seen;
    for (int i = 0; i < 5; ++i) {
        EVT_HANDLE instance{};
        DWORD returned{};
        if (!EvtNext(query.get(), 1, &instance, 100, 0, &returned)) {
            if (GetLastError() == ERROR_NO_MORE_ITEMS || !seen.empty()) break;
            return {};
        }
        const EventHandle event(instance);
        if (auto fault = describe(render.get(), event.get())) seen.push_back(*fault);
        else if (seen.empty()) return {};
    }
    return seen;
} catch (...) { return {}; }

} // namespace wsnip::win
