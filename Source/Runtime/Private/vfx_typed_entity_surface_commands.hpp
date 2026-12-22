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
    const VfxEventInput &input;
    const RenderInstance &instance;
    bool retained_instance{};
    bool has_animation_pose{};
    const AnimationPoseRef &animation_pose;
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
    double current_tick,
    double death_current_tick,
    std::vector<VfxEntitySurfaceCommand> &result);
}
