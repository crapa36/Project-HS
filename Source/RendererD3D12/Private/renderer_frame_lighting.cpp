#include "renderer_frame_lighting.hpp"

#include "renderer_frame_stages.hpp"

namespace hs
{
void ReadLighting(PassBuilder &pass, const LightingReads &reads)
{
    if (reads.local_shadows.resources[0])
        for (const auto version : {reads.local_shadows.metadata, reads.local_shadows.records,
                reads.local_shadows.static_bank, reads.local_shadows.dynamic_bank, reads.local_shadows.draw_records})
            pass.Read(version, Access::AllShaderRead);
    if (reads.local_probes.record_resource)
        for (const auto version : {reads.local_probes.radiance, reads.local_probes.prefiltered,
                reads.local_probes.sh, reads.local_probes.records})
            if (version.resource) pass.Read(version, Access::AllShaderRead);
    if (reads.virtual_shadows.resources[0])
        for (const auto version : {reads.virtual_shadows.metadata, reads.virtual_shadows.page_table,
                reads.virtual_shadows.static_bank, reads.virtual_shadows.dynamic_bank, reads.virtual_shadows.draw_records})
            pass.Read(version, Access::ShaderRead);
    pass.Read(reads.probe.radiance, Access::ShaderRead);
    pass.Read(reads.probe.prefiltered, Access::ShaderRead);
    pass.Read(reads.probe.irradiance, Access::ShaderRead);
    pass.Read(reads.lights.lights, Access::AllShaderRead);
    pass.Read(reads.lights.grid, Access::AllShaderRead);
}

void ReadVolumetrics(PassBuilder &pass, const VolumetricOutputs &volumetrics, ResourceVersion raw_hdr)
{
    if (!volumetrics.constant_resource) return;
    for (const auto version : {volumetrics.constants, volumetrics.filtered_scattering.version,
            volumetrics.column_depth.version, volumetrics.cumulative_transport.version, raw_hdr})
        pass.Read(version, Access::AllShaderRead);
}

Result RecordDeferredLighting(RenderPassContext &context, const DeferredLightingPass &pass)
{
    auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
    BindGraphics(list, pass.bindings);
    if (pass.clear_targets)
    {
        constexpr float clear[] = {0, 0, 0, 0};
        list->ClearRenderTargetView(pass.targets[0], clear, 0, nullptr);
        for (std::size_t index = 0; index < pass.auxiliary.size(); ++index)
            if (pass.auxiliary[index]) list->ClearRenderTargetView(pass.targets[index + 1], clear, 0, nullptr);
    }
    list->OMSetRenderTargets(static_cast<UINT>(pass.targets.size()), pass.targets.data(), FALSE, nullptr);
    const auto auxiliary_mask = static_cast<unsigned>(pass.auxiliary[0] != nullptr) |
        (static_cast<unsigned>(pass.auxiliary[1] != nullptr) << 1);
    list->SetPipelineState(pass.pipelines[auxiliary_mask].Get());
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    AdaptiveShadingRasterScope rate_scope;
    if (auto bound = pass.adaptive_shading.BeginRaster(context, pass.adaptive_outputs, rate_scope); !bound)
        return bound;
    list->DrawInstanced(3, 1, 0, 0);
    return Result::Success();
}

Result PrepareFrameLighting(const FrameSetup &setup, const FrameLights &lights, FrameHistory &history,
    const FrameCamera &camera, const FrameConstants &constants, const FrameScene &scene,
    const FrameGeometry &geometry, FrameLighting &lighting)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto near_plane = setup.view_input.near_plane;
    const auto far_plane = setup.view_input.far_plane;
    const bool use_visibility = setup.use_visibility;
    const auto foliage_density = renderer.QualityProfileFor(renderer.config.foliage_quality).foliage_density;
    const auto &static_scene = scene.static_scene;
    auto &ambient_constants = lighting.ambient_constants;
    const auto &primary_sun = lights.primary_sun;
    auto &bucket_pages = geometry.pages;
    const auto ao_csm_adaptive_status = owned_view.adaptive_shading.Status();
    lighting.overlap_ao_csm =
        !renderer.mesh_shader_enabled && !use_visibility && renderer.enhanced &&
        setup.active_features.ao_mode == GraphicsAoMode::GTAO &&
        setup.active_features.gi_mode == GraphicsGiMode::Probe &&
        setup.active_features.reflection_mode == GraphicsReflectionMode::ScreenSpace &&
        setup.active_features.shadow_mode == GraphicsShadowMode::Raster &&
        setup.active_features.adaptive_compute_enabled && ao_csm_adaptive_status.compute_ready &&
        ao_csm_adaptive_status.usable && owned_view.ambient_occlusion.AdaptiveComputeApplied() &&
        !(owned_view.reconstruction_provider && owned_view.reconstruction_provider->Initialized()) &&
        !renderer.sdk_presentation.IsEnabled() &&
        renderer.sdk_presentation.LatencyOwner() == SdkLatencyOwner::None;
    history.view_valid = owned_view.temporal_history_valid || owned_view.hzb_history_valid;
    DirectX::XMStoreFloat4x4(&ambient_constants.world_to_view,
        camera.relative_view);
    DirectX::XMStoreFloat4x4(&ambient_constants.projection,
        camera.projection * camera.jitter_translation);
    DirectX::XMFLOAT4X4 ao_inverse_projection;
    DirectX::XMStoreFloat4x4(&ao_inverse_projection,
        DirectX::XMMatrixInverse(nullptr, DirectX::XMLoadFloat4x4(&ambient_constants.projection)));
    ambient_constants.view_xy = {ao_inverse_projection._11, ao_inverse_projection._22,
        ao_inverse_projection._41, ao_inverse_projection._42};
    ambient_constants.view_depth = {ao_inverse_projection._33, ao_inverse_projection._43,
        ao_inverse_projection._34, ao_inverse_projection._44};
    ambient_constants.previous_depth_parameters = history.view_valid
        ? owned_view.previous_projection_depth
        : DirectX::XMFLOAT4{camera.lod_projection._33, camera.lod_projection._34, camera.lod_projection._43, camera.lod_projection._44};
    ambient_constants.jitter_uv = constants.surface_jitter_uv;
    if (primary_sun)
        DirectX::XMStoreFloat4(&ambient_constants.view_toward_light, DirectX::XMVector3Normalize(
            DirectX::XMVector3TransformNormal(DirectX::XMVectorSet(-primary_sun->direction.x,
                -primary_sun->direction.y, -primary_sun->direction.z, 0.0f), camera.relative_view)));
    lighting.local_probe_inputs.scene = static_scene;
    lighting.local_probe_inputs.static_instance_generation = renderer.static_gpu_scene
        ? renderer.static_gpu_scene->instance_generation : 0;
    lighting.local_probe_inputs.foliage_density = foliage_density;
    lighting.local_probe_inputs.frame_constants = &constants;
    if (renderer.local_probes.AllocatedBytes() && static_scene && renderer.static_gpu_scene)
    {
        for (std::size_t material = 0; material < lighting.probe_page_revisions.size(); ++material)
        {
            const auto &page = material == kEnvironmentMaterialNames.size()
                ? renderer.procedural_geometry : *bucket_pages[material * 3];
            lighting.probe_page_revisions[material] = {page.page_slot,page.generation,page.index_count,
                page.source_digest,page.metadata.bounds};
        }
        lighting.local_probe_inputs.page_revisions = lighting.probe_page_revisions;
    }
    if (auto prepared = renderer.local_probes.PrepareFrameRecordData(
            lighting.local_probe_inputs, lighting.local_probe_plan); !prepared) return prepared;
    lighting.volumetric_camera.inverse_view_projection = camera.relative_inverse_view_projection;
    DirectX::XMStoreFloat4x4(&lighting.volumetric_camera.view_projection, camera.relative_clip);
    DirectX::XMStoreFloat4x4(&lighting.volumetric_camera.world_to_view,
        camera.relative_view);
    lighting.volumetric_camera.origin = camera.position;
    lighting.volumetric_camera.near_plane = near_plane;
    lighting.volumetric_camera.far_plane = far_plane;
    lighting.volumetric_previous_camera = owned_view.previous_volumetric_camera.near_plane > 0
        ? owned_view.previous_volumetric_camera : lighting.volumetric_camera;
    if (renderer.config.volumetric_quality != GraphicsOptionalQuality::Off)
    {
        lighting.volumetric_revisions.scene = lighting.local_probe_plan.revisions.static_layout;
        lighting.volumetric_revisions.probe_material = lighting.local_probe_plan.revisions.material;
        lighting.volumetric_revisions.probe_environment = lighting.local_probe_plan.revisions.environment;
        lighting.volumetric_revisions.dynamic_scene = renderer.dynamic_scene_slots.ContentRevision();
        lighting.volumetric_revisions.light = lighting.local_probe_plan.revisions.light;
        const auto mix_volumetric_revision = [](std::uint64_t &hash, std::uint64_t value) {
            hash = (hash ^ value) * 1099511628211ull;
        };
        for (const auto &source : lights.scene)
        {
            mix_volumetric_revision(lighting.volumetric_revisions.light, source.stable_id);
            mix_volumetric_revision(lighting.volumetric_revisions.light, source.generation);
            mix_volumetric_revision(lighting.volumetric_revisions.light, source.revision);
            for (const auto value : {source.direction.x, source.direction.y, source.direction.z,
                    source.color.x, source.color.y, source.color.z, source.position.x, source.position.y,
                    source.position.z, source.quantity, source.range,
                    source.emitter_radius, source.inner_cone_radians, source.outer_cone_radians})
                mix_volumetric_revision(lighting.volumetric_revisions.light, std::bit_cast<UINT>(value));
            mix_volumetric_revision(lighting.volumetric_revisions.light, static_cast<UINT>(source.type));
            mix_volumetric_revision(lighting.volumetric_revisions.light, static_cast<UINT>(source.unit));
            mix_volumetric_revision(lighting.volumetric_revisions.light, source.shadow_flags);
        }
        if (setup.volumetric_data) lighting.volumetric_revisions.volume = setup.volumetric_data->revision;
    }
    return Result::Success();
}

