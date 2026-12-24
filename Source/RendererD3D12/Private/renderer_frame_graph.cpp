#include "renderer_frame_graph.hpp"

#include "renderer_frame_stages.hpp"

#include <algorithm>
#include <cassert>
#include <ranges>
#include <string>

namespace hs
{
std::uint64_t ResourceWidth(const AllocationResource &owner) noexcept
{
    if (const auto *contract = owner.NativeContract()) return contract->description.Width;
    return owner.resource ? owner.resource->GetDesc().Width : 0;
}

Result BuildFinalGraph(RenderGraphBuilder &graph, ResourceVersion back_buffer,
    bool output_dependency_interval, bool output_ready, bool presentation)
{
    assert(!presentation || output_ready);
    if (output_dependency_interval)
        graph.AddPass(37u, "OutputDependencyIntervalBegin", QueueHint::Direct).SetExecute([](RenderPassContext &) {});
    if (output_dependency_interval || output_ready)
    {
        auto pass = graph.AddPass(38u,
            output_dependency_interval ? "OutputDependencyIntervalEnd" : "SourceRenderOutputReady", QueueHint::Direct);
        pass.Read(back_buffer, Access::Present);
        pass.SetExecute([](RenderPassContext &) {});
    }
    if (output_dependency_interval)
    {
        for (std::uint32_t pass = 0; pass < graph.PassCount(); ++pass)
        {
            const auto id = graph.DeclaredPassId(pass);
            if (id == 37 || id == 38) continue;
            graph.AddOrderingDependency(37, id);
        }
        graph.AddOrderingDependency(37, 38);
    }
    if (presentation) graph.AddOrderingDependency(904, 38);
    return Result::Success();
}

#if defined(HS_DEVELOPMENT_TOOLS)
void CalibrateQueueClocks(const RenderGraphQueueExecutor &executor, bool enabled,
    std::span<FrameContext::ClockAnchor> clocks)
{
    std::ranges::fill(clocks, FrameContext::ClockAnchor{});
    LARGE_INTEGER frequency{};
    if (!enabled || !QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) return;
    for (std::size_t index = 0; index < clocks.size(); ++index)
    {
        const auto hint = static_cast<QueueHint>(index);
        auto *native = executor.NativeQueue(hint);
        auto &clock = clocks[index];
        clock.gpu_frequency = executor.TimestampFrequency(hint);
        clock.cpu_frequency = static_cast<std::uint64_t>(frequency.QuadPart);
        clock.valid = native && clock.gpu_frequency && SUCCEEDED(native->GetClockCalibration(&clock.gpu, &clock.cpu));
    }
}
#endif

Result CollectTimestampPasses(const RenderGraphBuilder &graph, const RenderGraphQueueExecutor &executor,
    bool endpoints_only, std::vector<GpuPassTiming> &passes,
    std::optional<std::array<std::uint32_t, 2>> &endpoint_positions)
{
    if (endpoints_only) endpoint_positions.emplace();
    for (std::uint32_t slot = 0; slot < graph.PassCount(); ++slot)
    {
        const auto pass_id = graph.CompiledPassId(slot);
        std::string_view name;
        if (endpoints_only)
        {
            if (pass_id != 37 && pass_id != 38) continue;
            const auto pair = passes.size();
            if (pair >= 2 || pass_id != 37u + pair)
                return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                                       "Critical timing endpoints are duplicated or out of order.");
            (*endpoint_positions)[pair] = slot;
        }
        else
        {
            name = graph.CompiledPassName(slot);
            if (name.empty())
                return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                                       "RenderGraph compiled an unnamed diagnostic pass.");
        }
        const auto queue = graph.CompiledPassQueue(slot);
        passes.push_back({pass_id, std::string(name), static_cast<RenderQueue>(queue), 0,
            executor.TimestampFrequency(queue) != 0});
    }
    if (endpoints_only && passes.size() != 2)
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                               "Critical timing endpoints are missing from the compiled graph.");
    return Result::Success();
}

ResourceHandle FrameGraphImports::Import(AllocationResource &resource, Access initial, std::string_view name,
    ResourceKind kind)
{
    if (const auto existing = imported.find(&resource); existing != imported.end()) return existing->second;
    if (resource.allocation)
        if (auto certified = resource.EnsureNativeContract(device); !certified) certification_failed = true;
    if (kind == ResourceKind::Texture)
        if (const auto canonical = canonical_textures.find(resource.resource.Get());
            canonical != canonical_textures.end())
        {
            imported.emplace(&resource, canonical->second);
            return canonical->second;
        }
    const auto access = resource.graph_access == Access::Undefined ? initial : resource.graph_access;
    const ExternalResource external{resource.resource.Get(), resource.graph_completion, resource.graph_queue, {},
        resource.NativeContract()};
    const ResourceHandle handle = kind == ResourceKind::Buffer
            ? ResourceHandle(graph.ImportBuffer(external, access, name))
        : ResourceHandle(graph.ImportTexture(external, access, name));
    imported.emplace(&resource, handle);
    return handle;
}

