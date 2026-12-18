#pragma once

#include "renderer_impl.hpp"

#include <array>
#include <bitset>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace hs
{
// Software streaming demand is independent of GPU draw compaction. Each view
// is the camera frustum at 0, then the active shadow cascades.
struct StreamingDemandViews
{
    std::array<std::array<DirectX::XMFLOAT4, 6>, kGpuVisibilityViewCount> planes{};
    std::array<std::array<float, kGpuVisibilityViewCount>, 6> plane_lengths{};
    std::array<GeometryDemandView, kGpuVisibilityViewCount> views{};
    std::uint32_t count{};
    [[nodiscard]] std::uint32_t ActiveMask() const noexcept { return (1u << count) - 1u; }
};
[[nodiscard]] Result BuildStreamingDemandViews(const FrameConstants &constants,
    DirectX::FXMMATRIX camera_view_projection, const DirectX::XMFLOAT4X4 &camera_view,
    std::uint32_t count, StreamingDemandViews &views);
// GPU cluster refinement and HLOD selection cull against the same active views.
// hlod_views is empty when this view has no enabled HLOD frame.
void WriteClusterDemandViews(const StreamingDemandViews &views, const FrameConstants &constants,
    std::span<const std::uint32_t> material_parameter_bases, bool mesh_shader_enabled,
    std::span<ClusterCutInput> cluster_inputs, std::span<GpuHlodView> hlod_views);

// Immutable static-scene facts streaming demand reads; empty without a static scene.
struct StaticStreamingSource
{
    std::span<const RenderInstance> instances;
    std::span<const std::vector<GeometryDemandCell>> cells;
    std::span<const std::pair<std::size_t, std::size_t>> environment_ranges;
    float foliage_density{};
    bool ground_present{};
};

[[nodiscard]] Result UpdatePreferredTextures(PreferredTextureSet &preferred,
    const std::shared_ptr<const StaticRenderScene> &static_scene, const StaticStreamingSource &static_source,
    std::span<const RenderInstance> instances, std::span<const TextureStreamId> material_texture_ids,
    RendererTextureStreaming &textures);

// Camera and cascade error merged per environment ordinal before a family's
// finer resident page is requested.
struct EnvironmentGeometryDemand
{
    std::array<float, kEnvironmentMaterialNames.size()> error{};
    std::array<bool, kEnvironmentMaterialNames.size()> shadow_page{};
};
struct EnvironmentGeometryDemandInputs
{
    const StreamingDemandViews &views;
    const FrameConstants &constants;
    const DirectX::XMFLOAT4X4 &camera_view;
    std::span<const RenderInstance> instances;
    const StaticStreamingSource &static_source;
    const std::array<bool, kEnvironmentMaterialNames.size()> &cluster_active;
    std::span<const float> variant_radii;
    std::span<const EnvironmentMeshGpu> meshes;
    float wind_radius{};
    bool virtual_shadow_pages{};
};
[[nodiscard]] EnvironmentGeometryDemand AccumulateEnvironmentGeometryDemand(
    const EnvironmentGeometryDemandInputs &inputs);

struct MaterialTextureDemandInputs
{
    const StreamingDemandViews &views;
    const EnvironmentGeometryDemand &geometry;
    const FrameConstants &constants;
    std::span<const RenderInstance> instances;
    const StaticStreamingSource &static_source;
    std::span<const float> variant_radii;
    std::span<const TextureStreamId> material_texture_ids;
    std::span<const ShadowOpacityTexture> shadow_opacity_textures;
    std::bitset<kAuthoredMaterialNames.size()> shadow_opacity_materials;
    DirectX::XMFLOAT3 eye{};
    std::uint32_t render_width{}, render_height{};
    std::uint64_t package{};
    float wind_radius{};
    bool grid_floor_probe{}, environment_textures_ready{}, terrain_preferred{};
};
void DemandMaterialTextures(const MaterialTextureDemandInputs &inputs, RendererTextureStreaming &textures);
} // namespace hs