Result AddLightSourcePasses(const FrameSetup &setup, FrameTimings &timings, const FrameLights &lights,
    const FrameCamera &camera, const FrameScene &scene, const FrameDescriptors &descriptors,
    const FrameShadows &shadows, FrameLighting &lighting, FrameVersions &versions,
    PendingFrameEffects &pending_effects, const FrameSubmission &submission)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto frame_slot = setup.frame_slot;
    const auto near_plane = setup.view_input.near_plane;
    const auto far_plane = setup.view_input.far_plane;
    auto &prepared_scene = renderer.prepared_scene_package;
    const auto &static_scene = scene.static_scene;
    const auto &view_heaps = descriptors.heaps;
    const auto &graph_completed = submission.completed;
    auto &local_probe_outputs = lighting.local_probe_outputs;
    auto &probe_outputs = lighting.probe_outputs;
    auto &light_outputs = lighting.light_outputs;
    auto &local_shadow_outputs = shadows.local_outputs;
    const auto registered_probe = renderer.lighting_probe.Register(renderer.graph,
            graph_completed, probe_outputs);
    if (!registered_probe) return registered_probe;
    pending_effects.probe = true;
    CopyFrameDescriptors(view_heaps, kProbeDescriptorOffset, probe_outputs.srvs);
    LightListInputs light_inputs;
    light_inputs.lights = lights.scene;
    light_inputs.local_shadow_records = local_shadow_outputs.light_records;
    light_inputs.transient_light_ids = prepared_scene.transient_light_ids;
    light_inputs.render_active = owned_view.state.render_active;
    light_inputs.frame_slot = frame_slot;
    light_inputs.completed = graph_completed;
    DirectX::XMStoreFloat4x4(&light_inputs.unjittered_view, camera.view);
    DirectX::XMStoreFloat4x4(&light_inputs.unjittered_projection, camera.projection);
    light_inputs.camera_origin = camera.position;
    light_inputs.near_plane = near_plane;
    light_inputs.far_plane = far_plane;
    const auto registered_lights = owned_view.light_list.Register(renderer.graph, light_inputs, light_outputs);
    if (!registered_lights) return registered_lights;
    pending_effects.lights = true;
    CopyFrameDescriptors(view_heaps, kLightListDescriptorOffset, light_outputs.srvs);
    lighting.local_probe_inputs.completed = graph_completed;
    pending_effects.probe_scene = static_scene;
    pending_effects.local_probes = renderer.local_probes.AllocatedBytes() != 0;
    const auto registered_local_probe = renderer.local_probes.Register(renderer.graph, lighting.local_probe_inputs,
            lighting.local_probe_plan, local_probe_outputs);
    if (!registered_local_probe) return registered_local_probe;
    pending_effects.probe_revisions = local_probe_outputs.revisions;
    if (local_probe_outputs.srvs[0].ptr)
        CopyFrameDescriptors(view_heaps, kLocalProbeDescriptorOffset, local_probe_outputs.srvs);
    timings.cpu.graph_light_probes_us = timings.clock.Lap(timings.graph_lap);
    const auto decode_feedback = renderer.texture_feedback.AddDecodePass(renderer.graph, frame_slot, versions.feedback_requests);
    if (!decode_feedback) return decode_feedback;
    return Result::Success();
}