void DeclareMaterialSampling(PassBuilder &pass, const MaterialSamplingReads &reads, bool feedback_writer,
    MaterialSampling domain, Access sampling)
{
    const bool opacity_only = domain == MaterialSampling::Opacity;
    for (const auto *binding : reads.material_textures)
        if (!opacity_only || binding->opacity_sampling) pass.Read(binding->sampled, sampling);
    if (!opacity_only)
    {
        for (const auto *binding : reads.terrain_textures) pass.Read(binding->sampled, sampling);
        if (reads.terrain_mips.resource) pass.Read(reads.terrain_mips, sampling);
    }
    if (reads.terrain_sections.resource) pass.Read(reads.terrain_sections, sampling);
    pass.Read(reads.texture_metadata, sampling);
    if (!opacity_only && reads.entity_surface_noise.resource)
    {
        pass.Read(reads.entity_surface_noise, sampling);
        pass.Read(reads.entity_surface_gradient, sampling);
        pass.Read(reads.entity_surface_stbn, sampling);
    }
    if (feedback_writer && reads.feedback_requests)
        RendererTextureFeedback::DeclareSampling(pass, *reads.feedback_requests);
}

void DeclareGeometryPageReads(PassBuilder &pass, std::span<const GeometryPageGraph> pages, bool skin_only)
{
    for (const auto &entry : pages)
    {
        if (skin_only)
        {
            const auto range = GeometryPageRangeOf(entry.page->page_slot);
            if (range == GeometryPageRange::Archer || range == GeometryPageRange::Monster ||
                range == GeometryPageRange::MonsterReduced)
                pass.Read(entry.version, Access::ComputeRead);
            continue;
        }
        pass.Read(entry.version, Access::VertexShaderRead);
    }
}

void CollectGeometryPageSlots(const FrameSetup &setup)
{
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    owned_view.scratch_geometry_page_slots.clear();
    std::array<bool, kClusterGeometryPageBegin> geometry_page_seen{};
    for (const auto &record : frame.geometry_draw_records_cpu)
    {
        if (record.page_slot >= geometry_page_seen.size() || !record.geometry_generation ||
            geometry_page_seen[record.page_slot]) continue;
        geometry_page_seen[record.page_slot] = true;
        owned_view.scratch_geometry_page_slots.push_back(record.page_slot);
    }
    std::ranges::sort(owned_view.scratch_geometry_page_slots);
}

Result CertifyBackBuffer(const FrameSetup &setup)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &back_buffer_contract = renderer.back_buffer_contracts[setup.output_index];
    auto &back_buffer_contract_device = renderer.back_buffer_contract_devices[setup.output_index];
    auto &back_buffer_contract_generation = renderer.back_buffer_contract_generations[setup.output_index];
    auto *native_back_buffer = renderer.back_buffers[setup.output_index].Get();
    if (!native_back_buffer)
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Current swapchain buffer is missing.");
    if (back_buffer_contract.native_resource != native_back_buffer ||
        back_buffer_contract_device != renderer.device.Get() ||
        back_buffer_contract.description.Width != owned_view.width ||
        back_buffer_contract.description.Height != owned_view.height ||
        back_buffer_contract.description.Format != owned_view.display_state.format)
    {
        ComPtr<IUnknown> resource_identity, owner_identity;
        if (FAILED(native_back_buffer->QueryInterface(IID_PPV_ARGS(&resource_identity))))
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Cannot certify the current swapchain buffer owner.");
        ComPtr<IUnknown> renderer_device_identity;
        if (FAILED(renderer.device->QueryInterface(IID_PPV_ARGS(&renderer_device_identity))))
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Cannot identify the renderer device for the output contract.");
        if (renderer.sdk_presentation.PresentationOwner() == SdkPresentationOwner::None)
            owner_identity = renderer_device_identity;
        else if (FAILED(native_back_buffer->GetDevice(IID_PPV_ARGS(&owner_identity))) ||
            renderer_device_identity.Get() != owner_identity.Get())
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Output buffer belongs to a different device.");
        auto &generation = back_buffer_contract_generation;
        if (++generation == 0) ++generation;
        back_buffer_contract = {};
        back_buffer_contract.native_resource = native_back_buffer;
        back_buffer_contract.resource_identity = resource_identity.Get();
        back_buffer_contract.device_identity = owner_identity.Get();
        back_buffer_contract.description = native_back_buffer->GetDesc();
        back_buffer_contract.generation = generation;
        back_buffer_contract.backing = NativeBackingKind::DxgiSwapchain;
        back_buffer_contract_device = renderer.device.Get();
    }
    return Result::Success();
}

