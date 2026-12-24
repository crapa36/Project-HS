#include "renderer_frame_stages.hpp"

#include "renderer_frame_draw.hpp"
#include "translucency_coverage.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <vector>

namespace hs
{
Result PrepareTranslucency(const FrameSetup &setup, const FrameCamera &camera, const FrameConstants &constants,
    const FrameScene &scene, const FrameGeometry &geometry, FrameTranslucency &translucency, FramePost &post)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto near_plane = setup.view_input.near_plane;
    const auto far_plane = setup.view_input.far_plane;
    const auto &vfx = setup.input.vfx;
    auto &prepared_scene = renderer.prepared_scene_package;
    const auto &render_instances = prepared_scene.ordered_instances;
    const auto &static_scene = scene.static_scene;
    auto &static_draws = *scene.static_draws;
    const auto translucency_draws = std::span{geometry.visibility.translucency_storage}.first(geometry.visibility.translucency_count);
    const renderer_detail::TranslucencyCoverageProjection hero_projection{owned_view.state.render_active.width, owned_view.state.render_active.height,
        camera.lod_projection._11, camera.lod_projection._22, camera.jitter.x, camera.jitter.y, near_plane, far_plane};
#if defined(HS_DEVELOPMENT_TOOLS)
    translucency.capture_diagnostics = renderer.config.capture_translucency_diagnostics;
#endif
    translucency.coverage = ResolveTranslucencyCoverage({
        .draws = translucency_draws,
        .static_instances = static_scene ? static_scene->instances : std::span<const RenderInstance>{},
        .static_refs = static_draws.refs,
        .environment_radii = renderer.environment_variant_radii,
        .dynamic_instances = frame.next_draw_instances_scratch,
        .dynamic_instance_count = render_instances.size(),
        .cooked_skin_bounds = frame.dynamic_skin_scratch.cooked_bounds,
        .projection = hero_projection,
        .projection_valid = owned_view.state.render_active.width == owned_view.render_width &&
            owned_view.state.render_active.height == owned_view.render_height && hero_projection.Valid(),
        .view = camera.view,
        .keep_outside_contributors = translucency.capture_diagnostics,
    });
    post.fxaa_identity = constants.temporal_options.x > 0.5f ||
        (constants.lod_clock.w & HS_FRAME_GRID_AA_DISABLED) != 0;
    if (!vfx.screen.empty() && renderer.config.screen_overlay_intensity > 0 && !owned_view.screen_overlay.AllocatedBytes())
    {
        ScreenOverlayCandidate candidate;
        if (auto prepared = renderer.PrepareScreenOverlay(renderer.config,
                owned_view.state.render_capacity, candidate); !prepared) return prepared;
        if (auto committed = owned_view.screen_overlay.Commit(std::move(candidate),
                renderer.graph_queue_executor.Completed()); !committed) return committed;
    }
    return Result::Success();
}

Result AddLayeredTranslucencyPasses(const FrameSetup &setup, FrameTimings &timings, const FrameHistory &history,
    FrameConstants &constants, const FrameScene &scene, const FrameInstances &instances,
    const FrameGeometry &geometry, const FrameUploadLayout &frame_upload, const FrameDescriptors &descriptors,
    const FrameShadows &shadows, const FrameLighting &lighting, FrameTranslucency &translucency,
    FrameResources &resources, const FrameVersions &versions, PendingFrameEffects &pending_effects,
    const FrameSubmission &submission)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto &view_input = setup.view_input;
    const auto frame_slot = setup.frame_slot;
    const auto &snapshot = setup.input.snapshots.current;
    const auto translucency_draws = std::span{geometry.visibility.translucency_storage}.first(geometry.visibility.translucency_count);
    const auto &view_bindings = descriptors.bindings;
    auto &imports = resources.imports;
    const SceneDraw scene_draw{setup, scene, instances, geometry, frame_upload, descriptors};
    const auto &graph_completed = submission.completed;
    auto &volumetric_outputs = lighting.volumetric_outputs;
    auto &ambient_outputs = lighting.ambient_outputs;
    auto &local_probe_outputs = lighting.local_probe_outputs;
    auto &probe_outputs = lighting.probe_outputs;
    auto &light_outputs = lighting.light_outputs;
    auto &virtual_shadow_outputs = shadows.virtual_outputs;
    auto &local_shadow_outputs = shadows.local_outputs;
    auto &hero_outputs = translucency.outputs;
    auto &bucket_pages = geometry.pages;
    LayeredTranslucencyInputs hero_inputs;
    std::pmr::vector<LayeredTranslucencySceneRead> hero_scene_reads{&resources.arena};
