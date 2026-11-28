#pragma once

#include <hs/core/graphics_settings.hpp>
#include <hs/core/result.hpp>

#include "window.hpp"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <string_view>
#include <vector>

namespace hs::runtime_detail
{

// Receipts contain only public renderer support queries and applied state.
inline Result ResolveGraphicsDisplayOutput(HWND window, const GraphicsDisplayId &requested,
                                    GraphicsDisplayId &effective)
{
    std::vector<RendererDisplayOutput> displays;
    if (auto result = EnumerateWindowDisplayPlacements(displays); !result) return result;
    if (requested.value != "auto")
    {
        const auto selected = std::ranges::find(displays, requested.value,
                                                &RendererDisplayOutput::id);
        if (selected != displays.end())
        {
            effective.value = selected->id;
            return Result::Success();
        }
    }
    if (!window)
        return Result::Failure(ErrorCode::InvalidArgument, "hs_runtime",
                               "Cannot resolve a display without a window.");
    MONITORINFOEXW monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST),
                         reinterpret_cast<MONITORINFO *>(&monitor)))
        return Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                               "Cannot query the current display.");
    std::array<char, CCHDEVICENAME * 4> device_name{};
    const auto count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, monitor.szDevice, -1,
        device_name.data(), static_cast<int>(device_name.size()), nullptr, nullptr);
    if (count <= 1)
        return Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                               "Cannot encode the current display device name.");
    const std::string_view device(device_name.data(), static_cast<std::size_t>(count - 1));
    const auto selected = std::ranges::find_if(displays, [&](const auto &display) {
        // Public native ID: dxgi:<16 hex LUID digits>:<UTF-8 GDI DeviceName>.
        // CCD rectangles are physical; GetMonitorInfo rectangles can be DPI-virtualized.
        constexpr std::size_t name_offset = 5 + 16 + 1;
        const std::string_view id(display.id);
        return id.starts_with("dxgi:") && id.size() == name_offset + device.size() &&
            id[name_offset - 1] == ':' && id.substr(name_offset) == device;
    });
    if (selected == displays.end())
        return Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                               "The current window display is not exposed by Win32 display enumeration.");
    effective.value = selected->id;
    return Result::Success();
}

} // namespace hs::runtime_detail
