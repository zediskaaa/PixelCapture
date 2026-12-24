#include "Sources.h"

#include <dwmapi.h>
#include <dxgi1_6.h>
#include <shellscalingapi.h>

#include <algorithm>

namespace pc {
namespace {

struct ConfigEntry {
    std::wstring gdiName;
    std::wstring label;
    float sdrWhite = 80.0f;
    double refresh = 0;
};

std::vector<ConfigEntry> queryDisplayConfig() {
    std::vector<ConfigEntry> result;
    UINT32 pathCount = 0, modeCount = 0;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    LONG rc;
    do {
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS) return result;
        paths.resize(pathCount);
        modes.resize(modeCount);
        rc = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr);
    } while (rc == ERROR_INSUFFICIENT_BUFFER);
    if (rc != ERROR_SUCCESS) return result;
    paths.resize(pathCount);
    for (const auto& p : paths) {
        ConfigEntry e;
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof source, p.sourceInfo.adapterId, p.sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) continue;
        e.gdiName = source.viewGdiDeviceName;
        DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
        target.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof target, p.targetInfo.adapterId, p.targetInfo.id};
        if (DisplayConfigGetDeviceInfo(&target.header) == ERROR_SUCCESS) e.label = target.monitorFriendlyDeviceName;
        DISPLAYCONFIG_SDR_WHITE_LEVEL white{};
        white.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof white, p.targetInfo.adapterId, p.targetInfo.id};
        if (DisplayConfigGetDeviceInfo(&white.header) == ERROR_SUCCESS) e.sdrWhite = float(white.SDRWhiteLevel) / 1000.0f * 80.0f;
        if (p.targetInfo.refreshRate.Denominator)
            e.refresh = double(p.targetInfo.refreshRate.Numerator) / p.targetInfo.refreshRate.Denominator;
        result.push_back(std::move(e));
    }
    return result;
}

std::wstring processName(DWORD pid) {
    std::wstring name;
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t buffer[MAX_PATH];
        DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(h, 0, buffer, &n)) name = std::filesystem::path(buffer).stem().wstring();
        CloseHandle(h);
    }
    return name;
}

bool isCapturable(HWND window) {
    if (!IsWindowVisible(window) || GetAncestor(window, GA_ROOT) != window) return false;
    if (window == GetShellWindow()) return false;
    const auto exStyle = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if (exStyle & WS_EX_TOOLWINDOW) return false;
    DWORD cloaked = 0;
    DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
    if (cloaked) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    return pid != GetCurrentProcessId();
}

}  // namespace

std::vector<DisplayInfo> listDisplays() {
    std::vector<DisplayInfo> displays;
    const auto config = queryDisplayConfig();
    ComPtr<IDXGIFactory1> factory;
    checkHr(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT a = 0; factory->EnumAdapters1(a, adapter.ReleaseAndGetAddressOf()) == S_OK; ++a) {
        DXGI_ADAPTER_DESC1 adapterDesc{};
        adapter->GetDesc1(&adapterDesc);
        ComPtr<IDXGIOutput> output;
        for (UINT o = 0; adapter->EnumOutputs(o, output.ReleaseAndGetAddressOf()) == S_OK; ++o) {
            DXGI_OUTPUT_DESC desc{};
            output->GetDesc(&desc);
            if (!desc.AttachedToDesktop) continue;
            DisplayInfo d;
            d.name = desc.DeviceName;
            d.monitor = desc.Monitor;
            d.adapter = adapterDesc.AdapterLuid;
            MONITORINFO mi{sizeof mi};
            GetMonitorInfoW(desc.Monitor, &mi);
            d.rect = {mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top};
            d.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
            if (desc.Rotation >= DXGI_MODE_ROTATION_ROTATE90) d.rotation = int(desc.Rotation) - 1;
            UINT dpiX = 96, dpiY = 96;
            GetDpiForMonitor(desc.Monitor, MDT_EFFECTIVE_DPI, &dpiX, &dpiY);
            d.scale = dpiX / 96.0;
            DEVMODEW mode{};
            mode.dmSize = sizeof mode;
            if (EnumDisplaySettingsW(desc.DeviceName, ENUM_CURRENT_SETTINGS, &mode)) d.refreshHz = mode.dmDisplayFrequency;
            ComPtr<IDXGIOutput6> output6;
            DXGI_OUTPUT_DESC1 desc1{};
            if (SUCCEEDED(output.As(&output6)) && SUCCEEDED(output6->GetDesc1(&desc1)))
                d.hdr = desc1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
            for (const auto& c : config) {
                if (c.gdiName != d.name) continue;
                d.label = c.label;
                if (d.hdr && c.sdrWhite > 0) d.sdrWhiteNits = c.sdrWhite;
                if (c.refresh > 1) d.refreshHz = c.refresh;
            }
            displays.push_back(std::move(d));
        }
    }
    std::stable_sort(displays.begin(), displays.end(), [](auto& l, auto& r) { return l.primary > r.primary; });
    return displays;
}

std::optional<DisplayInfo> findDisplay(const std::wstring& name) {
    const auto displays = listDisplays();
    for (const auto& d : displays)
        if (name.empty() ? d.primary : d.name == name) return d;
    return std::nullopt;
}

std::vector<WindowInfo> listWindows() {
    std::vector<WindowInfo> windows;
    EnumWindows(
        [](HWND window, LPARAM param) -> BOOL {
            if (!isCapturable(window)) return TRUE;
            wchar_t title[256];
            const int n = GetWindowTextW(window, title, 256);
            if (n <= 0) return TRUE;
            WindowInfo info;
            info.handle = window;
            info.title.assign(title, size_t(n));
            const Rect frame = windowFrame(window);
            if (!IsIconic(window)) {
                if (frame.width < 32 || frame.height < 32) return TRUE;
                info.size = {frame.width, frame.height};
            }
            DWORD pid = 0;
            GetWindowThreadProcessId(window, &pid);
            info.process = processName(pid);
            info.isProtected = windowIsProtected(window);
            reinterpret_cast<std::vector<WindowInfo>*>(param)->push_back(std::move(info));
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&windows));
    return windows;
}

Rect windowFrame(HWND window) {
    RECT r{};
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof r))) GetWindowRect(window, &r);
    return {r.left, r.top, r.right - r.left, r.bottom - r.top};
}

void openMinimisedWindow(HWND window, HWND below) {
    if (!IsWindow(window) || !IsIconic(window)) return;
    // Posted, so a program that does not respond cannot block this one.
    ShowWindowAsync(window, SW_SHOWNOACTIVATE);
    if (below) SetWindowPos(window, below, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
}

bool windowIsProtected(HWND window) {
    DWORD affinity = 0;
    return GetWindowDisplayAffinity(window, &affinity) && affinity != 0;
}

}  // namespace pc