#if defined(HS_DEVELOPMENT_TOOLS)
    struct TranslucencyDiagnosticsBinding { std::size_t bucket{}; bool immutable{}; };
    std::vector<TranslucencyDiagnosticsContributorInput> translucency_diagnostics_contributors;
    std::vector<TranslucencyDiagnosticsBinding> translucency_diagnostics_bindings;
#endif
    if ((translucency.coverage.has_water || translucency.coverage.has_slime) && owned_view.translucency.AllocatedBytes() != 0)
    {
        hero_scene_reads = {
            {versions.geometry_records, Access::ShaderRead}, {versions.material_parameters, Access::ShaderRead},
            {versions.mesh_material_bindings, Access::ShaderRead}, {versions.dynamic_instances, Access::ShaderRead},
            {versions.dynamic_visible_refs, Access::ShaderRead}, {versions.dynamic_draw_args, Access::IndirectArgs},
            {versions.static_visible_refs, Access::VertexShaderRead}, {versions.static_draw_args, Access::IndirectArgs},
            {renderer.graph.Version(resources.environment_brdf_lut), Access::ShaderRead},
            {probe_outputs.radiance, Access::ShaderRead}, {probe_outputs.prefiltered, Access::ShaderRead},
            {probe_outputs.irradiance, Access::ShaderRead}, {light_outputs.lights, Access::ShaderRead},
            {light_outputs.grid, Access::ShaderRead}};
        for (auto *texture : {&renderer.family_diffuse, &renderer.family_normal})
            if (texture->resource)
                hero_scene_reads.push_back({renderer.graph.Version(imports.Texture(
                    *texture, Access::AllShaderRead, "Hero.MaterialTexture")), Access::AllShaderRead});
        if (versions.shadow.resource) hero_scene_reads.push_back({versions.shadow, Access::ShaderRead});
        if (resources.static_instances) hero_scene_reads.push_back({versions.static_instances, Access::ShaderRead});
        if (resources.static_refs) hero_scene_reads.push_back({versions.static_refs, Access::ShaderRead});
        if (instances.skinned) hero_scene_reads.push_back({versions.skin_cache, Access::ShaderRead});
        hero_scene_reads.push_back({versions.contact_map, Access::ShaderRead});
        if (local_probe_outputs.record_resource)
            for (const auto version : {local_probe_outputs.radiance, local_probe_outputs.prefiltered,
                    local_probe_outputs.sh, local_probe_outputs.records})
                if (version.resource) hero_scene_reads.push_back({version, Access::AllShaderRead});
        if (volumetric_outputs.constant_resource)
            for (const auto version : {volumetric_outputs.constants, volumetric_outputs.filtered_scattering.version,
                    volumetric_outputs.column_depth.version, volumetric_outputs.cumulative_transport.version,
                    versions.volumetric_source_hdr}) hero_scene_reads.push_back({version, Access::AllShaderRead});
        if (virtual_shadow_outputs.resources[0])
            for (const auto version : {virtual_shadow_outputs.metadata, virtual_shadow_outputs.page_table,
                    virtual_shadow_outputs.static_bank, virtual_shadow_outputs.dynamic_bank, virtual_shadow_outputs.draw_records})
                hero_scene_reads.push_back({version, Access::ShaderRead});
        if (local_shadow_outputs.resources[0])
            for (const auto version : {local_shadow_outputs.metadata, local_shadow_outputs.records,
                    local_shadow_outputs.static_bank, local_shadow_outputs.dynamic_bank, local_shadow_outputs.draw_records})
                hero_scene_reads.push_back({version, Access::ShaderRead});
        if (ambient_outputs.ao.resource) hero_scene_reads.push_back({ambient_outputs.ao, Access::ShaderRead});
        if (ambient_outputs.contact.resource) hero_scene_reads.push_back({ambient_outputs.contact, Access::ShaderRead});
        for (const auto &page : resources.geometry_pages)
            hero_scene_reads.push_back({page.version, Access::VertexShaderRead});
        hero_inputs.opaque_depth = {versions.depth, owned_view.targets.depth.resource.Get()};
        hero_inputs.hdr = {versions.hdr, resources.opaque_hdr};
        hero_inputs.opaque_readonly_dsv = descriptors.readonly_dsv;
        hero_inputs.render_active = owned_view.state.render_active;
        hero_inputs.has_water = translucency.coverage.has_water;
        hero_inputs.has_slimes = translucency.coverage.has_slime;
        hero_inputs.frame_slot = frame_slot;
        hero_inputs.completed = graph_completed;
        hero_inputs.shader_heap = renderer.srv_gpu_heap.Get();
        hero_inputs.table_gpu = view_bindings.tables.texture;
        hero_inputs.table_gpu.ptr += static_cast<UINT64>(kLayeredTranslucencyDescriptorOffset) * renderer.srv_stride;
        hero_inputs.descriptor_stride = renderer.srv_stride;
        hero_inputs.scene_reads = hero_scene_reads;
        if (instances.separate_previous_scene) hero_inputs.previous_instances = versions.previous_instances;
        if (instances.skinned && history.skin_valid) hero_inputs.previous_skin = versions.previous_skin_cache;
        hero_inputs.draw = [&owned_view, &frame, &view_bindings, scene_draw, &instances, &translucency](ID3D12GraphicsCommandList *list, ID3D12PipelineState *pipeline,
                              LayeredTranslucencyPhase phase, std::uint32_t, D3D12_GPU_DESCRIPTOR_HANDLE table) {
            if (phase == LayeredTranslucencyPhase::MlabResolve)
            {
                BindSurfaceCompute(list, view_bindings);
                list->SetComputeRootDescriptorTable(5, view_bindings.tables.texture);
                list->SetComputeRootShaderResourceView(12, instances.scene_address);
                list->SetComputeRootShaderResourceView(14, frame.dynamic_visible_refs.resource->GetGPUVirtualAddress());
                list->SetComputeRootDescriptorTable(1, table);
                list->SetPipelineState(pipeline);
                list->Dispatch((owned_view.state.render_active.width + 7u) / 8u, (owned_view.state.render_active.height + 7u) / 8u, 1u);
                return;
            }
            BindGraphics(list, view_bindings);
            BindSceneRoots(scene_draw, list);
            list->SetGraphicsRootDescriptorTable(1, table);
            list->SetGraphicsRoot32BitConstant(6, kDefaultSceneDrawMaterial | 1u, 1);
            DrawTranslucencyGeometry(scene_draw, translucency, list, pipeline, true, phase == LayeredTranslucencyPhase::Water);
        };
#if defined(HS_DEVELOPMENT_TOOLS)
        if (translucency.capture_diagnostics)
        {
            static_assert(kGeometryArgumentStride == 24);
            if (renderer.rendered_submission_count == UINT64_MAX)
                return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12", "Hero work submission identity is exhausted.");
            translucency_diagnostics_contributors.reserve(kTranslucencyDiagnosticsContributors);
            translucency_diagnostics_bindings.reserve(kTranslucencyDiagnosticsContributors);
            const auto append_work = [&](std::size_t bucket, bool immutable, std::uint32_t candidates, std::string label) {
                const auto &page = *bucket_pages[bucket];
                TranslucencyDiagnosticsContributorInput contributor;
                contributor.source.asset_id = page.source_asset.value;
                contributor.source.product = page.source_product;
                contributor.source.label = std::move(label);
                contributor.source.lod = page.metadata.lod;
                contributor.source.material = UINT32_MAX;
                if (!page.submeshes.empty())
                {
                    const auto material = page.submeshes.front().material_index;
                    if (std::ranges::all_of(page.submeshes, [&](const auto &part) { return part.material_index == material; }))
                        contributor.source.material = material;
                }
                contributor.source.candidate_instances = candidates;
                contributor.source.geometry_indices = page.index_count;
                if (!immutable && bucket >= kEnvironmentVisibilityBucketCount)
                {
                    if (renderer.monster_basecolor.resource)
                    {
                        const auto desc = renderer.monster_basecolor.resource->GetDesc();
                        contributor.source.color_format = desc.Format;
                        contributor.source.color_mips = desc.MipLevels;
                    }
                    if (renderer.monster_ram.resource)
                    {
                        const auto desc = renderer.monster_ram.resource->GetDesc();
                        contributor.source.data_format = desc.Format;
                        contributor.source.data_mips = desc.MipLevels;
                    }
                }
                contributor.arguments = immutable ? versions.static_draw_args : versions.dynamic_draw_args;
                contributor.argument_resource = immutable ? frame.static_draw_args.resource.Get() : frame.dynamic_draw_args.resource.Get();
                contributor.argument_offset = bucket * kGeometryArgumentStride;
                translucency_diagnostics_contributors.push_back(std::move(contributor));
                translucency_diagnostics_bindings.push_back({bucket, immutable});
            };
            for (const auto &draw : translucency_draws)
                append_work(draw.bucket, draw.immutable, static_cast<std::uint32_t>(draw.count),
                    std::string(draw.immutable ? "static:" : "dynamic:") + bucket_pages[draw.bucket]->source_product);
            hero_inputs.work_contributors = translucency_diagnostics_contributors;
            hero_inputs.submitted_frame = renderer.rendered_submission_count + 1;
            hero_inputs.tick = snapshot.header.tick;
            hero_inputs.view_id = view_input.id.value;
            hero_inputs.direct_queue = renderer.graph_queue_executor.NativeQueue(QueueHint::Direct);
            hero_inputs.direct_timestamp_frequency = renderer.graph_queue_executor.TimestampFrequency(QueueHint::Direct);
            hero_inputs.work_draw = [&renderer, &frame, frame_slot, &view_bindings, scene_draw, &bucket_pages, &instances, &geometry, bindings = translucency_diagnostics_bindings](ID3D12GraphicsCommandList *list,
                ID3D12PipelineState *pipeline, LayeredTranslucencyPhase phase, std::uint32_t,
                D3D12_GPU_DESCRIPTOR_HANDLE table, std::uint32_t contributor, std::uint64_t diagnostic_uav) -> TranslucencyDiagnosticsDrawCalls {
                const auto binding = bindings.at(contributor);
                if (IsWaterBucket(binding.bucket) != (phase == LayeredTranslucencyPhase::Water)) return {};
                BindGraphics(list, view_bindings);
                BindSceneRoots(scene_draw, list);
                list->SetGraphicsRootUnorderedAccessView(4, diagnostic_uav);
                list->SetGraphicsRootDescriptorTable(1, table);
                list->SetGraphicsRoot32BitConstant(6, kDefaultSceneDrawMaterial | 1u, 1);
                list->SetGraphicsRootShaderResourceView(12, binding.immutable
                    ? renderer.static_gpu_scene->instances.resource->GetGPUVirtualAddress() : instances.scene_address);
                list->SetGraphicsRootShaderResourceView(14, binding.immutable
                    ? frame.static_visible_refs.resource->GetGPUVirtualAddress() : frame.dynamic_visible_refs.resource->GetGPUVirtualAddress());
                const auto pass = binding.immutable ? geometry.static_passes[binding.bucket][0] : geometry.dynamic_passes[binding.bucket][0];
                if ((frame.geometry_draw_records_cpu.at(pass >> 2).flags & render_data::kGeometryMeshEligible) != 0)
                    throw std::runtime_error("Hero work capture requires the 24-byte indexed geometry command path.");
                auto *arguments = binding.immutable ? frame.static_draw_args.resource.Get() : frame.dynamic_draw_args.resource.Get();
                if (auto drawn = renderer.DrawGeometry(list, frame_slot, pipeline, *bucket_pages[binding.bucket],
                        pass, arguments, binding.bucket * kGeometryArgumentStride); !drawn)
                    throw std::runtime_error(std::string(drawn.Message()));
                return {1, 0, 0};
            };
        }
#endif
        const auto registered_hero = owned_view.translucency.RegisterLayers(renderer.graph, hero_inputs, hero_outputs);
        if (!registered_hero) return registered_hero;
        pending_effects.transparency = static_cast<bool>(hero_outputs.depth.resource);
        if (pending_effects.transparency) constants.lod_clock.w |= HS_FRAME_TRANSLUCENCY_GUIDES;
        if (hero_outputs.water_hdr.resource) constants.lod_clock.w |= HS_FRAME_WATER_BACKGROUND;
    }
    timings.cpu.graph_hero_us = timings.clock.Lap(timings.graph_lap);
    return Result::Success();
}