Result ImportMaterialSampling(const FrameSetup &setup, FrameResources &resources, FrameVersions &versions)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto frame_slot = setup.frame_slot;
    auto &prepared_scene = renderer.prepared_scene_package;
    auto &imports = resources.imports;
    owned_view.scratch_texture_bindings.clear();

    const auto streaming_result = renderer.texture_streaming.ImportViews(renderer.graph, owned_view.scratch_texture_bindings);
    if (!streaming_result) return streaming_result;
    resources.canonical_textures.reserve(owned_view.scratch_texture_bindings.size());
    for (const auto &binding : owned_view.scratch_texture_bindings)
        if (binding.sampled.resource)
            resources.canonical_textures.emplace(renderer.texture_streaming.View(binding.texture).resource, binding.sampled.resource);
    ResourceVersion texture_metadata;
    const auto imported_feedback = renderer.texture_feedback.ImportMetadata(renderer.graph, frame_slot, texture_metadata);
    if (!imported_feedback) return imported_feedback;
    const auto clear_feedback = renderer.texture_feedback.AddClearPass(renderer.graph, frame_slot, versions.feedback_requests);
    if (!clear_feedback) return clear_feedback;
    resources.material_textures.reserve(owned_view.scratch_texture_bindings.size());
    resources.terrain_textures.reserve(renderer.terrain_plane_stream_ids.size());
    std::pmr::vector<std::uint8_t> texture_sampling_domains(owned_view.scratch_texture_bindings.size(), 0, &resources.arena);
    for (std::size_t plane = 0; plane < renderer.terrain_plane_stream_ids.size(); ++plane)
        texture_sampling_domains[renderer.terrain_plane_stream_ids[plane].value - 1u] =
            renderer.terrain_static_pages_current && renderer.terrain_plane_needed[plane] ? 2u : 1u;
    for (const auto &binding : owned_view.scratch_texture_bindings)
    {
        if (!binding.sampled.resource) continue;
        const auto domain = texture_sampling_domains[binding.texture.value - 1u];
        if (domain == 0u)
            resources.material_textures.push_back(&binding);
        else if (domain == 2u)
            resources.terrain_textures.push_back(&binding);
    }
    imports.imported.reserve(128);
    if (renderer.terrain_frame_sections[frame_slot].resource)
        versions.terrain_sections = renderer.graph.Version(imports.Buffer(renderer.terrain_frame_sections[frame_slot],
            Access::ShaderRead, "TerrainSurfaceSections"));
    resources.material_sampling = {.material_textures = resources.material_textures,
        .terrain_textures = resources.terrain_textures, .terrain_sections = versions.terrain_sections,
        .texture_metadata = texture_metadata, .feedback_requests = &versions.feedback_requests};
    if (renderer.terrain_frame_mips[frame_slot].resource)
        resources.material_sampling.terrain_mips = renderer.graph.Version(imports.Buffer(renderer.terrain_frame_mips[frame_slot],
            Access::ShaderRead, "TerrainSurfaceMipMetadata"));
    resources.environment_brdf_lut = imports.Texture(
        renderer.environment_brdf_lut, Access::ShaderRead, "EnvironmentBrdfLut");
    const auto material_parameter_buffer = imports.Buffer(
        renderer.material_parameters, Access::ShaderRead, "MaterialParameters");
    versions.material_parameters = renderer.graph.Version(material_parameter_buffer);
    const auto hero_binding_buffer = imports.Buffer(renderer.mesh_material_bindings_gpu, Access::AllShaderRead,
        "MeshMaterialBindings");
    versions.mesh_material_bindings = renderer.graph.Version(hero_binding_buffer);
    if (!prepared_scene.entity_surfaces.Bytes().empty())
    {
        resources.material_sampling.entity_surface_noise = renderer.graph.Version(imports.Texture(
            renderer.vfx_noise_volume, Access::AllShaderRead, "EntitySurfaceNoiseVolume"));
        resources.material_sampling.entity_surface_gradient = renderer.graph.Version(imports.Texture(
            renderer.vfx_gradient, Access::AllShaderRead, "EntitySurfaceGradient"));
        resources.material_sampling.entity_surface_stbn = renderer.graph.Version(imports.Texture(
            renderer.vfx_stbn_scalar, Access::AllShaderRead, "EntitySurfaceStbn"));
    }
    return Result::Success();
}

