#pragma once

#include "renderer_impl.hpp"

#include <hs/render_data/vfx_owned_mesh.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace hs
{
struct alignas(16) GpuDistortion
{
    DirectX::XMFLOAT4 position_radius, direction_strength, phase_alpha_shape_seed, geometry;
    DirectX::XMUINT4 gap_range;
};
static_assert(sizeof(GpuDistortion) == 80);

struct alignas(16) GpuDecal
{
    DirectX::XMFLOAT4 position_radius, axis_alpha_age, color_hdr, fracture, slab;
    DirectX::XMUINT4 metadata;
};
static_assert(sizeof(GpuDecal) == 96);

// Effect lines become Segment spawns, except lines an analytic ribbon already draws.
void CollectParticleSpawns(std::span<const ParticleSpawnCommand> spawns,
    std::span<const VfxLineSpawnCommand> lines, std::span<const VfxRibbonSourceInput> ribbon_sources,
    std::vector<ParticleSpawnCommand> &collected);

struct TypedVfxInputs
{
    std::span<const VfxOwnedMeshInput> meshes;
    std::span<const VfxMeshRecipe> mesh_recipes;
    std::span<const float, 7> mesh_transverse_radii;
    std::span<const DirectX::XMFLOAT3, 7> mesh_longitudinal_bounds;
    float interpolation{};
    std::span<const VfxFlashSpawnInput> flashes;
    std::uint32_t additive_flash_count{};
    std::span<const VfxGroundSpawnInput> ground;
    std::span<const float> ground_gap_angles;
    std::span<GpuParticleSpawnCommand> mesh_destination;
    std::span<GpuParticleSpawnCommand> flash_destination;
    std::span<GpuParticleSpawnCommand> ground_scratch;
    std::span<GpuParticleSpawnCommand> ground_destination;
    std::span<float> gaps;
};

struct TypedVfxCounts
{
    std::uint32_t owner_mesh_count{};
    std::uint32_t ground_ring_count{};
    std::uint32_t ground_add_count{};
    std::uint32_t ground_quad_count{};
    std::uint32_t gap_write_index{};
};

// OIT ground rings grow from the front of the scratch, additive rings from the
// back; quad-drawn rings are partitioned ahead of the annulus mesh rings.
Result WriteTypedVfxCommands(const TypedVfxInputs &inputs, TypedVfxCounts &counts);

struct ParticleUploadInputs
{
    std::span<const ParticleSpawnCommand> spawns;
    Tick stateful_target{};
    double native_display_tick{};
    std::span<GpuParticleSpawnCommand> destination;
    std::span<std::uint32_t> owners;
};

struct ParticleUploadCounts
{
    std::uint32_t spawn_count{};
    std::uint32_t particle_count{};
};

ParticleUploadCounts PackParticleSpawns(const ParticleUploadInputs &inputs);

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

// Appends admitted VFX point lights after a copy of the scene lights; leaves
// owned_lights empty when none is admitted.
void AppendVfxLights(const VfxLightInputs &inputs, std::vector<VfxLightCandidate> &candidates,
    std::vector<LightView> &owned_lights, std::vector<std::uint64_t> &transient_ids);

struct VfxDistortionInputs
{
    const VfxViewCull &cull;
    std::span<const VfxDistortionInput> sources;
    std::span<const float> gap_angles;
    std::uint32_t limit{};
    float coverage_limit{};
    std::span<GpuDistortion> destination;
    std::span<float> gaps;
};

// Gap angles continue at gap_write_index after the ground ring gaps.
std::uint32_t WriteVfxDistortions(const VfxDistortionInputs &inputs,
    std::vector<VfxDistortionCandidate> &candidates, std::uint32_t &gap_write_index);

struct VfxDecalInputs
{
    const VfxViewCull &cull;
    std::span<const VfxDecalInput> sources;
    std::uint32_t limit{};
    std::span<GpuDecal> destination;
};

std::uint32_t WriteVfxDecals(const VfxDecalInputs &inputs);
} // namespace hs