Result AddTransparentPass(const FrameSetup &setup, FrameTimings &timings, const FrameHistory &history,
    const FrameScene &scene, const FrameInstances &instances, const FrameGeometry &geometry,
    const FrameUploadLayout &frame_upload, FrameDescriptors &descriptors, const FrameShadows &shadows,
    const FrameLighting &lighting, const FrameTranslucency &translucency, const FrameResources &resources,
    FrameVersions &versions)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto frame_slot = setup.frame_slot;
    const auto &view_bindings = descriptors.bindings;
    const auto lighting_reads = lighting.Reads(shadows);
    const SceneDraw scene_draw{setup, scene, instances, geometry, frame_upload, descriptors};
    auto &volumetric_outputs = lighting.volumetric_outputs;
    auto transparent_pass = renderer.graph.AddPass(7,
        kRenderPassNames[7], QueueHint::Direct);
    ReadLighting(transparent_pass, lighting_reads);
    ReadVolumetrics(transparent_pass, volumetric_outputs, versions.volumetric_source_hdr);
    transparent_pass.Read(versions.geometry_records, Access::ShaderRead);
    transparent_pass.Read(versions.material_parameters, Access::ShaderRead);
    transparent_pass.Read(versions.mesh_material_bindings, Access::ShaderRead);
    transparent_pass.Read(versions.hdr, Access::ShaderRead);
    DeclareGeometryPageReads(transparent_pass, resources.geometry_pages);
    transparent_pass.Read(versions.dynamic_instances, Access::ShaderRead);
    if (instances.separate_previous_scene)
        transparent_pass.Read(versions.previous_instances, Access::VertexShaderRead);
    transparent_pass.Read(versions.dynamic_visible_refs, Access::ShaderRead);
    transparent_pass.Read(versions.dynamic_draw_args, Access::IndirectArgs);
    if (resources.static_instances) transparent_pass.Read(versions.static_instances, Access::ShaderRead);
    if (resources.static_refs) transparent_pass.Read(versions.static_refs, Access::ShaderRead);
    transparent_pass.Read(versions.static_visible_refs, Access::ShaderRead);
    transparent_pass.Read(versions.static_draw_args, Access::IndirectArgs);
    if (instances.skinned)
        transparent_pass.Read(versions.skin_cache, Access::ShaderRead);
    transparent_pass.Read(versions.contact_map, Access::ShaderRead);
    if (instances.skinned && history.skin_valid)
        transparent_pass.Read(versions.previous_skin_cache, Access::ShaderRead);
    transparent_pass.Read(versions.depth, Access::DepthShaderRead);
    if (versions.shadow.resource) transparent_pass.Read(versions.shadow, Access::ShaderRead);
    transparent_pass.Read(versions.gbuffer_metadata, Access::ShaderRead);
    transparent_pass.Read(versions.gbuffer_normal, Access::ShaderRead);
    if (versions.terrain_sections.resource)
        transparent_pass.Read(versions.terrain_sections, Access::AllShaderRead);
    versions.oit_accumulation = transparent_pass.Write(versions.oit_accumulation, Access::RenderTarget);
    versions.oit_revealage = transparent_pass.Write(versions.oit_revealage, Access::RenderTarget);
    transparent_pass.SetExecute([&renderer, &owned_view, frame_slot, &view_bindings, scene_draw, &scene, &instances, &geometry, &frame_upload, &descriptors, &translucency](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindGraphics(list, view_bindings);
        constexpr float clear_accumulation[] = {0, 0, 0, 0};
        constexpr float clear_revealage[] = {1, 0, 0, 0};
        list->ClearRenderTargetView(
            descriptors.RenderTarget(kOitAccumulationRtv), clear_accumulation, 0, nullptr);
        list->ClearRenderTargetView(
            descriptors.RenderTarget(kOitRevealageRtv), clear_revealage, 0, nullptr);
        const D3D12_CPU_DESCRIPTOR_HANDLE targets[] = {
            descriptors.RenderTarget(kOitAccumulationRtv), descriptors.RenderTarget(kOitRevealageRtv)};
        list->OMSetRenderTargets(2, targets, FALSE, &descriptors.readonly_dsv);
        list->SetPipelineState(renderer.slime_pipeline.Get());
        list->SetGraphicsRoot32BitConstant(
            6, kDefaultSceneDrawMaterial | 1u, 1);
        BindSceneDeformationRoots(list, view_bindings, true, true);
        if (owned_view.translucency.AllocatedBytes() == 0)
            DrawTranslucencyGeometry(scene_draw, translucency, list, renderer.hero_translucent_pipeline.Get(), false, false);
        if (scene.projectile_range.second != 0)
        {
            list->SetGraphicsRootShaderResourceView(12, instances.scene_address);
            list->SetGraphicsRootShaderResourceView(
                14, descriptors.upload_address +
                        frame_upload.dynamic_ref_data_offset);
            if (auto result = renderer.DrawGeometry(list, frame_slot,
                    renderer.slime_pipeline.Get(), renderer.gel_projectile_geometry,
                    geometry.projectile_pass); !result)
                throw std::runtime_error(std::string(result.Message()));
        }
    });

    timings.cpu.graph_opaque_us = timings.clock.Lap(timings.graph_lap);
    return Result::Success();
}

