#pragma once

#include "renderer_impl.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace hs
{
struct VfxViewCull
{
    const DirectX::XMMATRIX &view;
    float near_plane{};
    float far_plane{};
    float tangent_x{};
    float tangent_y{};
    float plane_x_scale{};
    float plane_y_scale{};
};

struct VfxLightInputs
{
    const VfxViewCull &cull;
    std::span<const VfxLightInput> sources;
    std::span<const LightView> scene_lights;
    std::uint32_t limit{};
    std::uint64_t revision{};
};

void AppendVfxLights(const VfxLightInputs &inputs, std::vector<VfxLightCandidate> &candidates,
    std::vector<LightView> &owned_lights, std::vector<std::uint64_t> &transient_ids);
}