Result AddAdaptiveShadingPasses(const FrameSetup &setup, FrameTimings &timings, const FrameHistory &history,
    const FrameShadows &shadows, FrameLighting &lighting, const FrameVersions &versions,
    PendingFrameEffects &pending_effects, const FrameSubmission &submission)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto frame_slot = setup.frame_slot;
    const auto &graph_completed = submission.completed;
    auto &adaptive_outputs = lighting.adaptive_outputs;
    auto &virtual_shadow_outputs = shadows.virtual_outputs;
    auto &ambient_constants = lighting.ambient_constants;
    const auto adaptive_status = owned_view.adaptive_shading.Status();
    if (adaptive_status.raster_ready || adaptive_status.compute_ready)
    {
        AdaptiveShadingInputs adaptive_inputs;
        adaptive_inputs.depth = {versions.depth, owned_view.targets.depth.resource.Get()};
        adaptive_inputs.normal = {versions.gbuffer_normal, owned_view.targets.gbuffer_normal.resource.Get()};
        adaptive_inputs.base = {versions.gbuffer_base, owned_view.targets.gbuffer_base.resource.Get()};
        adaptive_inputs.material = {versions.gbuffer_material, owned_view.targets.gbuffer_material.resource.Get()};
        adaptive_inputs.metadata = {versions.gbuffer_metadata, owned_view.targets.gbuffer_metadata.resource.Get()};
        adaptive_inputs.motion = {versions.gbuffer_motion, owned_view.targets.gbuffer_motion.resource.Get()};
        adaptive_inputs.render_active = owned_view.state.render_active;
        adaptive_inputs.depth_parameters = {ambient_constants.projection._33, ambient_constants.projection._34,
            ambient_constants.projection._43, ambient_constants.projection._44};
        adaptive_inputs.material_policy = renderer.adaptive_material_policies;
        adaptive_inputs.frame_slot = frame_slot;
        adaptive_inputs.completed = graph_completed;
        adaptive_inputs.force_full_rate = !history.view_valid || history.new_session;
        adaptive_inputs.owners.push_back(renderer.resident_generation_lease);
        pending_effects.adaptive = true;
        if (auto registered = owned_view.adaptive_shading.Register(renderer.graph, adaptive_inputs, adaptive_outputs);
            !registered) return registered;
        if (lighting.overlap_ao_csm && shadows.csm_required)
        {
            if (!adaptive_outputs.compute_ready || !adaptive_outputs.density.version.resource)
                return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                    "AO/CSM overlap requires the current adaptive density producer.");
            renderer.graph.AddOrderingDependency(280, 2);
        }
        if (renderer.enhanced && adaptive_outputs.density.version.resource && virtual_shadow_outputs.resources[0])
            renderer.graph.AddOrderingDependency(280, 149);
    }
    timings.cpu.graph_scene_selection_us = timings.clock.Lap(timings.graph_lap);
    return Result::Success();
}

