#pragma once

#include <hs/render_data/render_view_input.hpp>
#include <hs/render_data/render_snapshot_values.hpp>
#include <hs/render_data/ui_draw_content.hpp>
#include <hs/render_data/devtools_frame_data.hpp>
#include <hs/render_data/vfx_emitter_input.hpp>
#include <hs/render_data/vfx_entity_surface_input.hpp>
#include <hs/render_data/vfx_frame_input.hpp>
#include <hs/render_data/vfx_light_input.hpp>
#include <hs/render_data/vfx_screen_input.hpp>
#include <cstdint>
#include <memory>

namespace hs
{
struct RenderVfxFrameInput
{
    // Drawn in order; the producer sorts back to front.
    std::span<const VfxEmitterInput> emitters;
    std::span<const VfxLightInput> lights;
    VfxScreenInputs screen;
    VfxEntitySurfaceInputs entity_surfaces;
};
struct RenderDisplaySample
{
    std::chrono::steady_clock::time_point time;
    float interpolation;

    RenderDisplaySample(std::chrono::steady_clock::time_point sample_time, float interpolation_value)
        : time(sample_time), interpolation(interpolation_value)
    {
    }
};

// The caller retains snapshot leases and borrowed spans until Render returns.
// Display time, UI content and native VFX identity are fixed before submission.
struct RenderPackage
{
    CameraView camera;
    bool camera_cut{};
    RenderSnapshotPair snapshots;
    RenderVfxFrameInput vfx;
    DevToolsFrameData devtools;
    // The producer supplies a non-null immutable owner, including the shared empty UI.
    std::shared_ptr<const UiDrawContent> ui_draw_content{EmptyUiDrawContent()};
    std::uint64_t ui_packet_generation{};
    // Capture before preparing effects so all package consumers sample one clock.
    // Views do not retime this explicit sample; discontinuities reset their history.
    RenderDisplaySample display_sample;
};
}
