#pragma once

#include "renderer_impl.hpp"
#include "renderer_archer_palette.hpp"
#include "renderer_frame_graph.hpp"
#include "renderer_frame_lighting.hpp"
#include "renderer_frame_post.hpp"
#include "renderer_frame_scene.hpp"
#include "renderer_frame_shadows.hpp"
#include "renderer_frame_visibility.hpp"
#include "renderer_streaming_demand.hpp"
#include "renderer_view_bindings.hpp"

#include <hs/render_data/render_package.hpp>

#include <array>
#include <bitset>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <memory_resource>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

struct ImDrawData;

// State of one rendered view. RenderView owns every struct by value until the graph has executed, so
// pass callbacks may refer to these structs but never to locals of the stage that registered them.
namespace hs
{
using RendererImpl = D3D12Renderer::Impl;

struct FrameSetup
{
    RendererImpl &renderer;
    const RenderPackage &input;
    const RenderViewSample &view_input;
    std::span<const RenderViewSample> views;
    float delta_seconds{};
    RendererImpl::OwnedView &owned_view;
    std::uint32_t frame_slot{}, output_index{};
    FrameContext &frame;
    VisibilityFrameBuffers &visibility_frame;
    const RendererImpl::VolumetricMediaData *volumetric_data{};
    RendererFeaturePlan active_features;
    bool use_visibility{};
    bool full_timing_capture{};
};

struct FrameTimings
{
    RendererCpuTimings cpu;
    CpuStageClock clock;
    CpuStageClock::time_point scene_gpu_start{}, scene_lap{}, graph_lap{}, graph_resource_lap{};
    std::chrono::steady_clock::time_point recording_start{};
    std::uint64_t early_scene_prepare_us{};
};

struct FrameLights
{
    std::span<const LightView> scene;
    std::optional<LightView> primary_sun;
    LightView sun{};
};

struct FrameHistory
{
    bool scene_new_session{}, new_session{}, motion_reset{};
    bool scene_lease_changed{}, view_scene_changed{};
    bool view_valid{};
    std::shared_ptr<RendererImpl::SubmittedInstanceFrame> instances;
    RendererImpl::CanonicalSkinFrame *skin{};
    bool skin_valid{};
};

struct FrameCamera
{
    DirectX::XMVECTOR eye{}, target{}, direction{}, up{};
    DirectX::XMFLOAT3 position{};
    float distance{};
    DirectX::XMMATRIX view{}, projection{}, jitter_translation{}, relative_view{}, relative_clip{};
    DirectX::XMFLOAT2 jitter{};
    DirectX::XMFLOAT4X4 relative_inverse_view_projection{}, lod_view{}, lod_projection{};
};

struct FrameScene
{
    std::shared_ptr<const StaticRenderScene> static_scene;
    std::span<const RenderInstance> hlod_instances;
    std::optional<StaticDrawData> empty_static_draws;
    StaticDrawData *static_draws{};
    std::array<ClusterCutInput, kEnvironmentMaterialNames.size()> cluster_inputs{};
    std::array<bool, kEnvironmentMaterialNames.size()> cluster_active{};
    std::array<std::pair<std::size_t, std::size_t>, kEnvironmentVisibilityBucketCount> environment_ranges{};
    std::array<std::pair<std::size_t, std::size_t>, 18> monster_ranges{};
    std::pair<std::size_t, std::size_t> archer_range{}, projectile_range{};
    bool authored_materials{}, masked_materials{};
};

struct FrameInstances
{
    ArcherPoseLookup archer_pose;
    ArcherPalettes archer_palettes;
    GrassContactFrame grass_contact;
    SkinVertexRanges skin_ranges;
    std::shared_ptr<RendererImpl::SubmittedInstanceFrame> current;
    std::shared_ptr<RendererImpl::CanonicalSkinFrame> staged_skin;
    GpuSceneTableLayout scene_layout;
    D3D12_GPU_VIRTUAL_ADDRESS scene_address{};
    std::size_t slot_count{};
    bool skinned{}, reads_previous_scene{}, separate_previous_scene{};
};

struct FrameGeometry
{
    VisibilityRanges visibility;
    std::array<GpuStaticVisibilityRange, kGpuVisibilityBucketCount + 1> retest_ranges{};
    std::array<const GeometryPageGpu *, kGpuVisibilityBucketCount> pages{};
    GeometryPasses static_passes{}, dynamic_passes{};
    std::array<std::uint32_t, kGpuVisibilityBucketCount> retest_passes{};
    std::array<std::uint32_t, 4> ground_passes{}, dynamic_terrain_passes{}, procedural_passes{};
    std::array<std::array<std::uint32_t, 4>, kItemShapeCount> item_passes{};
    std::uint32_t projectile_pass{};
    std::uint32_t terrain_material{};
    ID3D12PipelineState *terrain_pipeline{};
    std::uint32_t static_chunk_groups{}, dynamic_chunk_groups{};
    ClusterFrameRecordData cluster_record;
    ClusterFrameGraph cluster_graph;
    HlodRuntimeFrameRecordData hlod_record;
    HlodFrameGraph hlod_graph;
};

struct FrameStreaming
{
    CompletionSet completed, upload_completion;
#if defined(HS_DEVELOPMENT_TOOLS)
    GraphExecutionStats upload_stats, upload_prepare_stats;
#endif
    bool submit_started{};
};

struct FrameUploads
{
    bool static_scene{}, static_refs{}, dynamic_scene{}, environment_geometry{};
};

struct FrameDescriptors
{
    ViewDescriptorHeaps heaps;
    ViewRootBindings bindings;
    D3D12_VIEWPORT viewport{}, output_viewport{};
    D3D12_RECT scissor{}, output_scissor{};
    D3D12_CPU_DESCRIPTOR_HANDLE render_targets{};
    UINT render_target_stride{};
    D3D12_CPU_DESCRIPTOR_HANDLE back_buffer_rtv{}, dsv{}, readonly_dsv{};
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, 8> surface_rtvs{};
    std::uint32_t surface_target_count{};
    std::uint32_t temporal_read_index{}, temporal_write_index{};
    D3D12_GPU_VIRTUAL_ADDRESS upload_address{};
    ID3D12Resource *static_ref_resource{};
    bool initialize_temporal_targets{};

    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE RenderTarget(std::uint32_t index) const noexcept
    {
        return {render_targets.ptr + static_cast<SIZE_T>(index) * render_target_stride};
    }
};

struct FrameShadows
{
    ShadowCasterMap current_casters;
    std::shared_ptr<StaticShadowCasterBatch> static_batch;
#if defined(HS_DEVELOPMENT_TOOLS)
    bool membership_build_pending{}, binding_rebind_pending{};
#endif
    std::bitset<kAuthoredMaterialNames.size()> opacity_materials;
    VirtualShadowInputs virtual_inputs;
    VirtualShadowFramePlan virtual_plan;
    VirtualShadowOutputs virtual_outputs;
    LocalShadowFramePlan local_plan;
    LocalShadowOutputs local_outputs;
    bool csm_required{};
};

struct FrameLighting
{
    AmbientOcclusionConstants ambient_constants;
    std::array<LocalProbePageRevision, kEnvironmentMaterialNames.size() + 1> probe_page_revisions;
    LocalProbeRuntimeFrameInputs local_probe_inputs;
    LocalProbeRuntimeFramePlan local_probe_plan;
    VolumetricCamera volumetric_camera, volumetric_previous_camera;
    VolumetricRevisions volumetric_revisions{};
    bool overlap_ao_csm{};
    D3D12_CPU_DESCRIPTOR_HANDLE opaque_hdr_srv{};
    LightingProbeOutputs probe_outputs;
    LightListOutputs light_outputs;
    LocalProbeOutputs local_probe_outputs;
    AdaptiveShadingOutputs adaptive_outputs;
    AmbientOcclusionOutputs ambient_outputs;
    VolumetricOutputs volumetric_outputs;