Result AddAmbientOcclusionPasses(const FrameSetup &setup, FrameTimings &timings, const FrameHistory &history,
    FrameConstants &constants, const FrameDescriptors &descriptors, FrameLighting &lighting,
    const FrameVersions &versions, PendingFrameEffects &pending_effects, const FrameSubmission &submission)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto frame_slot = setup.frame_slot;
    const auto &view_heaps = descriptors.heaps;
    const auto &graph_completed = submission.completed;
    auto &ambient_outputs = lighting.ambient_outputs;
    auto &adaptive_outputs = lighting.adaptive_outputs;
    auto &ambient_constants = lighting.ambient_constants;
    AmbientOcclusionInputs ambient_inputs{
        {versions.depth, owned_view.targets.depth.resource.Get()},
        {versions.gbuffer_normal, owned_view.targets.gbuffer_normal.resource.Get()},
        {versions.gbuffer_metadata, owned_view.targets.gbuffer_metadata.resource.Get()},
        {versions.gbuffer_motion, owned_view.targets.gbuffer_motion.resource.Get()},
        {versions.gbuffer_surface_history, owned_view.targets.gbuffer_surface_history.resource.Get()},
        owned_view.state.render_active, frame_slot, owned_view.frame_number,
        graph_completed, !history.view_valid || history.new_session};
    ambient_inputs.queue = lighting.overlap_ao_csm ? QueueHint::Compute : QueueHint::Direct;
    if (setup.active_features.ao_mode == GraphicsAoMode::GTAO || renderer.config.contact_shadows)
    {
        ambient_inputs.adaptive_density = {adaptive_outputs.density.version, adaptive_outputs.density.version.resource
            ? static_cast<ID3D12Resource *>(renderer.graph.Resolve(adaptive_outputs.density.version.resource)) : nullptr};
        const auto registered_ambient = owned_view.ambient_occlusion.Register(renderer.graph, ambient_inputs,
                ambient_constants, ambient_outputs);
        if (!registered_ambient) return registered_ambient;
        pending_effects.ambient = ambient_outputs.ao.resource || ambient_outputs.contact.resource;
        if (lighting.overlap_ao_csm && !ambient_outputs.adaptive_density_used)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "AO/CSM overlap requires the actual adaptive GTAO consumer.");
    }
    constants.lighting_options = {ambient_outputs.ao.resource ? 1.0f : 0.0f,
        ambient_outputs.contact.resource ? 1.0f : 0.0f,
        setup.active_features.gi_mode != GraphicsGiMode::Off ? 1.0f : 0.0f,
        setup.active_features.reflection_mode != GraphicsReflectionMode::Off ? 1.0f : 0.0f};
    auto ambient_descriptor = FrameCpuDescriptor(view_heaps, kViewDescriptorOffset + 3);
    if (ambient_outputs.ao_srv.ptr)
        renderer.device->CopyDescriptorsSimple(1, ambient_descriptor, ambient_outputs.ao_srv,
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    ambient_descriptor.ptr += renderer.srv_stride;
    if (ambient_outputs.contact_srv.ptr)
        renderer.device->CopyDescriptorsSimple(1, ambient_descriptor, ambient_outputs.contact_srv,
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    timings.cpu.graph_ao_us = timings.clock.Lap(timings.graph_lap);
    return Result::Success();
}

Result AddDeferredLightingPasses(const FrameSetup &setup, const FrameCamera &camera, const FrameConstants &constants,
    const FrameDescriptors &descriptors, const FrameShadows &shadows, FrameLighting &lighting,
    FrameResources &resources, FrameVersions &versions, PendingFrameEffects &pending_effects,
    const FrameSubmission &submission)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto frame_slot = setup.frame_slot;
    const auto &view_bindings = descriptors.bindings;
    const auto lighting_reads = lighting.Reads(shadows);
    const auto &graph_completed = submission.completed;
    auto &ambient_outputs = lighting.ambient_outputs;
    auto &adaptive_outputs = lighting.adaptive_outputs;
    auto lighting_pass = renderer.graph.AddPass(5, kRenderPassNames[5],
        QueueHint::Direct);
    if (adaptive_outputs.raster_ready)
        lighting_pass.Read(adaptive_outputs.rate.version, Access::ShadingRateSource);
    ReadLighting(lighting_pass, lighting_reads);
    if (ambient_outputs.ao.resource) lighting_pass.Read(ambient_outputs.ao, Access::ShaderRead);
    if (ambient_outputs.contact.resource) lighting_pass.Read(ambient_outputs.contact, Access::ShaderRead);
    lighting_pass.Read(versions.gbuffer_base, Access::ShaderRead);
    lighting_pass.Read(versions.gbuffer_normal, Access::ShaderRead);
    lighting_pass.Read(versions.gbuffer_metadata, Access::ShaderRead);
    lighting_pass.Read(versions.gbuffer_material, Access::ShaderRead);
    lighting_pass.Read(versions.depth, Access::ShaderRead);
    if (versions.shadow.resource) lighting_pass.Read(versions.shadow, Access::ShaderRead);
    lighting_pass.Read(renderer.graph.Version(resources.environment_brdf_lut), Access::ShaderRead);
    lighting_pass.Read(versions.material_parameters, Access::ShaderRead);
    lighting_pass.Read(versions.contact_map, Access::ShaderRead);
    for (std::uint32_t plane = 0; plane < renderer.material_sidecar_layout.plane_count; ++plane)
        lighting_pass.Read(versions.material_sidecars[plane], Access::ShaderRead);
    const std::array lighting_outputs{lighting_pass.Write(versions.hdr, Access::RenderTarget),
        versions.subsurface_diffuse.resource
            ? lighting_pass.Write(versions.subsurface_diffuse, Access::RenderTarget) : versions.subsurface_diffuse,
        versions.environment_specular.resource
            ? lighting_pass.Write(versions.environment_specular, Access::RenderTarget) : versions.environment_specular};
    versions.hdr = lighting_outputs[0];
    versions.subsurface_diffuse = lighting_outputs[1];
    versions.environment_specular = lighting_outputs[2];
    versions.raw_hdr = versions.hdr;
    const DeferredLightingPass deferred_lighting{
        .bindings = view_bindings,
        .targets{descriptors.RenderTarget(kHdrRtv), descriptors.RenderTarget(kLightingAuxRtvOffset), descriptors.RenderTarget(kLightingAuxRtvOffset + 1)},
        .auxiliary{owned_view.targets.subsurface_diffuse.resource.Get(),
            owned_view.targets.environment_specular.resource.Get()},
        .pipelines = renderer.deferred_pipeline,
        .clear_targets = !owned_view.view_targets_initialized,
        .adaptive_shading = owned_view.adaptive_shading,
        .adaptive_outputs = adaptive_outputs,
    };
    lighting_pass.SetExecuteChecked([deferred_lighting](RenderPassContext &context) {
        return RecordDeferredLighting(context, deferred_lighting);
    });
    SubsurfaceConstants diffusion_constants;
    diffusion_constants.inverse_view_projection = camera.relative_inverse_view_projection;
    diffusion_constants.quality_options.x = renderer.QualityProfileFor(renderer.config.material_quality).subsurface_half_samples;
    std::copy(constants.material_parameter_bases.begin(), constants.material_parameter_bases.end(),
              diffusion_constants.material_parameter_bases);
    std::copy(constants.character_material_parameter_bases.begin(), constants.character_material_parameter_bases.end(),
              diffusion_constants.character_material_parameter_bases);
    const SubsurfaceInputs diffusion_inputs{
        {versions.depth, owned_view.targets.depth.resource.Get()},
        {versions.gbuffer_normal, owned_view.targets.gbuffer_normal.resource.Get()},
        {versions.gbuffer_metadata, owned_view.targets.gbuffer_metadata.resource.Get()},
        SubsurfaceGuide{versions.subsurface_diffuse, owned_view.targets.subsurface_diffuse.resource.Get()},
        {versions.hdr, resources.opaque_hdr}, {versions.material_parameters, renderer.material_parameters.resource.Get()},
        owned_view.state.render_active, frame_slot, graph_completed};
    SubsurfaceOutputs diffusion_outputs;
    const auto registered_subsurface = owned_view.subsurface.Register(renderer.graph, diffusion_inputs,
            diffusion_constants, diffusion_outputs);
    if (!registered_subsurface) return registered_subsurface;
    pending_effects.diffusion = static_cast<bool>(diffusion_outputs.corrected.resource);
    if (diffusion_outputs.corrected.resource)
    {
        versions.hdr = diffusion_outputs.corrected;
        resources.opaque_hdr = diffusion_outputs.corrected_resource;
        lighting.opaque_hdr_srv = diffusion_outputs.corrected_srv;
    }
    return Result::Success();
}

