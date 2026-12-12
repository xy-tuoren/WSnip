#pragma once

#include <windows.h>
#include <oleacc.h>

namespace wsnip::win::msaa {

// The SDK declares these dynamic annotation GUIDs but some import
// libraries do not provide the symbols.
inline constexpr GUID services{0xb5f8350b, 0x0548, 0x48b1, {0xa6, 0xee, 0x88, 0xbd, 0, 0xb4, 0xa5, 0xe7}};
inline constexpr GUID name{0x608d3df8, 0x8128, 0x4aa7, {0xa4, 0x28, 0xf5, 0x5e, 0x49, 0x26, 0x72, 0x91}};
inline constexpr GUID description{0x4d48dfe4, 0xbd3f, 0x491f, {0xa6, 0x48, 0x49, 0x2d, 0x6f, 0x20, 0xc5, 0x88}};
inline constexpr GUID value{0x123fe443, 0x211a, 0x4615, {0x95, 0x27, 0xc4, 0x5a, 0x7e, 0x93, 0x71, 0x7a}};

// IAccPropServices takes an unsigned object ID. NotifyWinEvent uses LONG.
inline constexpr DWORD client_id = static_cast<DWORD>(OBJID_CLIENT);

inline HRESULT create(IAccPropServices** result) {
    return CoCreateInstance(services, nullptr, CLSCTX_INPROC_SERVER, IID_IAccPropServices,
                            reinterpret_cast<void**>(result));
}

} // namespace wsnip::win::msaa