Result ImportSceneResources(const FrameSetup &setup, const FrameHistory &history, const FrameScene &scene,
    const FrameInstances &instances, const FrameUploads &uploads, FrameResources &resources, FrameVersions &versions)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto &static_scene = scene.static_scene;
    auto &dynamic_scene = instances.current->scene;
    auto &imports = resources.imports;
    auto &dynamic_lod_state = owned_view.dynamic_lod_states;
    auto *static_lod_state = static_scene && renderer.static_gpu_scene
        ? &renderer.static_gpu_scene->lod_states : nullptr;
    resources.static_lod_state = static_lod_state;
    const auto dynamic_lod_buffer = imports.Buffer(dynamic_lod_state.states,
        dynamic_lod_state.initialized ? Access::UnorderedWrite : Access::CopyDest, "DynamicLodStates");
    BufferHandle static_lod_buffer{};
    if (static_lod_state)
        static_lod_buffer = imports.Buffer(static_lod_state->states,
            static_lod_state->initialized ? Access::UnorderedWrite : Access::CopyDest, "StaticLodStates");
    if (dynamic_lod_state.prefix_source.resource)
        resources.dynamic_lod_prefix = imports.Buffer(dynamic_lod_state.prefix_source, Access::UnorderedWrite,
            "DynamicLodPrefix");
    if (static_lod_state && static_lod_state->prefix_source.resource)
        resources.static_lod_prefix = imports.Buffer(static_lod_state->prefix_source, Access::UnorderedWrite,
            "StaticLodPrefix");
    versions.dynamic_lod = renderer.graph.Version(dynamic_lod_buffer);
    versions.static_lod = renderer.graph.Version(static_lod_buffer);
    resources.initialize_dynamic_lod = !dynamic_lod_state.initialized;
    resources.initialize_static_lod = static_lod_state && !static_lod_state->initialized;
    for (auto &stream : renderer.environment_geometry_streams)
    {
        if (!stream.upload_pending) continue;
        GeometryStreamUploadGraph upload{&stream};
        auto &candidate = stream.candidate;
        upload.buffer = imports.Buffer(candidate.storage, Access::CopyDest, "GeometryStreamPage");
        upload.version = renderer.graph.Version(upload.buffer);
        resources.geometry_uploads.push_back(upload);
    }
    resources.contact_map = imports.Buffer(renderer.contact_map, Access::UnorderedWrite, "ContactMap");
    resources.dynamic_instances = imports.Buffer(dynamic_scene,
        instances.current->initialized ? Access::ShaderRead : Access::CopyDest,
        "DynamicSceneInstances");
    if (instances.separate_previous_scene)
    {
        resources.previous_instances = imports.Buffer(history.instances->scene,
            Access::CopyDest, "PreviousInstanceSnapshot");
        versions.previous_instances = renderer.graph.Version(resources.previous_instances);
    }
    const auto geometry_records = imports.Buffer(frame.geometry_draw_records, Access::CopyDest,
                                                "GeometryDrawRecords");
    resources.geometry_pages.reserve(owned_view.scratch_geometry_page_slots.size());
    for (const auto page_slot : owned_view.scratch_geometry_page_slots)
    {
        const auto *page = renderer.FindGeometryPage(page_slot);
        if (!page)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                                   "Geometry graph has no page for a prepared draw record.");
        GeometryPageGraph entry{page};
        entry.version = renderer.graph.Version(imports.Buffer(
            const_cast<AllocationResource &>(page->storage), Access::VertexShaderRead, "GeometryPage"));
        resources.geometry_pages.push_back(entry);
    }
    if (instances.skinned)
        resources.skin_cache = imports.Buffer(frame.skin_cache_vertices, frame.skin_cache_vertex_read ? Access::ShaderRead : Access::UnorderedWrite, "SkinCacheVertices");
    if (instances.skinned)
        resources.skin_bounds = imports.Buffer(frame.skin_cache_bounds,
            frame.skin_cache_bounds_read ? Access::ShaderRead : Access::UnorderedWrite,
            "SkinCacheBounds");
    if (instances.skinned && history.skin_valid)
        resources.previous_skin_cache = imports.Buffer(history.skin->skin_cache_vertices, Access::ShaderRead, "PreviousSkinCacheVertices");
    if (static_scene && renderer.static_gpu_scene)
        resources.static_instances = imports.Buffer(renderer.static_gpu_scene->instances, renderer.static_gpu_scene->submitted ? Access::ShaderRead : Access::CopyDest, "StaticSceneInstances");
    if (static_scene && renderer.static_gpu_scene && renderer.static_gpu_scene->refs)
        resources.static_refs = imports.Buffer(renderer.static_gpu_scene->refs->storage,
            uploads.static_refs ? Access::CopyDest : Access::AllShaderRead, "StaticSceneDrawRefs");
    const auto static_visible_refs = imports.Buffer(frame.static_visible_refs, Access::UnorderedWrite, "StaticVisibleRefs");
    const auto static_draw_args = imports.Buffer(frame.static_draw_args, Access::UnorderedWrite, "StaticDrawArguments");
    const auto dynamic_visible_refs = imports.Buffer(frame.dynamic_visible_refs, Access::UnorderedWrite, "DynamicVisibleRefs");
    const auto dynamic_draw_args = imports.Buffer(frame.dynamic_draw_args, Access::UnorderedWrite, "DynamicDrawArguments");
    const auto static_rejected_refs = imports.Buffer(frame.static_rejected_refs, Access::UnorderedWrite, "StaticRejectedRefs");
    const auto static_rejected_args = imports.Buffer(frame.static_rejected_args, Access::UnorderedWrite, "StaticRejectedArguments");
    const auto static_retest_refs = imports.Buffer(frame.static_retest_refs, Access::UnorderedWrite, "StaticRetestRefs");
    const auto static_retest_args = imports.Buffer(frame.static_retest_args, Access::UnorderedWrite, "StaticRetestArguments");
    versions.dynamic_instances = renderer.graph.Version(resources.dynamic_instances);
    versions.geometry_records = renderer.graph.Version(geometry_records);
    if (instances.skinned) versions.skin_cache = renderer.graph.Version(resources.skin_cache);
    if (instances.skinned) versions.skin_bounds = renderer.graph.Version(resources.skin_bounds);
    if (instances.skinned && history.skin_valid)
        versions.previous_skin_cache = renderer.graph.Version(resources.previous_skin_cache);
    versions.static_instances = renderer.graph.Version(resources.static_instances);
    versions.static_refs = renderer.graph.Version(resources.static_refs);
    versions.static_visible_refs = renderer.graph.Version(static_visible_refs);
    versions.static_draw_args = renderer.graph.Version(static_draw_args);
    versions.dynamic_visible_refs = renderer.graph.Version(dynamic_visible_refs);
    versions.dynamic_draw_args = renderer.graph.Version(dynamic_draw_args);
    versions.static_rejected_refs = renderer.graph.Version(static_rejected_refs);
    versions.static_rejected_args = renderer.graph.Version(static_rejected_args);
    versions.static_retest_refs = renderer.graph.Version(static_retest_refs);
    versions.static_retest_args = renderer.graph.Version(static_retest_args);
    versions.contact_map = renderer.graph.Version(resources.contact_map);
    return Result::Success();
}