// Soft layers have no detail finer than two pixels; depth is still tested at every pixel.
D3D12_SHADING_RATE VfxShadingRate(VfxLayer layer)
{
    return layer == VfxLayer::Smoke || layer == VfxLayer::Halo ? D3D12_SHADING_RATE_2X2 : D3D12_SHADING_RATE_1X1;
}

Result AddCompositePass(const FrameSetup &setup, const FrameUploadLayout &frame_upload,
    const FrameDescriptors &descriptors, const FrameShadows &shadows, const FrameLighting &lighting,
    FrameTranslucency &translucency, FrameResources &resources, FrameVersions &versions,
    const PendingFrameEffects &pending_effects)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto &vfx = setup.input.vfx;
    const auto &view_bindings = descriptors.bindings;
    const auto &view_heaps = descriptors.heaps;
    const auto lighting_reads = lighting.Reads(shadows);
    auto &volumetric_outputs = lighting.volumetric_outputs;
    auto &hero_outputs = translucency.outputs;
    auto composite_pass = renderer.graph.AddPass(8,
        kRenderPassNames[8], QueueHint::Direct);
    ReadLighting(composite_pass, lighting_reads);
    ReadVolumetrics(composite_pass, volumetric_outputs, versions.volumetric_source_hdr);
    composite_pass.Read(versions.hdr, Access::ShaderRead);
    if (hero_outputs.water_hdr.resource)
        composite_pass.Read(hero_outputs.water_hdr, Access::ShaderRead);
    composite_pass.Read(versions.oit_accumulation, Access::ShaderRead);
    composite_pass.Read(versions.oit_revealage, Access::ShaderRead);
    composite_pass.Read(versions.gbuffer_metadata, Access::ShaderRead);
    composite_pass.Read(versions.gbuffer_normal, Access::ShaderRead);
    composite_pass.Read(versions.depth, Access::DepthShaderRead);
    if (versions.terrain_sections.resource)
        composite_pass.Read(versions.terrain_sections, Access::AllShaderRead);
    versions.composite_hdr = composite_pass.Write(versions.composite_hdr, Access::RenderTarget);
    composite_pass.SetExecute([&renderer, &owned_view, &vfx, &view_bindings, &frame_upload, &descriptors,
        coarse_soft_vfx = setup.active_features.adaptive_raster_enabled](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        const auto target = descriptors.RenderTarget(kViewRtvOffset);
        BindGraphics(list, view_bindings);
        if (!owned_view.view_targets_initialized)
        {
            constexpr float clear[] = {0, 0, 0, 0};
            list->ClearRenderTargetView(target, clear, 0, nullptr);
        }
        DrawFullscreen(list, renderer.composite_pipeline.Get(), target, view_bindings.tables.texture);
        if (!vfx.emitters.empty())
        {
            list->OMSetRenderTargets(1, &target, FALSE, &descriptors.readonly_dsv);
            list->SetGraphicsRootShaderResourceView(11, descriptors.upload_address + frame_upload.emitter_data_offset);
            ComPtr<ID3D12GraphicsCommandList5> rate_list;
            if (coarse_soft_vfx) list->QueryInterface(IID_PPV_ARGS(&rate_list));
            const auto begin_layer = [&](std::size_t layer) {
                list->SetPipelineState(renderer.vfx_pipelines[layer].Get());
                if (rate_list) rate_list->RSSetShadingRate(VfxShadingRate(static_cast<VfxLayer>(layer)), nullptr);
            };
            ComPtr<ID3D12GraphicsCommandList6> mesh_list;
            if (renderer.mesh_shader_enabled) list->QueryInterface(IID_PPV_ARGS(&mesh_list));
            if (mesh_list)
            {
                list->SetGraphicsRootShaderResourceView(14, descriptors.upload_address + frame_upload.vfx_batch_offset);
                for (std::size_t layer = 0; layer < kVfxLayerCount; ++layer)
                {
                    const auto first = frame_upload.vfx_layer_batches[layer];
                    const auto count = frame_upload.vfx_layer_batches[layer + 1] - first;
                    if (count == 0) continue;
                    begin_layer(layer);
                    const auto rows = count / HS_VFX_DISPATCH_WIDTH, rest = count % HS_VFX_DISPATCH_WIDTH;
                    list->SetGraphicsRoot32BitConstant(6, first, 0);
                    if (rows != 0) mesh_list->DispatchMesh(HS_VFX_DISPATCH_WIDTH, rows, 1);
                    list->SetGraphicsRoot32BitConstant(6, first + rows * HS_VFX_DISPATCH_WIDTH, 0);
                    if (rest != 0) mesh_list->DispatchMesh(rest, 1, 1);
                }
            }
            else
            {
                list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
                std::size_t bound = kVfxLayerCount;
                for (std::size_t index = 0; index < vfx.emitters.size(); ++index)
                {
                    const std::size_t layer = std::to_underlying(LayerOf(vfx.emitters[index].material));
                    if (layer != bound) begin_layer(bound = layer);
                    list->SetGraphicsRoot32BitConstant(6, static_cast<UINT>(index), 0);
                    list->DrawInstanced(4, vfx.emitters[index].count, 0, 0);
                }
                list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            }
            if (rate_list) rate_list->RSSetShadingRate(D3D12_SHADING_RATE_1X1, nullptr);
            list->SetGraphicsRoot32BitConstant(6, 0, 0);
        }
    });
    versions.raw_composite = versions.composite_hdr;
    if (pending_effects.transparency && translucency.coverage.has_slime)
    {
        const LayeredTranslucencyGuide background{versions.composite_hdr, resources.composite_hdr};
        const auto registered_composition = owned_view.translucency.RegisterComposition(renderer.graph, background,
                hero_outputs);
        if (!registered_composition) return registered_composition;
    }
    if (hero_outputs.corrected.resource)
    {
        versions.composite_hdr = hero_outputs.corrected;
        resources.composite_hdr = hero_outputs.corrected_resource;
        const auto descriptor = FrameCpuDescriptor(view_heaps, kViewDescriptorOffset);
        renderer.device->CopyDescriptorsSimple(1, descriptor, hero_outputs.corrected_srv,
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    return Result::Success();
}

Result AddScreenOverlayPass(const FrameSetup &setup, FrameConstants &constants, const FrameDescriptors &descriptors,
    FramePost &post, FrameResources &resources, FrameVersions &versions, PendingFrameEffects &pending_effects,
    const FrameSubmission &submission)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto frame_slot = setup.frame_slot;
    const auto &vfx = setup.input.vfx;
    const auto &view_heaps = descriptors.heaps;
    auto &imports = resources.imports;
    const auto &graph_completed = submission.completed;
    auto &screen_overlay_outputs = post.screen_overlay;
    if (!vfx.screen.empty() && renderer.config.screen_overlay_intensity > 0)
    {
        const auto gradient = imports.Texture(renderer.vfx_gradient, Access::ShaderRead, "VfxScreenGradient");
        versions.screen_overlay_gradient = renderer.graph.Version(gradient);
        ScreenOverlayInputs overlay_inputs;
        overlay_inputs.commands = vfx.screen;
        overlay_inputs.gradient = versions.screen_overlay_gradient;
        overlay_inputs.gradient_resource = renderer.vfx_gradient.resource.Get();
        overlay_inputs.render_active = owned_view.state.render_active;
        overlay_inputs.output_active = {owned_view.width, owned_view.height};
        const auto inverse_view = DirectX::XMLoadFloat4x4(&owned_view.sdk_camera.inverse_view);
        DirectX::XMStoreFloat3(&overlay_inputs.camera_right, inverse_view.r[0]);
        DirectX::XMStoreFloat3(&overlay_inputs.camera_up, inverse_view.r[1]);
        overlay_inputs.intensity = renderer.config.screen_overlay_intensity;
        overlay_inputs.frame_slot = frame_slot;
        overlay_inputs.completed = graph_completed;
        const auto registered_overlay = owned_view.screen_overlay.RegisterMask(renderer.graph, overlay_inputs,
                screen_overlay_outputs);
        if (!registered_overlay) return registered_overlay;
        pending_effects.screen_overlay = screen_overlay_outputs.active;
    }
    if (screen_overlay_outputs.active)
    {
        constants.lod_clock.w |= HS_FRAME_VFX_REACTIVE;
        renderer.device->CopyDescriptorsSimple(1, FrameCpuDescriptor(view_heaps, kVfxScreenReadDescriptorOffset),
            screen_overlay_outputs.reactive_srv, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    else
        WriteTextureDescriptor(view_heaps, kVfxScreenReadDescriptorOffset, nullptr, DXGI_FORMAT_R8_UNORM);
    return Result::Success();
}
}