Result AddReflectionPasses(const FrameSetup &setup, const FrameHistory &history, const FrameCamera &camera,
    const FrameConstants &constants, const FrameDescriptors &descriptors, FrameLighting &lighting,
    FrameResources &resources, FrameVersions &versions, PendingFrameEffects &pending_effects,
    const FrameSubmission &submission)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto frame_slot = setup.frame_slot;
    const auto &graph_completed = submission.completed;
    auto &ambient_outputs = lighting.ambient_outputs;
    auto &ambient_constants = lighting.ambient_constants;
    ScreenReflectionsConstants reflection_constants;
    reflection_constants.inverse_view_projection = camera.relative_inverse_view_projection;
    reflection_constants.world_to_view = ambient_constants.world_to_view;
    reflection_constants.projection = ambient_constants.projection;
    reflection_constants.previous_depth_parameters = ambient_constants.previous_depth_parameters;
    reflection_constants.jitter_uv = constants.surface_jitter_uv;
    ScreenReflectionsInputs reflection_inputs;
    reflection_inputs.depth = {versions.depth, owned_view.targets.depth.resource.Get()};
    reflection_inputs.base = {versions.gbuffer_base, owned_view.targets.gbuffer_base.resource.Get()};
    reflection_inputs.normal = {versions.gbuffer_normal, owned_view.targets.gbuffer_normal.resource.Get()};
    reflection_inputs.metadata = {versions.gbuffer_metadata, owned_view.targets.gbuffer_metadata.resource.Get()};
    reflection_inputs.material = {versions.gbuffer_material, owned_view.targets.gbuffer_material.resource.Get()};
    reflection_inputs.motion = {versions.gbuffer_motion, owned_view.targets.gbuffer_motion.resource.Get()};
    reflection_inputs.surface_history = {versions.gbuffer_surface_history, owned_view.targets.gbuffer_surface_history.resource.Get()};
    reflection_inputs.opaque_hdr = {versions.hdr, resources.opaque_hdr};
    reflection_inputs.environment_specular = {versions.environment_specular,owned_view.targets.environment_specular.resource.Get()};
    reflection_inputs.material_parameters = {versions.material_parameters, renderer.material_parameters.resource.Get()};
    reflection_inputs.sidecar_plane_count = renderer.material_sidecar_layout.plane_count;
    for (std::uint32_t plane = 0; plane < reflection_inputs.sidecar_plane_count; ++plane)
        reflection_inputs.sidecars[plane] = {versions.material_sidecars[plane], owned_view.targets.material_sidecars[plane].resource.Get()};
    reflection_inputs.frame_constants_address = descriptors.upload_address;
    reflection_inputs.render_active = owned_view.state.render_active;
    reflection_inputs.frame_slot = frame_slot;
    reflection_inputs.frame_index = owned_view.frame_number;
    reflection_inputs.completed = graph_completed;
    reflection_inputs.reset_history = !history.view_valid || history.new_session;
    reflection_inputs.ambient_visibility = {ambient_outputs.ao, ambient_outputs.ao_resource};
    reflection_inputs.ambient_visibility_enabled = static_cast<bool>(ambient_outputs.ao.resource);
    if (resources.ssr_hierarchy_allocation)
        reflection_inputs.precomputed_hierarchy = {versions.ssr_hierarchy, resources.ssr_hierarchy_allocation->resource.Get()};
    ScreenReflectionsOutputs reflection_outputs;
    const auto registered_reflections = owned_view.screen_reflections.Register(renderer.graph, reflection_inputs,
            reflection_constants, reflection_outputs);
    if (!registered_reflections) return registered_reflections;
    pending_effects.reflections = static_cast<bool>(reflection_outputs.composed.resource);
    if (reflection_outputs.composed.resource)
    {
        versions.hdr = reflection_outputs.composed;
        resources.opaque_hdr = reflection_outputs.composed_resource;
        lighting.opaque_hdr_srv = reflection_outputs.composed_srv;
    }
    return Result::Success();
}

