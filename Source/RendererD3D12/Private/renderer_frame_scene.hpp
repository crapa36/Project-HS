#pragma once

#include "renderer_impl.hpp"
#include "renderer_archer_palette.hpp"
#include "renderer_entity_surface.hpp"
#include "renderer_monster_lod.hpp"
#include "renderer_vfx_candidates.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace hs
{
inline bool UsesTerrainSection(RenderMesh mesh)
{
    return mesh == RenderMesh::Ground || mesh == RenderMesh::DirtPatch || mesh == RenderMesh::MeadowSurface;
}

[[nodiscard]] float PackSurfaceSlope(Float2 slope) noexcept;

inline bool IsMonsterMesh(RenderMesh mesh) noexcept
{
    return mesh >= RenderMesh::MonsterMelee && mesh <= RenderMesh::BossFinal;
}

struct GrassContactInputs
{
    // The first ordered Archer, or null without one.
    const RenderInstance *player{};
    std::span<const RenderInstance> monsters;
    const std::array<DirectX::XMFLOAT4, 32> &previous_benders;
    DirectX::XMFLOAT4 previous_state{};
    bool previous_reset{};
    std::span<const WaterRipple> ripples;
    std::chrono::nanoseconds simulation_time{};
    std::optional<std::chrono::nanoseconds> contact_time;
    Float2 contact_position{};
    float player_ground_offset{};
    bool new_session{}, main_view{};
};

struct GrassContactFrame
{
    float visibility_radius{};
    // The main view stamps the contact map; a restart clears it first.
    bool advance_contact{}, contact_restart{};
};

GrassContactFrame WriteGrassContactConstants(const GrassContactInputs &inputs, FrameConstants &constants);

struct MonsterProjectionInputs
{
    std::span<const RenderInstance> instances;
    // Poses by original snapshot ordinal, reached through each instance's ordinal.
    std::span<const AnimationPoseRef *const> poses_by_source;
    std::span<const std::uint32_t> original_source_ordinals;
    std::span<const MonsterAsset> assets;
    const MonsterLodPreparedConsumers &consumers;
};

// Projections of monsters whose certified clip bounds enclose the sampled pose.
// Blended, named-clip and uncertified monsters keep LOD 0 and get no entry.
void CollectMonsterProjections(const MonsterProjectionInputs &inputs, std::vector<MonsterProjection> &projections);

struct MonsterLodSelectionInputs
{
    std::span<const MonsterProjection> projections;
    std::span<const RenderInstance> instances;
    std::span<const std::uint32_t> original_source_ordinals;
    std::span<const MonsterAsset> assets;
    const std::array<std::array<GeometryPageGpu, 2>, 6> &reduced_geometry;
    const ResidencyManager &residency;
    // Skin ranges of the last submitted canonical frame; null before the first.
    const SkinVertexRanges *previous_skin{};
};

// Writes the LOD of each projected monster. Only reduced pages resident now
// are eligible; a coarser LOD than last frame's needs 25% more headroom.
void SelectMonsterLods(const MonsterLodSelectionInputs &inputs, std::span<std::uint16_t> selected_lods);

struct SkinCullInputs
{
    std::span<const RenderViewSample> views;
    Float3 sun_direction{};
    float shadow_distance{};
    std::uint32_t csm_resolution{};
    std::span<const MonsterLodPreparedLocalLight> local_shadow_consumers;
};

struct DynamicSkinInputs
{
    std::span<const RenderInstance> instances;
    std::span<const std::uint32_t> ordered_source_indices;
    std::span<const std::uint32_t> original_source_ordinals;
    std::span<const std::uint16_t> ordered_lods;
    std::span<const std::uint64_t> attachment_ids;
    std::span<const AnimationPoseRef *const> poses_by_source;
    const ArcherPoseLookup &archer_pose;
    std::span<const DynamicTerrainSection> terrain_sections;
    std::size_t static_terrain_section_count{};
    std::span<const MonsterAsset, 6> monster_assets;
    std::span<const std::array<GeometryPageGpu, 2>, 6> monster_reduced_geometry;
    const GeometryPageGpu &archer_geometry;
    std::span<const float> environment_variant_radii;
    float archer_ground_offset{};
    // Null unless the previous deformation frame is a valid history source.
    const SkinVertexRanges *previous_ranges{};
    std::uint32_t previous_vertex_stride{};
    std::uint64_t previous_vertex_bytes{};
    bool history_reset{};
    bool non_view_consumer{};
    const SkinCullInputs &cull;
};

// Packs every ordered instance and reserves skin cache ranges for the skinned
// instances some view, shadow or attachment can observe.
[[nodiscard]] Result PrepareDynamicSkins(const DynamicSkinInputs &inputs, SkinCache &history,
    DynamicSkinRows &rows, std::span<GpuInstance> gpu_instances, SkinVertexRanges &ranges);

struct DynamicSceneReconcileInputs
{
    std::span<const RenderInstance> instances;
    std::span<const GpuInstance> gpu_instances;
    std::span<const std::uint32_t> ordered_source_indices;
    std::span<const std::uint32_t> original_source_ordinals;
    const EntitySurfaceFrame &entity_surfaces;
    // Empty without a previous instance snapshot.
    std::span<const InstanceHistory> previous_identities;
    std::uint32_t previous_skin_vertex_stride{};
    // Indexed by persistent slot.
    std::byte *view_skins{};
    bool new_session{};
};

struct DynamicSceneReconcile
{
    bool have_skinned_instances{};
    bool reads_previous_instance_scene{};
};

// Keeps transform, material and deformation payloads in stable GPU slots; draw
// order, LOD fade and draw flags go to the per-frame draw reference stream.
[[nodiscard]] Result ReconcileDynamicScene(const DynamicSceneReconcileInputs &inputs, PersistentGpuSceneSlots &slots,
    DynamicSkinRows &rows, std::span<GpuStaticDrawRef> draw_refs, DynamicSceneReconcile &reconcile);

struct StaticDrawInputs
{
    std::span<const RenderInstance> instances;
    std::uint32_t generation{};
    float foliage_density{};
};

// Leaf references per environment family, then the static ground. All three
// LOD buckets of a family share its reference range.
[[nodiscard]] Result BuildStaticDrawData(const StaticDrawInputs &inputs, StaticDrawData &draws);

constexpr std::uint32_t kMaxDistortions = 32;
constexpr std::uint32_t kMaxDecals = VfxDecalCandidates::kCapacity;
constexpr std::size_t kMaxFresnelShells = 32;

struct FrameUploadInputs
{
    std::size_t instance_count{};
    std::size_t entity_surface_bytes{};
    std::size_t particle_spawn_count{};
    std::span<const VfxGroundSpawnInput> ground_spawns;
    std::size_t flash_spawn_count{}, owner_mesh_count{};
    std::size_t ribbon_update_count{}, ribbon_output_count{};
    std::span<const VfxDistortionInput> distortions;
    std::size_t fresnel_count{};
    std::size_t archer_instance_count{};
    std::uint32_t archer_bone_count{};
    std::size_t dynamic_slot_count{};
};

struct FrameUploadLayout
{
    std::size_t dynamic_scene_staging_capacity{};
    std::size_t particle_spawn_data_offset{}, particle_owner_data_offset{};
    std::size_t ground_ring_data_offset{}, flash_data_offset{}, owner_mesh_data_offset{};
    std::size_t ribbon_update_offset{}, ribbon_output_offset{};
    std::size_t ground_gap_offset{}, ground_gap_count{};
    std::size_t distortion_data_offset{}, decal_data_offset{}, fresnel_data_offset{};
    std::size_t dynamic_ref_data_offset{};
    std::size_t visibility_range_offset{}, dynamic_visibility_range_offset{}, retest_visibility_range_offset{};
    std::size_t archer_palette_data_offset{}, archer_palette_stride{}, archer_palette_bytes{};
    std::size_t view_skin_data_offset{}, view_skin_slot_capacity{};
    std::size_t required_upload_size{};
};

[[nodiscard]] Result PlanFrameUpload(const FrameUploadInputs &inputs, FrameUploadLayout &layout);
} // namespace hs
