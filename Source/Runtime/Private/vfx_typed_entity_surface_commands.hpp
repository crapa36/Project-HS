#pragma once

#include <hs/runtime/vfx_image.hpp>
#include <hs/render_data/vfx_entity_surface_input.hpp>
#include <hs/render_data/vfx_frame_input.hpp>

#include <span>
#include <vector>

namespace hs::runtime_detail
{
struct VfxEntitySurfaceEventCapture
{
    VfxEventInput input;
    RenderInstance instance{};
    bool captured{}; // The body was seen; a dying one may never be again.
    bool has_animation_pose{};
    AnimationPoseRef animation_pose{};
};

struct VfxEntitySurfacePersistentCapture
{
    const VfxPersistentInput &input;
    const RenderInstance &instance;
    Tick owner_started_tick{}, owner_until_tick{};
};

void AppendVfxTypedEntitySurfaceCommands(
    const VfxImage &image,
    std::span<const VfxEntitySurfaceEventCapture> events,
    std::span<const VfxEntitySurfacePersistentCapture> persistent,
    VfxQuality quality,
    double current_tick,
    double death_current_tick,
    std::vector<VfxEntitySurfaceCommand> &result);
}