Result ImportViewTargets(const FrameSetup &setup, const FrameDescriptors &descriptors, FramePost &post,
    FrameResources &resources, FrameVersions &versions)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &visibility_frame = setup.visibility_frame;
    const auto frame_slot = setup.frame_slot;
    const bool use_visibility = setup.use_visibility;
    auto &ui_texture = owned_view.ui.textures[frame_slot];
    auto &imports = resources.imports;
    auto &back_buffer_contract = renderer.back_buffer_contracts[setup.output_index];
    resources.hzb_write_index = owned_view.hzb_read_index ^ 1u;
    const auto previous_hzb = imports.Buffer(owned_view.targets.hzb_history[owned_view.hzb_read_index], Access::ComputeRead, "PreviousHZB");
    resources.current_hzb = imports.Buffer(owned_view.targets.hzb_history[resources.hzb_write_index], Access::ComputeRead, "CurrentHZB");
    const bool share_depth_hierarchy =
        setup.active_features.reflection_mode != GraphicsReflectionMode::Off &&
        owned_view.screen_reflections.CanShareDepthHierarchy(
            owned_view.state.render_active,
            {owned_view.render_width, owned_view.render_height},
            owned_view.targets.hzb_layout.count);
    resources.ssr_hierarchy_allocation = share_depth_hierarchy ? owned_view.screen_reflections.HierarchyAllocation() : nullptr;
    resources.ssr_hierarchy = resources.ssr_hierarchy_allocation
        ? imports.Buffer(*resources.ssr_hierarchy_allocation, resources.ssr_hierarchy_allocation->graph_access, "SSR.ClosestDepthHierarchy")
        : BufferHandle{};
    versions.ssr_hierarchy = resources.ssr_hierarchy ? renderer.graph.Version(resources.ssr_hierarchy) : ResourceVersion{};
    const auto initial_depth_access = owned_view.TransientImportAccess(Access::DepthWrite);
    const auto initial_color_access = owned_view.TransientImportAccess(Access::ShaderRead);
    const auto depth =
        imports.Texture(owned_view.targets.depth, initial_depth_access, "Depth");
    const auto gbuffer_base = imports.Texture(owned_view.targets.gbuffer_base, initial_color_access, "GBufferBase");
    const auto gbuffer_normal = imports.Texture(owned_view.targets.gbuffer_normal, initial_color_access, "GBufferNormal");
    const auto gbuffer_metadata = imports.Texture(owned_view.targets.gbuffer_metadata, initial_color_access, "GBufferMetadata");
    const auto hdr = imports.Texture(owned_view.targets.hdr_color, initial_color_access, "HdrColor");
    const auto subsurface_diffuse = owned_view.targets.subsurface_diffuse.resource
        ? imports.Texture(owned_view.targets.subsurface_diffuse, initial_color_access, "SubsurfaceDiffuse") : TextureHandle{};
    const auto environment_specular = owned_view.targets.environment_specular.resource
        ? imports.Texture(owned_view.targets.environment_specular, initial_color_access, "EnvironmentSpecular") : TextureHandle{};
    const auto oit_accumulation = imports.Texture(owned_view.targets.oit_accumulation, initial_color_access, "OitAccumulation");
    const auto oit_revealage = imports.Texture(owned_view.targets.oit_revealage, initial_color_access, "OitRevealage");
    const auto post_a = imports.Texture(owned_view.targets.post_a, initial_color_access, "PostA");
    const auto gbuffer_material = imports.Texture(owned_view.targets.gbuffer_material, initial_color_access, "GBufferMaterial");
    const auto gbuffer_motion = imports.Texture(owned_view.targets.gbuffer_motion, initial_color_access, "GBufferMotion");
    const auto gbuffer_surface_history = imports.Texture(owned_view.targets.gbuffer_surface_history,
        initial_color_access, "SurfaceHistory");
    constexpr std::array<std::string_view, 2> kSidecarNames{"MaterialSidecar0", "MaterialSidecar1"};
    for (std::uint32_t plane = 0; plane < renderer.material_sidecar_layout.plane_count; ++plane)
    {
        const auto access = !owned_view.material_sidecars_initialized && renderer.enhanced
            ? Access::Common : Access::ShaderRead;
        const auto handle = imports.Texture(owned_view.targets.material_sidecars[plane], access,
                                           kSidecarNames[plane]);
        versions.material_sidecars[plane] = renderer.graph.Version(handle);
    }
    const auto post_b = owned_view.targets.post_b.resource
        ? imports.Texture(owned_view.targets.post_b, initial_color_access, "PostB") : TextureHandle{};
    const auto temporal_initial_access = owned_view.temporal_targets_initialized
        ? Access::ShaderRead
        : (renderer.enhanced ? Access::Common : Access::ShaderRead);
    const auto temporal_read = owned_view.targets.temporal_history[descriptors.temporal_read_index].resource ? imports.Texture(
        owned_view.targets.temporal_history[descriptors.temporal_read_index], temporal_initial_access,
        "TemporalHistoryRead") : TextureHandle{};
    const auto temporal_write = owned_view.targets.temporal_history[descriptors.temporal_write_index].resource ? imports.Texture(
        owned_view.targets.temporal_history[descriptors.temporal_write_index], temporal_initial_access,
        "TemporalHistoryWrite") : TextureHandle{};
    const auto view_initial_access = !owned_view.view_targets_initialized && renderer.enhanced
        ? Access::Common : Access::ShaderRead;
    const auto display_linear = imports.Texture(owned_view.targets.display_linear, view_initial_access, "DisplayLinear");
    const auto composite_hdr = imports.Texture(owned_view.targets.composite_hdr, view_initial_access, "CompositeHdr");
    const auto exposure_read = imports.Buffer(owned_view.exposure_value,
        owned_view.exposure_initialized ? Access::AllShaderRead : Access::CopyDest, "ExposureCurrent");
    post.half_width = owned_view.width / 2 + owned_view.width % 2;
    post.half_height = owned_view.height / 2 + owned_view.height % 2;
    post.quarter_width = post.half_width / 2 + post.half_width % 2;
    post.quarter_height = post.half_height / 2 + post.half_height % 2;
    if (renderer.config.bloom)
    {
        constexpr auto format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        constexpr auto flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        resources.bloom_half = renderer.graph.CreateTexture({post.half_width, post.half_height, format, flags}, "BloomHalf");
        resources.bloom_quarter = renderer.graph.CreateTexture({post.quarter_width, post.quarter_height, format, flags}, "BloomQuarter");
        resources.bloom_half_combined = renderer.graph.CreateTexture({post.half_width, post.half_height, format, flags}, "BloomHalfCombined");
    }
    const auto ui = imports.Texture(ui_texture,
        owned_view.ui_draw_content[frame_slot] ? Access::ShaderRead : Access::Common, "UiTexture");
    resources.back_buffer = renderer.graph.ImportTexture(
        {renderer.back_buffers[setup.output_index].Get(),
         renderer.back_buffer_completion[setup.output_index], QueueHint::Direct, {},
         &back_buffer_contract}, Access::Present, "BackBuffer");
    versions.previous_hzb = renderer.graph.Version(previous_hzb);
    versions.current_hzb = renderer.graph.Version(resources.current_hzb);
    versions.depth = renderer.graph.Version(depth);
    versions.gbuffer_base = renderer.graph.Version(gbuffer_base);
    versions.gbuffer_normal = renderer.graph.Version(gbuffer_normal);
    versions.gbuffer_metadata = renderer.graph.Version(gbuffer_metadata);
    versions.gbuffer_material = renderer.graph.Version(gbuffer_material);
    versions.gbuffer_motion = renderer.graph.Version(gbuffer_motion);
    versions.gbuffer_surface_history = renderer.graph.Version(gbuffer_surface_history);
    TextureHandle visibility_ids{}, visibility_front_face{};
    BufferHandle raster_records{}, visibility_pixels{}, visibility_counts{}, visibility_args{};
    if (use_visibility)
    {
        visibility_ids = imports.Texture(owned_view.targets.visibility_ids, Access::UnorderedWrite, "VisibilityIds");
        visibility_front_face = imports.Texture(owned_view.targets.visibility_front_face, Access::UnorderedWrite, "VisibilityFrontFace");
        raster_records = imports.Buffer(visibility_frame.raster_records, Access::CopyDest, "RasterDrawRecords");
        visibility_pixels = imports.Buffer(owned_view.targets.visibility_pixels, Access::CopyDest, "ClassifiedPixels");
        visibility_counts = imports.Buffer(owned_view.targets.visibility_counts, Access::CopyDest, "MaterialVariantCounts");
        visibility_args = imports.Buffer(owned_view.targets.visibility_dispatch_args, Access::CopyDest, "MaterialDispatchArgs");
        versions.visibility_ids = renderer.graph.Version(visibility_ids);
        versions.visibility_face = renderer.graph.Version(visibility_front_face);
        versions.raster_records = renderer.graph.Version(raster_records);
        versions.visibility_pixels = renderer.graph.Version(visibility_pixels);
        versions.visibility_counts = renderer.graph.Version(visibility_counts);
        versions.visibility_args = renderer.graph.Version(visibility_args);
    }
    versions.hdr = renderer.graph.Version(hdr);
    resources.opaque_hdr = owned_view.targets.hdr_color.resource.Get();
    versions.subsurface_diffuse = renderer.graph.Version(subsurface_diffuse);
    versions.environment_specular = renderer.graph.Version(environment_specular);
    versions.oit_accumulation = renderer.graph.Version(oit_accumulation);
    versions.oit_revealage = renderer.graph.Version(oit_revealage);
    versions.post_a = renderer.graph.Version(post_a);
    versions.post_b = renderer.graph.Version(post_b);
    versions.temporal_read = renderer.graph.Version(temporal_read);
    versions.temporal_write = renderer.graph.Version(temporal_write);
    versions.display_linear = renderer.graph.Version(display_linear);
    versions.composite_hdr = renderer.graph.Version(composite_hdr);
    resources.composite_hdr = owned_view.targets.composite_hdr.resource.Get();
    versions.exposure = renderer.graph.Version(exposure_read);
    versions.bloom_half = renderer.graph.Version(resources.bloom_half);
    versions.bloom_quarter = renderer.graph.Version(resources.bloom_quarter);
    versions.bloom_half_combined = renderer.graph.Version(resources.bloom_half_combined);
    versions.ui = renderer.graph.Version(ui);
    versions.back_buffer = renderer.graph.Version(resources.back_buffer);
    return Result::Success();
}