    [[nodiscard]] LightingReads Reads(const FrameShadows &shadows) const noexcept
    {
        return {.local_shadows = shadows.local_outputs, .local_probes = local_probe_outputs,
            .virtual_shadows = shadows.virtual_outputs, .probe = probe_outputs, .lights = light_outputs};
    }
};

struct FrameTranslucency
{
    TranslucencyCoverage coverage{};
    bool capture_diagnostics{};
    LayeredTranslucencyOutputs outputs;
};

struct FramePost
{
    bool temporal_enabled{}, reconstruction{}, color_grading{}, fxaa_identity{};
    std::uint32_t half_width{}, half_height{}, quarter_width{}, quarter_height{};
    D3D12_GPU_DESCRIPTOR_HANDLE tone_map_input{}, fxaa_input{};
    ScreenOverlayOutputs screen_overlay;
    ReconstructionGuidesOutputs reconstructed;
};

struct FrameUi
{
    bool redraw{};
    DevToolsDebugCommand command;
#if defined(HS_DEVELOPMENT_TOOLS)
    PreviewEditValues preview;
    ImDrawData *devtools_draw_data{};
#endif
};

struct GeometryStreamUploadGraph
{
    RendererImpl::EnvironmentGeometryStream *stream{};
    BufferHandle buffer{};
    ResourceVersion version{};
};

struct FrameResources
{
    alignas(std::max_align_t) std::array<std::byte, 24 * 1024> scratch;
    std::pmr::monotonic_buffer_resource arena{scratch.data(), scratch.size()};
    std::pmr::unordered_map<ID3D12Resource *, ResourceHandle> canonical_textures{&arena};
    std::pmr::vector<const TextureStreamingGraphBinding *> material_textures{&arena}, terrain_textures{&arena};
    std::pmr::vector<GeometryStreamUploadGraph> geometry_uploads{&arena};
    std::pmr::vector<GeometryPageGraph> geometry_pages{&arena};
    FrameGraphImports imports;
    MaterialSamplingReads material_sampling;
    TextureHandle environment_brdf_lut{}, bloom_half{}, bloom_quarter{}, bloom_half_combined{}, back_buffer{};
    BufferHandle contact_map{}, dynamic_instances{}, previous_instances{}, static_instances{}, static_refs{};
    BufferHandle skin_cache{}, skin_bounds{}, previous_skin_cache{}, current_hzb{}, ssr_hierarchy{};
    BufferHandle dynamic_lod_prefix{}, static_lod_prefix{};
    GpuLodStateBuffer *static_lod_state{};
    AllocationResource *ssr_hierarchy_allocation{};
    ID3D12Resource *opaque_hdr{}, *composite_hdr{};
    std::uint32_t hzb_write_index{};
    bool initialize_dynamic_lod{}, initialize_static_lod{};