Result AddVolumetricPasses(const FrameSetup &setup, const FrameLights &lights, const FrameHistory &history,
    const FrameCamera &camera, const FrameConstants &constants, const FrameDescriptors &descriptors,
    const FrameShadows &shadows, FrameLighting &lighting, FrameResources &resources, FrameVersions &versions,
    PendingFrameEffects &pending_effects, const FrameSubmission &submission)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto frame_slot = setup.frame_slot;
    const auto &view_bindings = descriptors.bindings;
    const auto &view_heaps = descriptors.heaps;
    const auto &graph_completed = submission.completed;
    auto &volumetric_outputs = lighting.volumetric_outputs;
    auto &local_probe_outputs = lighting.local_probe_outputs;
    auto &light_outputs = lighting.light_outputs;
    auto &virtual_shadow_outputs = shadows.virtual_outputs;
    auto &local_shadow_outputs = shadows.local_outputs;
    const auto &primary_sun = lights.primary_sun;
    versions.volumetric_source_hdr = versions.hdr;
    if (renderer.config.volumetric_quality != GraphicsOptionalQuality::Off)
    {
        VolumetricInputs inputs{.depth={versions.depth, owned_view.targets.depth.resource.Get()},
            .hdr={versions.hdr, resources.opaque_hdr}, .lights=light_outputs,
            .shadows=virtual_shadow_outputs, .local_shadows=local_shadow_outputs};
        if (setup.volumetric_data) inputs.volumes = setup.volumetric_data->volumes;
        inputs.probe_ready = local_probe_outputs.enabled && local_probe_outputs.grid_baked;
        inputs.sky_ambient = renderer.lighting_probe.AmbientRadiance();
        inputs.aerial_start_m = std::max(inputs.aerial_start_m, camera.distance);
        if (primary_sun)
        {
            inputs.primary_sun_toward = {-primary_sun->direction.x, -primary_sun->direction.y, -primary_sun->direction.z};
            inputs.has_primary_sun = true;
        }
        if (inputs.probe_ready)
        {
            inputs.probe_sh = {local_probe_outputs.sh, local_probe_outputs.sh_resource};
            inputs.probe_records = {local_probe_outputs.records, local_probe_outputs.record_resource};
        }
        inputs.camera = lighting.volumetric_camera;
        inputs.previous_camera = lighting.volumetric_previous_camera;
        inputs.render_active = owned_view.state.render_active; inputs.frame_slot = frame_slot; inputs.frame_index = owned_view.frame_number;
        inputs.completed = graph_completed;
        inputs.reset_history = !history.view_valid || history.new_session;
        inputs.revisions = lighting.volumetric_revisions;
        if (shadows.csm_required)
        {
            inputs.compact_shadow.atlas = {versions.shadow, owned_view.shadow_atlas.resource.Get()};
            inputs.compact_shadow.identity = {static_cast<UINT>(primary_sun->stable_id), static_cast<UINT>(primary_sun->stable_id >> 32), primary_sun->generation, 1};
            inputs.compact_shadow.receiver_bias = 0.0f;
            for (std::size_t cascade = 0; cascade < 3; ++cascade)
            {
                DirectX::XMStoreFloat4x4(&inputs.compact_shadow.view_projection[cascade],
                    DirectX::XMMatrixTranspose(DirectX::XMLoadFloat4x4(&constants.shadow_view_projection[cascade])));
                inputs.compact_shadow.atlas_scale_offset[cascade] = constants.shadow_atlas_scale_offset[cascade];
            }
        }
        const auto frame_descriptor_base = FrameCpuDescriptor(view_heaps, 0);
        auto volume_base = frame_descriptor_base;
        volume_base.ptr += SIZE_T(kVolumetricDescriptorOffset) * renderer.srv_stride;
        for (const auto &copy : kVolumetricFrameInputCopies)
        {
            auto volume_target = volume_base; volume_target.ptr += SIZE_T(copy.target) * renderer.srv_stride;
            auto source = frame_descriptor_base; source.ptr += SIZE_T(copy.source) * renderer.srv_stride;
            renderer.device->CopyDescriptorsSimple(copy.count, volume_target, source, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        }
        auto table = view_bindings.tables.texture; table.ptr += UINT64(kVolumetricDescriptorOffset) * renderer.srv_stride;
        inputs.bind_shaders = [heap = renderer.srv_gpu_heap, table](ID3D12GraphicsCommandList *list) -> Result {
            ID3D12DescriptorHeap *heaps[]{heap.Get()};
            list->SetDescriptorHeaps(1, heaps);
            list->SetComputeRootDescriptorTable(0, table);
            return Result::Success();
        };
        pending_effects.volumetrics = true;
        const auto registered_volumetrics = owned_view.volumetrics.Register(renderer.graph, inputs, volumetric_outputs);
        if (!registered_volumetrics) return registered_volumetrics;
        versions.hdr = volumetric_outputs.resolved.version; resources.opaque_hdr = volumetric_outputs.resolved.resource;
        lighting.opaque_hdr_srv = volumetric_outputs.resolved.srv;
    }
    if (lighting.opaque_hdr_srv.ptr)
    {
        for (const auto offset : {0u, kToneMapInputDescriptorOffset, kFxaaInputDescriptorOffset})
        {
            const auto descriptor = FrameCpuDescriptor(view_heaps, offset + 4);
            renderer.device->CopyDescriptorsSimple(1, descriptor, lighting.opaque_hdr_srv,
                D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        }
    }
    return Result::Success();
}
}
