#pragma once

#include "renderer_impl.hpp"
#include "renderer_archer_palette.hpp"
#include "renderer_frame_visibility.hpp"
#include "renderer_monster_lod.hpp"
#include "renderer_virtual_shadow.hpp"

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace hs
{
struct StaticShadowCasterBatch
{
    static constexpr std::size_t kGeometryCount = kEnvironmentMaterialNames.size() + 1;
    struct Binding
    {
        const GeometryPageGpu *page{};
        ID3D12PipelineState *pipeline{};
        UINT material{};
        VirtualShadowFrontend frontend{};
        std::uint64_t key{};
        std::uint32_t source_material{UINT32_MAX};
    };
    std::shared_ptr<const StaticRenderScene> source;
    std::uint32_t generation{};
    float density{}, wind_radius{};
    std::uint64_t revision{};
    std::array<std::uint64_t, kGeometryCount> geometry{};
    std::array<std::uint32_t, kGeometryCount> passes{};
    std::array<std::array<float, 4>, kGeometryCount> caster_spheres{};
    std::array<std::array<float, 6>, kGeometryCount> receiver_bounds{};
    std::shared_ptr<const render_data::AdmittedSceneHlod> receiver_hlod_scene;
    std::vector<VirtualShadowCaster> records;
    std::vector<ShadowSwayCaster> sway_casters;
    std::vector<ShadowCasterKey> keys;
    std::vector<Binding> bindings;
    std::bitset<kAuthoredMaterialNames.size()> opacity_materials;
    std::vector<VirtualShadowReceiver> receivers;
    std::vector<ShadowSurfaceReceiver> surface_receivers;
    std::optional<ShadowSurfaceReceiver> surface_aggregate;
    bool settled{}, mesh_shader{};
};

// Light-space windows of every view's cascades, or none when a view's cascade
// facts cannot be prepared.
void CollectCsmLodWindows(std::span<const RenderViewSample> views,
    DirectX::XMFLOAT3 sun_direction, float distance, std::uint32_t resolution,
    std::vector<MonsterLodShadowWindow> &windows);

// Clipmap windows of every view that owns virtual shadow storage, or none when
// a view's clipmap facts cannot be prepared.
template<class VirtualShadowsForView>
void CollectVsmLodWindows(std::span<const RenderViewSample> views,
    DirectX::XMFLOAT3 sun_direction, float shadow_distance, VirtualShadowsForView virtual_shadows_for,
    std::vector<MonsterLodShadowWindow> &windows)
{
    windows.clear();
    for (const auto &view : views)
    {
        const VirtualShadowSystem &shadows = virtual_shadows_for(view.id);
        if (!shadows.AllocatedBytes()) continue;
        const DirectX::XMFLOAT3 eye{view.camera.position.x, view.camera.position.y, view.camera.position.z};
        VirtualShadowViewFacts facts;
        if (!PrepareVirtualShadowViewFacts(sun_direction, eye,
                VirtualShadowClipmapExtents(shadow_distance, view.far_plane), shadows.ActiveVirtualSide(), facts))
        {
            windows.clear();
            return;
        }
        for (std::size_t level = 0; level < kVirtualShadowLevels; ++level)
        {
            const auto &window = facts.windows[level]; const auto &clip = facts.clipmaps[level];
            const double guard = double(kVirtualShadowGuard) * clip.y;
            windows.push_back({{facts.right.x, facts.right.y, facts.right.z}, {facts.up.x, facts.up.y, facts.up.z},
                double(window.x) * clip.x - guard, double(window.y) * clip.x - guard,
                double(window.x + window.z) * clip.x + guard, double(window.y + window.z) * clip.x + guard, clip.y});
        }
    }
}

struct CascadedShadowSceneReads
{
    ResourceVersion geometry_records, material_parameters, hero_bindings, dynamic_instances, skin_cache,
        contact_map, static_instances, static_refs, static_visible_refs, static_draw_args,
        dynamic_visible_refs, dynamic_draw_args;
    bool skinned_instances{}, static_instances_buffer{}, static_refs_buffer{};
};

void DeclareCascadedShadowSceneReads(PassBuilder &pass, const CascadedShadowSceneReads &reads);

using GeometryPasses = std::array<std::array<std::uint32_t, 4>, kGpuVisibilityBucketCount>;

struct ShadowBinding
{
    const GeometryPageGpu *page{};
    ID3D12PipelineState *pipeline{};
    UINT material{};
    bool immutable{};
    std::uint32_t source_material{UINT32_MAX};
};

using EnvironmentSurfaceBounds = std::array<std::array<float, 6>, kEnvironmentMaterialNames.size()>;

// Union of the three LOD boxes of each environment family.
[[nodiscard]] EnvironmentSurfaceBounds MergeEnvironmentSurfaceBounds(std::span<const EnvironmentMeshGpu> meshes);

struct ShadowSurfaceInputs
{
    const EnvironmentSurfaceBounds &environment_bounds;
    std::span<const GeometryMaterialDomains, kGpuVisibilityBucketCount> material_domains;
    const ArcherPalettes &archer_palettes;
    std::span<const PreparedArcherPalette> prepared_archer_palettes;
    const render_data::GeometryBounds &archer_bounds;
    std::uint32_t archer_bone_count{};
    std::span<const MonsterAsset, 6> monster_assets;
    const DynamicSkinRows &dynamic_skin;
    std::span<const std::uint16_t> ordered_monster_lods;
    const render_data::GeometryBounds &projectile_bounds;
    const render_data::GeometryBounds &procedural_bounds;
    float wind_radius{};
};

struct StaticShadowSurfaceInputs
{
    const ShadowSurfaceInputs &surfaces;
    std::span<const RenderInstance> instances;
    std::span<const GpuStaticDrawRef> leaf_refs;
    std::span<const RenderInstance> hlod_instances;
    // Present with HLOD instances; indexed like them.
    const std::vector<render_data::SceneHlodProxy> *hlod_proxies{};
};

// Retains all static draw bounds once in the immutable batch, including
// shadow-off surfaces and HLOD proxies.
[[nodiscard]] Result CollectStaticShadowSurfaces(const StaticShadowSurfaceInputs &inputs,
    StaticShadowCasterBatch &batch);

struct StaticShadowSignatureInputs
{
    std::shared_ptr<const StaticRenderScene> scene;
    std::uint32_t generation{};
    std::shared_ptr<const render_data::AdmittedSceneHlod> receiver_hlod_scene;
    float density{}, wind_radius{};
    bool mesh_shader{};
    std::span<const std::pair<std::size_t, std::size_t>> environment_ranges;
    std::pair<std::size_t, std::size_t> ground_range{};
    std::span<const GeometryPageGpu *const, kGpuVisibilityBucketCount> pages;
    const GeometryPasses &static_passes;
    std::uint32_t ground_pass{};
    const GeometryPageGpu &procedural;
    const EnvironmentSurfaceBounds &environment_bounds;
};

[[nodiscard]] StaticShadowCasterBatch MakeStaticShadowSignature(const StaticShadowSignatureInputs &inputs);

struct ShadowGroupTemplate
{
    ID3D12PipelineState *pipeline{};
    VirtualShadowFrontend frontend{};
};

struct ShadowCasterGeometryInputs
{
    std::span<const GeometryPageGpu *const, kGpuVisibilityBucketCount> pages;
    // One per visibility bucket, then the procedural page.
    std::span<const ShadowGroupTemplate, kGpuVisibilityBucketCount + 1> group_templates;
    const GeometryPasses &static_passes;
    const GeometryPasses &dynamic_passes;
    std::uint32_t ground_pass{}, dynamic_terrain_pass{}, procedural_pass{};
    const GeometryPageGpu &procedural;
    std::span<const std::uint32_t> material_parameter_bases;
};

struct ShadowGroupTable
{
    std::vector<VirtualShadowDrawGroup> &groups;
    std::vector<ShadowBinding> &bindings;
    // Dynamic, then immutable group per binding selector.
    std::array<std::array<UINT, kGpuVisibilityBucketCount + 2>, 2> indices;
};

struct StaticShadowCasterInputs
{
    const ShadowCasterGeometryInputs &geometry;
    std::span<const RenderInstance> instances;
    std::span<const GpuStaticDrawRef> leaf_refs;
    std::span<const ShadowCasterKey> keys;
    // Null for a new session.
    const StaticShadowCasterBatch *previous{};
    float wind_radius{};
};

// Builds the immutable caster membership. Previous members without a current
// key come back as absent casters in key order.
[[nodiscard]] Result CollectStaticShadowCasters(const StaticShadowCasterInputs &inputs,
    std::span<StaticDrawData::ShadowBase> bases, ShadowGroupTable &groups, StaticShadowCasterBatch &batch,
    std::vector<VirtualShadowCaster> &removed);

struct StaticShadowRebindInputs
{
    const ShadowCasterGeometryInputs &geometry;
    std::span<const RenderInstance> instances;
    std::span<const GpuStaticDrawRef> refs;
    const StaticShadowCasterBatch &previous;
    float wind_radius{};
};

// Rebinds the retained membership to current geometry and pipelines.
[[nodiscard]] Result RebindStaticShadowCasters(const StaticShadowRebindInputs &inputs,
    std::span<StaticDrawData::ShadowBase> bases, ShadowGroupTable &groups, StaticShadowCasterBatch &batch);

struct DynamicShadowCasterInputs
{
    const ShadowCasterGeometryInputs &geometry;
    const ShadowSurfaceInputs &surfaces;
    std::span<const RenderInstance> instances;
    std::span<const GpuStaticDrawRef> refs;
    std::span<const GpuInstance> scene_instances;
    const PersistentGpuSceneSlots &scene_slots;
    const ShadowCasterMap &previous;
    std::uint64_t preparation_epoch{};
    bool new_session{};
};

struct DynamicShadowCasterOutputs
{
    ShadowCasterMap &current;
    std::vector<VirtualShadowCaster> &casters;
    std::vector<ShadowSurfaceReceiver> &surface_receivers;
    std::vector<VirtualShadowReceiver> &receivers;
    std::bitset<kAuthoredMaterialNames.size()> &opacity_materials;
};

// Previous casters without a current key come back as absent casters in key order.
[[nodiscard]] Result CollectDynamicShadowCasters(const DynamicShadowCasterInputs &inputs, ShadowGroupTable &groups,
    const DynamicShadowCasterOutputs &outputs);
} // namespace hs