Result AddTargetInitializationPasses(const FrameSetup &setup, FrameDescriptors &descriptors, const FrameUi &ui,
    FrameResources &resources, FrameVersions &versions)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto frame_slot = setup.frame_slot;
    auto &ui_texture = owned_view.ui.textures[frame_slot];
    auto &imports = resources.imports;
    if (!owned_view.exposure_initialized)
    {
        const auto exposure_upload = imports.Buffer(owned_view.initial_exposure, Access::CopySource, "InitialExposure");
        auto initialize = renderer.graph.AddPass(32, "ExposureInitialization",
            QueueHint::Copy);
        initialize.Read(renderer.graph.Version(exposure_upload), Access::CopySource);
        versions.exposure = initialize.Write(versions.exposure, Access::CopyDest);
        initialize.SetExecute([&owned_view](RenderPassContext &context) {
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            list->CopyBufferRegion(owned_view.exposure_value.resource.Get(), 0, owned_view.initial_exposure.resource.Get(), 0, 2 * sizeof(float));
        });
    }

    if (ui.redraw)
    {
        const auto geometry = imports.Buffer(frame.ui_upload, Access::ShaderRead, "UiQuads");
        auto draw = renderer.graph.AddPass(23, kRenderPassNames[23],
            QueueHint::Direct);
        draw.Read(renderer.graph.Version(geometry), Access::ShaderRead);
        versions.ui = draw.Write(versions.ui, Access::RenderTarget);
        for (auto &page : owned_view.ui.atlas)
        {
            const auto buffer = imports.Buffer(page.buffer, Access::ShaderRead, "UiGlyphAtlas");
            draw.Read(renderer.graph.Version(buffer), Access::ShaderRead);
        }
        const auto ui_rtv = descriptors.RenderTarget(kUiRtvOffset);
        renderer.device->CreateRenderTargetView(ui_texture.resource.Get(), nullptr, ui_rtv);
        draw.SetExecute([&renderer, &owned_view, &frame, &descriptors, ui_rtv](RenderPassContext &context) {
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            const float transparent[4]{};
            list->ClearRenderTargetView(ui_rtv, transparent, 0, nullptr);
            list->OMSetRenderTargets(1, &ui_rtv, FALSE, nullptr);
            list->RSSetViewports(1, &descriptors.output_viewport);
            list->RSSetScissorRects(1, &descriptors.output_scissor);
            list->SetGraphicsRootSignature(renderer.ui_draw_root.Get());
            list->SetPipelineState(renderer.ui_draw_pipeline.Get());
            list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
            const float extent[]{descriptors.output_viewport.Width, descriptors.output_viewport.Height};
            static_assert(std::size(extent) == kUiDrawParameters[UiRootExtent].Constants.Num32BitValues);
            list->SetGraphicsRoot32BitConstants(UiRootExtent, static_cast<UINT>(std::size(extent)), extent, 0);
            const auto quad_address = frame.ui_upload.resource->GetGPUVirtualAddress();
            for (const auto &batch : owned_view.ui.batches)
            {
                list->SetGraphicsRootShaderResourceView(UiRootQuads, quad_address + batch.first * sizeof(UiQuad));
                const auto atlas = owned_view.ui.atlas.empty() ? quad_address :
                    owned_view.ui.atlas[batch.page].buffer.resource->GetGPUVirtualAddress();
                list->SetGraphicsRootShaderResourceView(UiRootAtlas, atlas);
                list->DrawInstanced(4, batch.count, 0, 0);
            }
        });
    }

    if (descriptors.initialize_temporal_targets)
    {
        auto initialize_pass = renderer.graph.AddPass(24,
            kRenderPassNames[24], QueueHint::Direct);
        const std::array temporal_outputs{initialize_pass.Write(versions.temporal_read, Access::RenderTarget),
            initialize_pass.Write(versions.temporal_write, Access::RenderTarget)};
        versions.temporal_read = temporal_outputs[0];
        versions.temporal_write = temporal_outputs[1];
        initialize_pass.SetExecute([&owned_view, &descriptors](RenderPassContext &context) {
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            // Discard initializes newly allocated render-target metadata after
            // the graph's transition; the clear defines every history pixel.
            list->DiscardResource(owned_view.targets.temporal_history[0].resource.Get(), nullptr);
            list->DiscardResource(owned_view.targets.temporal_history[1].resource.Get(), nullptr);
            constexpr float clear[] = {0, 0, 0, 0};
            list->ClearRenderTargetView(descriptors.RenderTarget(kTemporalRtvOffset), clear, 0, nullptr);
            list->ClearRenderTargetView(descriptors.RenderTarget(kTemporalRtvOffset + 1), clear, 0, nullptr);
        });
    }
    return Result::Success();
}

