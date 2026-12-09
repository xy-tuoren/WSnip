#include "win/hdr_screen.hpp"

#include "core/hdr_tone_map.hpp"
#include "win/graphics_capture.hpp"

#include <dxgi1_6.h>

namespace wsnip::win {
namespace {

struct Monitor {
    HMONITOR handle;
    MONITORINFOEXW info;
};

BOOL CALLBACK collect_monitors(HMONITOR handle, HDC, LPRECT, LPARAM data) {
    auto& monitors = *reinterpret_cast<std::vector<Monitor>*>(data);
    Monitor monitor{handle, {}};
    monitor.info.cbSize = sizeof(monitor.info);
    if (GetMonitorInfoW(handle, &monitor.info)) monitors.push_back(monitor);
    return TRUE;
}

template<typename T>
T display_info(DISPLAYCONFIG_DEVICE_INFO_TYPE type, LUID adapter, UINT32 id) {
    T info{};
    info.header = {type, sizeof(info), adapter, id};
    return info;
}

// Older Windows reports an Advanced Color flag shared by HDR and WCG.
// Consult the active output color space only when that flag is set.
bool output_uses_hdr10(HMONITOR monitor) {
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
    for (UINT adapter_index = 0;; ++adapter_index) {
        ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapters1(adapter_index, &adapter))) return false;
        for (UINT output_index = 0;; ++output_index) {
            ComPtr<IDXGIOutput> output;
            if (FAILED(adapter->EnumOutputs(output_index, &output))) break;
            DXGI_OUTPUT_DESC desc{};
            if (FAILED(output->GetDesc(&desc)) || desc.Monitor != monitor) continue;
            ComPtr<IDXGIOutput6> extended;
            DXGI_OUTPUT_DESC1 details{};
            return SUCCEEDED(output.As(&extended)) && SUCCEEDED(extended->GetDesc1(&details)) &&
                   details.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
        }
    }
}

bool hdr_enabled(const DISPLAYCONFIG_PATH_TARGET_INFO& target, HMONITOR monitor) {
    auto mode = display_info<DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2>(
        DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2, target.adapterId, target.id);
    if (DisplayConfigGetDeviceInfo(&mode.header) == ERROR_SUCCESS)
        return mode.activeColorMode == DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
    auto legacy = display_info<DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO>(
        DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, target.adapterId, target.id);
    return DisplayConfigGetDeviceInfo(&legacy.header) == ERROR_SUCCESS && legacy.advancedColorEnabled &&
           output_uses_hdr10(monitor);
}

float display_white(const DISPLAYCONFIG_PATH_TARGET_INFO& target) {
    auto white = display_info<DISPLAYCONFIG_SDR_WHITE_LEVEL>(
        DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, target.adapterId, target.id);
    if (DisplayConfigGetDeviceInfo(&white.header) != ERROR_SUCCESS || white.SDRWhiteLevel < 10 ||
        white.SDRWhiteLevel > 125000) return 1.0f;
    return static_cast<float>(white.SDRWhiteLevel) / 1000.0f;
}

std::vector<DISPLAYCONFIG_PATH_INFO> active_display_paths() {
    // A display can connect or disconnect between the size query and the read.
    for (int attempt = 0; attempt < 3; ++attempt) {
        UINT32 path_count{}, mode_count{};
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS || !path_count)
            return {};
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
        const auto status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count, modes.data(), nullptr);
        if (status == ERROR_INSUFFICIENT_BUFFER) continue;
        if (status != ERROR_SUCCESS) return {};
        paths.resize(path_count);
        return paths;
    }
    return {};
}

} // namespace

std::vector<HdrDisplay> find_hdr_displays(Rect region) {
    const auto paths = active_display_paths();
    if (paths.empty()) return {};
    std::vector<Monitor> monitors;
    auto clip = native(region);
    if (!EnumDisplayMonitors(nullptr, &clip, collect_monitors, reinterpret_cast<LPARAM>(&monitors))) return {};
    std::vector<HdrDisplay> hdr;
    for (const auto& path : paths) {
        auto name = display_info<DISPLAYCONFIG_SOURCE_DEVICE_NAME>(
            DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, path.sourceInfo.adapterId, path.sourceInfo.id);
        if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS) continue;
        const auto monitor = std::find_if(monitors.begin(), monitors.end(), [&](const Monitor& candidate) {
            return CompareStringOrdinal(candidate.info.szDevice, -1, name.viewGdiDeviceName, -1, TRUE) == CSTR_EQUAL;
        });
        if (monitor == monitors.end() || !hdr_enabled(path.targetInfo, monitor->handle)) continue;
        if (std::any_of(hdr.begin(), hdr.end(), [&](const auto& display) { return display.monitor == monitor->handle; })) continue;
        hdr.push_back({monitor->handle, rect(monitor->info.rcMonitor), display_white(path.targetInfo)});
    }
    return hdr;
}

bool capture_hdr_display(const HdrDisplay& display, Rect region, Image& image, ULONGLONG deadline) {
    if (region.width() != image.width() || region.height() != image.height()) return false;
    const auto overlap = intersect(display.bounds, region);
    if (overlap.empty()) return false;
    const auto crop = overlap.offset(-display.bounds.left, -display.bounds.top);
    const auto destination = overlap.offset(-region.left, -region.top);
    const Point size{display.bounds.width(), display.bounds.height()};
    return read_graphics_hdr_monitor(display.monitor, crop, size, deadline, [&](const MappedGraphicsFrame& frame) {
        MONITORINFO current{};
        current.cbSize = sizeof(current);
        if (!GetMonitorInfoW(display.monitor, &current) || rect(current.rcMonitor) != display.bounds) return false;
        return tone_map_scrgb(frame.bytes, frame.pitch, display.sdr_white, image, destination);
    });
}

} // namespace wsnip::win
