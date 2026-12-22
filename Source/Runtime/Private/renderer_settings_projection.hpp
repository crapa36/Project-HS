#pragma once

#include <hs/runtime/settings_projection.hpp>
#include <hs/game_domain/game_types.hpp>
#include <hs/renderer/renderer.hpp>
#include <Windows.h>

#include <cstdint>
#include <memory>
#include <string>

namespace hs
{
struct GraphicsSettingsUiModel;

[[nodiscard]] inline bool AllowGameplayFrameGeneration(SessionPhase phase) noexcept
{
    return phase == SessionPhase::Playing;
}

[[nodiscard]] inline std::string FrameGenerationMultiplierPolicyToken(const RendererPresentationStatus &status)
{
    if (status.active_mode == GraphicsFrameGenerationMode::Off) return "0";
    if (status.effective_provider.value == "fsr") return "native";
    if (status.active_mode == GraphicsFrameGenerationMode::Dynamic) return "dynamic";
    return std::to_string(status.requested.multiplier);
}

[[nodiscard]] inline RendererConfig ProjectRendererConfig(const SettingsData &legacy,
                                                         const GraphicsSettings &graphics)
{
    RendererConfig config;
    config.width = legacy.width;
    config.height = legacy.height;
    config.render_scale_percent = legacy.render_scale_percent;
    config.screen_overlay_intensity = legacy.screen_overlay_intensity;
    config.requested_graphics = graphics;
    return config;
}

#ifdef HS_DEVELOPMENT_TOOLS
void UpdateGraphicsTelemetry(GraphicsSettingsUiModel &model,
                             const RendererDiagnosticsSnapshot &diagnostics, bool validation);
#endif
[[nodiscard]] std::shared_ptr<const GraphicsSettingsUiModel> RendererGraphicsReceipt(
    D3D12Renderer &renderer, const GraphicsSettings &graphics, std::uint64_t generation,
    const SettingsApplyResult &canonical, HWND window_handle, bool validation);

}