    FrameResources(RenderGraphBuilder &graph, ID3D12Device *device)
        : imports{.graph = graph, .device = device, .canonical_textures = canonical_textures,
              .imported = decltype(FrameGraphImports::imported){&arena}}
    {
    }
    FrameResources(const FrameResources &) = delete;
    FrameResources &operator=(const FrameResources &) = delete;
};

struct FrameVersions
{
    ResourceVersion feedback_requests, terrain_sections, material_parameters, mesh_material_bindings;
    ResourceVersion dynamic_lod, static_lod, geometry_records, contact_map;
    ResourceVersion dynamic_instances, previous_instances, static_instances, static_refs;
    ResourceVersion skin_cache, skin_bounds, previous_skin_cache;
    ResourceVersion static_visible_refs, static_draw_args, dynamic_visible_refs, dynamic_draw_args;
    ResourceVersion static_rejected_refs, static_rejected_args, static_retest_refs, static_retest_args;
    ResourceVersion previous_hzb, current_hzb, ssr_hierarchy, shadow, depth;
    ResourceVersion gbuffer_base, gbuffer_normal, gbuffer_metadata, gbuffer_material, gbuffer_motion,
        gbuffer_surface_history;
    std::array<ResourceVersion, 2> material_sidecars{};
    ResourceVersion visibility_ids, visibility_face, raster_records;
    ResourceVersion visibility_pixels, visibility_counts, visibility_args;
    ResourceVersion hdr, raw_hdr, volumetric_source_hdr, subsurface_diffuse, environment_specular;
    ResourceVersion oit_accumulation, oit_revealage, composite_hdr, raw_composite, screen_overlay_gradient;
    ResourceVersion temporal_read, temporal_write, exposure, bloom_half, bloom_quarter, bloom_half_combined;
    ResourceVersion post_a, post_b, display_linear, ui, back_buffer;

    [[nodiscard]] SurfaceVersionRefs Surface(std::uint32_t sidecar_count) noexcept
    {
        return {.visibility_ids = visibility_ids, .visibility_face = visibility_face,
            .visibility_counts = visibility_counts, .base = gbuffer_base, .normal = gbuffer_normal,
            .metadata = gbuffer_metadata, .material = gbuffer_material, .motion = gbuffer_motion,
            .surface_history = gbuffer_surface_history, .depth = depth,
            .sidecars = std::span(material_sidecars).first(sidecar_count)};
    }
};

struct FrameSubmission
{
    std::optional<PresentationInputsReusable> presentation_inputs_reusable;
    CompletionSet completed;
    bool output_dependency_interval{};
    GpuTimingMode timing_mode{GpuTimingMode::Off};
    std::uint32_t timing_query_pairs{};
    GraphExecutionOptions options;
    GraphExecutionStats graph_stats;
    std::uint64_t submit_qpc{}, present_begin_qpc{};
#if defined(HS_DEVELOPMENT_TOOLS)
    RendererStreamlinePresentCount present_count;
#endif

    [[nodiscard]] bool CollectsGpuTiming() const noexcept { return timing_mode != GpuTimingMode::Off; }
};

// Closes HLOD work whose frame failed after its passes were registered.
struct PendingHlodFrame
{
    RendererImpl &renderer;
    FrameContext &frame;
    HlodFrameGraph &state;
    bool completed{};

    ~PendingHlodFrame();
};

// Closes every registered service whose frame failed before its commit.
struct PendingFrameEffects
{
    RendererImpl &renderer;
    RendererImpl::OwnedView &view;
    FrameContext &frame;
    CompletionSet completion;
    bool ambient{}, reconstruction{}, diffusion{}, reflections{}, transparency{}, probe{}, hdr_post{}, lights{}, shadows{};
    bool local_probes{}, volumetrics{}, presentation{}, local_shadows{}, screen_overlay{}, adaptive{};
    std::shared_ptr<const StaticRenderScene> probe_scene;
    render_data::SceneProbeRevisions probe_revisions;

    ~PendingFrameEffects();
};
}