Result FinalizeFrameGraph(const FrameSetup &setup, FrameTimings &timings, const FrameHistory &history,
    const FrameInstances &instances, const FrameUploads &uploads, const FrameResources &resources,
    const FrameVersions &versions, const PendingFrameEffects &pending_effects, FrameSubmission &submission)
{
    auto &renderer = setup.renderer;
    auto &imports = resources.imports;
    auto *static_lod_state = resources.static_lod_state;
    if (imports.certification_failed)
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "A frame import has no native ownership contract.");
    renderer.graph.SetFinalAccess(versions.contact_map, Access::UnorderedWrite);
    renderer.graph.SetFinalAccess(versions.dynamic_instances, Access::ShaderRead);
    if (instances.separate_previous_scene)
        renderer.graph.SetFinalAccess(versions.previous_instances, Access::VertexShaderRead);
    if (instances.skinned)
        renderer.graph.SetFinalAccess(versions.skin_cache, Access::ShaderRead);
    if (instances.skinned && history.skin_valid)
        renderer.graph.SetFinalAccess(versions.previous_skin_cache, Access::ShaderRead);
    renderer.graph.SetFinalAccess(versions.static_visible_refs, Access::UnorderedWrite);
    if (resources.static_refs)
        renderer.graph.SetFinalAccess(versions.static_refs, Access::AllShaderRead);
    renderer.graph.SetFinalAccess(versions.static_draw_args, Access::UnorderedWrite);
    renderer.graph.SetFinalAccess(versions.dynamic_visible_refs, Access::UnorderedWrite);
    renderer.graph.SetFinalAccess(versions.dynamic_draw_args, Access::UnorderedWrite);
    renderer.graph.SetFinalAccess(versions.static_rejected_refs, Access::UnorderedWrite);
    renderer.graph.SetFinalAccess(versions.static_rejected_args, Access::UnorderedWrite);
    renderer.graph.SetFinalAccess(versions.static_retest_refs, Access::UnorderedWrite);
    renderer.graph.SetFinalAccess(versions.static_retest_args, Access::UnorderedWrite);
    renderer.graph.SetFinalAccess(versions.dynamic_lod, Access::UnorderedWrite);
    if (static_lod_state)
        renderer.graph.SetFinalAccess(versions.static_lod, Access::UnorderedWrite);
    renderer.graph.SetFinalAccess(versions.previous_hzb, Access::ComputeRead);
    renderer.graph.SetFinalAccess(versions.current_hzb, Access::ComputeRead);
    if (versions.shadow.resource) renderer.graph.SetFinalAccess(versions.shadow, Access::DepthWrite);
    renderer.graph.SetFinalAccess(versions.depth, Access::DepthWrite);
    renderer.graph.SetFinalAccess(versions.gbuffer_base, Access::ShaderRead);
    renderer.graph.SetFinalAccess(versions.gbuffer_normal, Access::ShaderRead);
    renderer.graph.SetFinalAccess(versions.gbuffer_metadata, Access::ShaderRead);
    renderer.graph.SetFinalAccess(versions.gbuffer_material, Access::ShaderRead);
    renderer.graph.SetFinalAccess(versions.gbuffer_motion, Access::ShaderRead);
    renderer.graph.SetFinalAccess(versions.gbuffer_surface_history, Access::ShaderRead);
    for (std::uint32_t plane = 0; plane < renderer.material_sidecar_layout.plane_count; ++plane)
        renderer.graph.SetFinalAccess(versions.material_sidecars[plane], Access::ShaderRead);
    renderer.graph.SetFinalAccess(versions.hdr, Access::ShaderRead);
    renderer.graph.SetFinalAccess(versions.raw_hdr, Access::ShaderRead);
    for (const auto version : {versions.subsurface_diffuse, versions.environment_specular})
        if (version.resource) renderer.graph.SetFinalAccess(version, Access::ShaderRead);
    renderer.graph.SetFinalAccess(versions.oit_accumulation, Access::ShaderRead);
    renderer.graph.SetFinalAccess(versions.oit_revealage, Access::ShaderRead);
    renderer.graph.SetFinalAccess(versions.post_a, Access::ShaderRead);
    for (const auto optional_output : {versions.post_b, versions.temporal_read, versions.temporal_write})
        if (optional_output.resource) renderer.graph.SetFinalAccess(optional_output, Access::ShaderRead);
    renderer.graph.SetFinalAccess(versions.composite_hdr, Access::ShaderRead);
    if (versions.raw_composite.resource != versions.composite_hdr.resource)
        renderer.graph.SetFinalAccess(versions.raw_composite, Access::ShaderRead);
    renderer.graph.SetFinalAccess(versions.display_linear, Access::ShaderRead);
    renderer.graph.SetFinalAccess(versions.exposure, Access::AllShaderRead);
    if (uploads.environment_geometry)
        for (const auto &upload : resources.geometry_uploads)
            renderer.graph.SetFinalAccess(upload.version, Access::Common);
    renderer.graph.SetFinalAccess(versions.ui, Access::ShaderRead);
    renderer.graph.SetFinalAccess(versions.back_buffer, Access::Present);
    submission.timing_mode = setup.full_timing_capture ? GpuTimingMode::Full :
        submission.output_dependency_interval ? GpuTimingMode::Critical : GpuTimingMode::Off;
    if (auto built = BuildFinalGraph(renderer.graph, versions.back_buffer, submission.output_dependency_interval,
            setup.full_timing_capture || renderer.sdk_presentation.IsEnabled(), pending_effects.presentation); !built) return built;
    timings.cpu.graph_post_us = timings.clock.Lap(timings.graph_lap);
    return Result::Success();
}
}
