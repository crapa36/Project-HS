#include "renderer_frame_stages.hpp"

#include "renderer_caster_storage.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <cstring>

#if defined(HS_DEVELOPMENT_TOOLS)
#include <imgui.h>
#include <imgui_impl_dx12.h>
#endif

namespace hs
{
PendingHlodFrame::~PendingHlodFrame()
{
    if (completed || !state.registered || !renderer.hlod_runtime) return;
    CompletionSet completion;
    for (const auto version : {state.outputs.leaf_masks, state.outputs.proxy_selection,
        state.outputs.indexed_commands, state.outputs.mesh_commands, state.outputs.command_counts,
        state.outputs.page_demand, state.outputs.status})
        completion.Merge(renderer.graph.ResourceCompletion(version.resource));
    completion.Merge(renderer.graph.ResourceCompletion(state.refs));
    completion.Merge(renderer.graph.ResourceCompletion(state.readback));
    frame.completion.Merge(completion);
    (void)state.view->system.CompleteSubmission(renderer.graph, completion, false);
    renderer.frame_submission_faulted = true;
}

PendingFrameEffects::~PendingFrameEffects()
{
    if (!ambient && !reconstruction && !diffusion && !reflections && !transparency && !probe && !hdr_post && !lights && !shadows && !local_probes && !volumetrics && !presentation && !local_shadows && !screen_overlay && !adaptive) return;
    frame.completion.Merge(completion);
    if (adaptive)
        (void)view.adaptive_shading.CompleteSubmission(renderer.graph, completion, false);
    if (ambient)
        (void)view.ambient_occlusion.CompleteSubmission(renderer.graph, completion, false);
    if (reconstruction)
        (void)view.reconstruction_guides.CompleteSubmission(renderer.graph, completion, false);
    if (presentation)
        (void)renderer.presentation_guides.CompleteSubmission(renderer.graph, completion, false);
    if (diffusion)
        (void)view.subsurface.CompleteSubmission(renderer.graph, completion, false);
    if (reflections)
        (void)view.screen_reflections.CompleteSubmission(renderer.graph, completion, false);
    if (transparency)
        (void)view.translucency.CompleteSubmission(renderer.graph, completion, false);
    if (probe)
        (void)renderer.lighting_probe.CompleteSubmission(renderer.graph, completion, false);
    if (hdr_post)
        (void)view.hdr_post.CompleteSubmission(renderer.graph, completion, false);
    if (screen_overlay)
        (void)view.screen_overlay.CompleteSubmission(renderer.graph, completion, false);
    if (lights)
        (void)view.light_list.CompleteSubmission(renderer.graph, completion, false);
    if (shadows)
        (void)view.virtual_shadows.CompleteSubmission(renderer.graph, completion, false);
    if (local_shadows)
        (void)view.local_shadows.CompleteSubmission(renderer.graph, completion, false);

    if (local_probes)
        (void)renderer.local_probes.CompleteSubmission(renderer.graph, completion, false, probe_scene, probe_revisions);
    if (volumetrics)
        (void)view.volumetrics.CompleteSubmission(renderer.graph, completion, false);
    view.temporal_history_valid = false;
    view.hzb_history_valid = false;
    renderer.frame_submission_faulted = true;
}

Result PrepareFrameExecution(const FrameSetup &setup, FrameTimings &timings, const FrameConstants &constants,
    const FrameStreaming &streaming, const FrameDescriptors &descriptors, const FrameLighting &lighting,
    const FrameTranslucency &translucency, const FrameResources &resources, FrameSubmission &submission)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto frame_slot = setup.frame_slot;
    auto &transient_pool = owned_view.targets.transient_pools[frame_slot];
    const auto &view_heaps = descriptors.heaps;
    auto &volumetric_outputs = lighting.volumetric_outputs;
    auto &hero_outputs = translucency.outputs;
    GraphExecutionStats prepare_cpu;
    if (auto prepared = renderer.graph.Prepare(transient_pool,
            renderer.config.capture_timing_stream ? &prepare_cpu : nullptr); !prepared) return prepared;
    timings.cpu.graph_prepare_us = timings.clock.Stage();
    timings.cpu.graph_prepare_validation_us = prepare_cpu.cpu_prepare_validation_us;
    timings.cpu.graph_prepare_info_key_us = prepare_cpu.cpu_prepare_info_key_us;
    timings.cpu.graph_prepare_compile_us = prepare_cpu.cpu_prepare_compile_us;
    timings.cpu.graph_prepare_transient_us = prepare_cpu.cpu_prepare_transient_us;
#if defined(HS_DEVELOPMENT_TOOLS)
    timings.cpu.graph_prepare_us += streaming.upload_prepare_stats.cpu_prepare_validation_us +
        streaming.upload_prepare_stats.cpu_prepare_info_key_us + streaming.upload_prepare_stats.cpu_prepare_compile_us +
        streaming.upload_prepare_stats.cpu_prepare_transient_us;
    timings.cpu.graph_prepare_validation_us += streaming.upload_prepare_stats.cpu_prepare_validation_us;
    timings.cpu.graph_prepare_info_key_us += streaming.upload_prepare_stats.cpu_prepare_info_key_us;
    timings.cpu.graph_prepare_compile_us += streaming.upload_prepare_stats.cpu_prepare_compile_us;
    timings.cpu.graph_prepare_transient_us += streaming.upload_prepare_stats.cpu_prepare_transient_us;
#endif
    frame.timestamp_passes.clear();
#if defined(HS_DEVELOPMENT_TOOLS)
    frame.timing_closure_slots.clear();
    frame.timing_closure_imports_ready = false;
#endif
    std::optional<std::array<std::uint32_t, 2>> timestamp_endpoint_positions;
    if (submission.CollectsGpuTiming())
    {
        submission.timing_query_pairs = submission.timing_mode == GpuTimingMode::Critical ? 2u : renderer.graph.PassCount();
        if (auto prepared = renderer.PrepareFrameTimestamps(frame, submission.timing_query_pairs,
                submission.timing_mode == GpuTimingMode::Full && renderer.copy_queue_timestamp_queries_supported);
            !prepared)
            return prepared;
        if (auto collected = CollectTimestampPasses(renderer.graph, renderer.graph_queue_executor,
                submission.timing_mode == GpuTimingMode::Critical, frame.timestamp_passes, timestamp_endpoint_positions);
            !collected)
            return collected;
#if defined(HS_DEVELOPMENT_TOOLS)
        if (submission.timing_mode == GpuTimingMode::Full && !submission.output_dependency_interval)
        {
            frame.timing_closure_slots = renderer.graph.OutputDependencyClosureSlots(38);
            frame.timing_closure_imports_ready = renderer.graph.OutputClosureImportsReady(
                frame.timing_closure_slots, renderer.graph_queue_executor.Completed());
        }
#endif
    }
    D3D12_RENDER_TARGET_VIEW_DESC hdr_rtv_description{};
    hdr_rtv_description.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    hdr_rtv_description.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    D3D12_SHADER_RESOURCE_VIEW_DESC hdr_srv_description{};
    hdr_srv_description.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    hdr_srv_description.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    hdr_srv_description.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    hdr_srv_description.Texture2D.MipLevels = 1;
    if (renderer.config.bloom)
    {
        auto bloom_cpu = FrameCpuDescriptor(view_heaps, kBloomTextureDescriptorOffset);
        const std::array bloom_handles{resources.bloom_half, resources.bloom_quarter, resources.bloom_half_combined};
        const std::array bloom_rtvs{descriptors.RenderTarget(kBloomRtvOffset), descriptors.RenderTarget(kBloomRtvOffset + 1),
                                   descriptors.RenderTarget(kBloomRtvOffset + 2)};
        for (std::size_t index = 0; index < bloom_handles.size(); ++index)
        {
            auto *resource = static_cast<ID3D12Resource *>(
                renderer.graph.Resolve(bloom_handles[index]));
            if (!resource)
                return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                                       "Prepared bloom resource is missing.");
            renderer.device->CreateRenderTargetView(resource, &hdr_rtv_description,
                                                  bloom_rtvs[index]);
            renderer.device->CreateShaderResourceView(resource, &hdr_srv_description,
                                                    bloom_cpu);
            bloom_cpu.ptr += renderer.srv_stride;
        }
    }
    renderer.PublishFrameDescriptors(frame_slot, hero_outputs.descriptors,
        volumetric_outputs.descriptor_suffix);
    if (submission.CollectsGpuTiming())
    {
        constexpr std::array timing_queues{QueueHint::Direct, QueueHint::Compute, QueueHint::Copy};
        for (const auto hint : timing_queues)
        {
            if (hint == QueueHint::Copy &&
                (submission.timing_mode != GpuTimingMode::Full || !renderer.copy_queue_timestamp_queries_supported))
                continue;
            const auto queue_index = static_cast<std::size_t>(hint);
            submission.options.timestamp_query_heaps[queue_index] = frame.timestamp_heaps[queue_index].Get();
            submission.options.timestamp_readbacks[queue_index] =
                frame.timestamp_readbacks[queue_index].resource.Get();
        }
        submission.options.timestamp_endpoint_positions = timestamp_endpoint_positions;
    }
    submission.options.task_system = renderer.config.task_system;
    frame.timing_prior_output_completion = owned_view.timing_source_output_completion;
#if defined(HS_DEVELOPMENT_TOOLS)
    if (!frame.texture_upload_timing.recorded)
        CalibrateQueueClocks(renderer.graph_queue_executor, setup.full_timing_capture, frame.timing_clock_before);
#endif
    frame.cpu_qpc_frequency = 0;
    if (renderer.config.capture_timing_stream)
    {
        LARGE_INTEGER frequency{};
        if (QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0)
            frame.cpu_qpc_frequency = static_cast<std::uint64_t>(frequency.QuadPart);
        if (submission.timing_mode == GpuTimingMode::Full)
        {
            submission.options.cpu_pass_timings = frame.timestamp_passes.data();
            submission.options.cpu_pass_timing_count = frame.timestamp_passes.size();
        }
    }
    if (auto marked = !streaming.submit_started
            ? renderer.sdk_presentation.Marker(owned_view.sdk_frame_identity, SdkLatencyMarker::RenderSubmitStart)
            : Result::Success(); !marked)
        return marked;
    // Prepare on cached CPU memory; upload heaps are write-only from the CPU.
    std::memcpy(frame.mapped, &constants, sizeof(constants));
    return Result::Success();
}

Result ExecuteFrameGraph(const FrameSetup &setup, const FrameHistory &history, const FrameInstances &instances,
    const FrameStreaming &streaming, const FrameResources &resources, PendingFrameEffects &pending_effects,
    FrameSubmission &submission)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto frame_slot = setup.frame_slot;
    auto &dynamic_scene = instances.current->scene;
    auto &imports = resources.imports;
    auto &submitted_completion = pending_effects.completion;
#if defined(HS_DEVELOPMENT_TOOLS)
    frame.timing_execute_begin_qpc = renderer.config.capture_timing_stream ? RendererDiagnosticsCounter() : 0;
#endif
    const auto graph_result = renderer.graph_queue_executor.Execute(
        renderer.graph, frame_slot, renderer.enhanced ? BarrierMode::Enhanced : BarrierMode::Legacy,
        submitted_completion, &submission.options);
    submission.graph_stats = renderer.graph_queue_executor.LastExecutionStats();
#if defined(HS_DEVELOPMENT_TOOLS)
    submission.graph_stats.direct_batches += streaming.upload_stats.direct_batches;
    submission.graph_stats.compute_batches += streaming.upload_stats.compute_batches;
    submission.graph_stats.copy_batches += streaming.upload_stats.copy_batches;
    submission.graph_stats.cross_queue_waits += streaming.upload_stats.cross_queue_waits;
    submission.graph_stats.record_jobs += streaming.upload_stats.record_jobs;
    submission.graph_stats.cpu_plan_us += streaming.upload_stats.cpu_plan_us;
    submission.graph_stats.cpu_record_us += streaming.upload_stats.cpu_record_us;
    submission.graph_stats.cpu_submit_us += streaming.upload_stats.cpu_submit_us;
    renderer.last_frame_graph_stats = submission.graph_stats;
#endif
    if (!graph_result)
    {
        frame.completion.Merge(submitted_completion);
        for (const auto &[resource, handle] : imports.imported)
            resource->graph_completion.Merge(submitted_completion);
        dynamic_scene.graph_completion.Merge(submitted_completion);
        if (instances.separate_previous_scene)
            history.instances->scene.graph_completion.Merge(submitted_completion);
        renderer.texture_feedback.MarkSubmitted(frame_slot, submitted_completion);
        if (submitted_completion.direct || submitted_completion.compute || submitted_completion.copy ||
            renderer.texture_streaming.HasStartedWork())
        {
            renderer.render_package_id = renderer.active_render_package_id;
            renderer.static_scene_fence_unreliable = true;
            renderer.frame_submission_faulted = true;
        }
        owned_view.temporal_history_valid = false;
        owned_view.hzb_history_valid = false;
        renderer.MarkClusterFrameUse(frame_slot, submitted_completion);
        for (auto &skin_frame : renderer.frames) skin_frame.skin_cache_valid = false;
        return graph_result;
    }
    return Result::Success();
}

void CommitFrameInstances(const FrameSetup &setup, const FrameHistory &history, const FrameScene &scene,
    FrameInstances &instances, const FrameResources &resources)
{
    auto &renderer = setup.renderer;
    auto &frame = setup.frame;
    const auto &snapshot = setup.input.snapshots.current;
    auto &prepared_scene = renderer.prepared_scene_package;
    const auto &render_instances = prepared_scene.ordered_instances;
    auto &dynamic_scene = instances.current->scene;
    auto &imports = resources.imports;
    const auto &grass_contact = instances.grass_contact;
    for (const auto &[resource, handle] : imports.imported)
    {
        resource->graph_access = renderer.graph.FinalAccess(handle);
        resource->graph_queue = renderer.graph.FinalQueue(handle);
        resource->graph_completion.Merge(renderer.graph.ResourceCompletion(handle));
    }
    if (grass_contact.advance_contact)
    {
        const auto &position = render_instances[scene.archer_range.first].position;
        renderer.contact_time = snapshot.header.simulation_time;
        renderer.contact_position = {position.x, position.z};
    }
    else if (grass_contact.contact_restart) renderer.contact_time.reset();
    renderer.dynamic_scene_slots.Commit();
    dynamic_scene.graph_access = renderer.graph.FinalAccess(resources.dynamic_instances);
    dynamic_scene.graph_queue = renderer.graph.FinalQueue(resources.dynamic_instances);
    dynamic_scene.graph_completion.Merge(renderer.graph.ResourceCompletion(resources.dynamic_instances));
    instances.current->uploaded_revision = renderer.dynamic_scene_slots.PayloadRevision();
    instances.current->slot_count = instances.slot_count;
    instances.current->entity_surface_bytes = prepared_scene.entity_surfaces.Bytes().size();
    instances.current->clock_epoch = snapshot.header.clock.epoch;
    instances.current->clock_mode = snapshot.header.clock.mode;
    instances.current->simulation_time = snapshot.header.simulation_time;
    instances.current->initialized = true;
    renderer.canonical_instance_current = instances.current;
    if (history.new_session)
        for (auto &skin_frame : renderer.frames) skin_frame.skin_cache_valid = false;
    frame.skin_cache_valid = instances.skinned;
    if (instances.skinned)
    {
        const auto current_skin_vertex_completion =
            renderer.graph.ResourceCompletion(resources.skin_cache);
        const auto current_skin_bounds_completion =
            renderer.graph.ResourceCompletion(resources.skin_bounds);
        frame.skin_cache_use_completion = current_skin_vertex_completion;
        frame.skin_cache_use_completion.Merge(current_skin_bounds_completion);
        frame.skin_cache_vertices.graph_access = renderer.graph.FinalAccess(resources.skin_cache);
        frame.skin_cache_vertices.graph_queue = renderer.graph.FinalQueue(resources.skin_cache);
        frame.skin_cache_vertices.graph_completion.Merge(current_skin_vertex_completion);
        frame.skin_cache_bounds.graph_access = renderer.graph.FinalAccess(resources.skin_bounds);
        frame.skin_cache_bounds.graph_queue = renderer.graph.FinalQueue(resources.skin_bounds);
        frame.skin_cache_bounds.graph_completion.Merge(current_skin_bounds_completion);
        if (history.skin_valid)
        {
            const auto previous_completion =
                renderer.graph.ResourceCompletion(resources.previous_skin_cache);
            history.skin->skin_cache_use_completion.Merge(previous_completion);
            history.skin->skin_cache_vertices.graph_access =
                renderer.graph.FinalAccess(resources.previous_skin_cache);
            history.skin->skin_cache_vertices.graph_queue =
                renderer.graph.FinalQueue(resources.previous_skin_cache);
            history.skin->skin_cache_vertices.graph_completion.Merge(previous_completion);
        }
        frame.skin_cache_vertex_read = true;
        frame.skin_cache_bounds_read = true;
        frame.skin_cache_valid = true;
        const auto &current_skin_deformation = instances.staged_skin;
        current_skin_deformation->skin_cache_vertices.graph_access =
            renderer.graph.FinalAccess(resources.skin_cache);
        current_skin_deformation->skin_cache_vertices.graph_queue =
            renderer.graph.FinalQueue(resources.skin_cache);
        current_skin_deformation->skin_cache_vertices.graph_completion.Merge(
            renderer.graph.ResourceCompletion(resources.skin_cache));
        current_skin_deformation->skin_cache_bounds.graph_access =
            renderer.graph.FinalAccess(resources.skin_bounds);
        current_skin_deformation->skin_cache_bounds.graph_queue =
            renderer.graph.FinalQueue(resources.skin_bounds);
        current_skin_deformation->skin_cache_bounds.graph_completion.Merge(
            renderer.graph.ResourceCompletion(resources.skin_bounds));
        current_skin_deformation->skin_cache_valid = true;
        current_skin_deformation->skin_cache_use_completion.Merge(frame.skin_cache_use_completion);
        renderer.canonical_skin_frames.push_back(current_skin_deformation);
        renderer.canonical_skin_current = current_skin_deformation;
    }
    if (instances.separate_previous_scene)
    {
        auto &previous_scene = history.instances->scene;
        previous_scene.graph_access = renderer.graph.FinalAccess(resources.previous_instances);
        previous_scene.graph_queue = renderer.graph.FinalQueue(resources.previous_instances);
        previous_scene.graph_completion.Merge(renderer.graph.ResourceCompletion(resources.previous_instances));
    }
#if defined(HS_DEVELOPMENT_TOOLS)
    frame.timing_execute_end_qpc = renderer.config.capture_timing_stream ? RendererDiagnosticsCounter() : 0;
#endif
}

void RecordFrameSubmission(const FrameSetup &setup, FrameTimings &timings, const FrameStreaming &streaming,
    const FrameUi &ui, const FrameResources &resources, const PendingFrameEffects &pending_effects,
    FrameSubmission &submission)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto &view_input = setup.view_input;
    const auto frame_slot = setup.frame_slot;
    const auto &submitted_completion = pending_effects.completion;
    const auto completed_at_submit = renderer.graph_queue_executor.Completed();
    frame.timing_backlog_at_submit = frame.timing_prior_output_completion.direct &&
        frame.timing_prior_output_completion.direct > completed_at_submit.direct;
    owned_view.timing_source_output_completion = renderer.graph.ResourceCompletion(resources.back_buffer);
    if (ui.redraw) owned_view.ui_draw_content[frame_slot] = setup.input.ui_draw_content;
    timings.clock.stage_start = timings.clock.Now();
    timings.cpu.graph_plan_us = submission.graph_stats.cpu_plan_us;
    timings.cpu.graph_record_us = submission.graph_stats.cpu_record_us;
    timings.cpu.graph_submit_us = submission.graph_stats.cpu_submit_us;
    const bool measure_submit = renderer.config.capture_timing_stream || renderer.auto_fg_cadence_tracking;
    submission.submit_qpc = measure_submit ? RendererDiagnosticsCounter() : 0;
    renderer.render_package_id = renderer.active_render_package_id;
    frame.submitted_frame_id = ++renderer.rendered_submission_count;
#if defined(HS_DEVELOPMENT_TOOLS)
    frame.constants_submission_id = frame.submitted_frame_id;
#endif
    owned_view.last_submitted_frame_slot = frame_slot;
    owned_view.last_submitted_frame_id = frame.submitted_frame_id;
    frame.submitted_view_id = view_input.id.value;
    frame.timing_source_sequence = ++owned_view.timing_source_sequence;
    frame.timing_kind = GpuFrameTimingKind::Unavailable;
    frame.timing_mode = submission.timing_mode;
    frame.timing_layout_capacity = submission.timing_query_pairs;
    if (submission.CollectsGpuTiming()) ++frame.timing_layout_generation;
    if (submission.CollectsGpuTiming())
    {
        frame.timing_kind = submission.output_dependency_interval ? GpuFrameTimingKind::OutputDependencyInterval :
            GpuFrameTimingKind::SourceOutputReady;
        frame.timing_generation = renderer.view_configuration_revision;
        frame.timing_resize_epoch = owned_view.state.resize_epoch;
        frame.timing_render_active = owned_view.state.render_active;
        frame.timing_quality_generation = owned_view.state.quality_generation;
        frame.timing_provider_generation = owned_view.state.provider_generation;
        frame.timing_frame_generation_enabled = renderer.sdk_presentation.IsEnabled();
    }
    frame.completion = submitted_completion;
    frame.completion.Merge(streaming.upload_completion);
    renderer.texture_feedback.MarkSubmitted(frame_slot, submitted_completion);
    for (const auto &binding : owned_view.scratch_texture_bindings)
        if (binding.sampled.resource)
            renderer.texture_streaming.MarkUse(binding.texture, renderer.graph.ResourceCompletion(binding.sampled.resource));
}

Result CompleteFrameServices(const FrameSetup &setup, const FrameScene &scene, const FrameLighting &lighting,
    const FrameVersions &versions, PendingFrameEffects &pending_effects)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto &static_scene = scene.static_scene;
    const auto &submitted_completion = pending_effects.completion;
    if (pending_effects.adaptive)
    {
        if (auto completed = owned_view.adaptive_shading.CompleteSubmission(renderer.graph,
                submitted_completion, true); !completed) return completed;
        pending_effects.adaptive = false;
    }
    if (auto marked = renderer.sdk_presentation.Marker(owned_view.sdk_frame_identity, SdkLatencyMarker::RenderSubmitEnd); !marked)
        return marked;
    if (pending_effects.presentation)
    {
        if (auto submitted = renderer.sdk_presentation.NotifySubmission(owned_view.sdk_frame_identity,
                renderer.graph_queue_executor.NativeQueue(QueueHint::Direct),
                renderer.graph_queue_executor.NativeFence(QueueHint::Direct),
                renderer.graph.ResourceCompletion(versions.back_buffer.resource).direct); !submitted) return submitted;
        if (auto completed = renderer.presentation_guides.CompleteSubmission(renderer.graph,
                submitted_completion, true); !completed) return completed;
        pending_effects.presentation = false;
    }
    if (pending_effects.local_probes)
    {
        if (auto completed = renderer.local_probes.CompleteSubmission(renderer.graph,
                submitted_completion, true, static_scene, pending_effects.probe_revisions); !completed) return completed;
        pending_effects.local_probes = false;
    }
    if (pending_effects.volumetrics)
    {
        if (auto completed = owned_view.volumetrics.CompleteSubmission(renderer.graph, submitted_completion, true); !completed) return completed;
        pending_effects.volumetrics = false;
        owned_view.previous_volumetric_camera = lighting.volumetric_camera;
    }
    if (pending_effects.screen_overlay)
    {
        if (auto completed = owned_view.screen_overlay.CompleteSubmission(renderer.graph,
                submitted_completion, true); !completed) return completed;
        pending_effects.screen_overlay = false;
    }
    if (pending_effects.lights)
    {
        pending_effects.lights = false;
        if (auto completed = owned_view.light_list.CompleteSubmission(renderer.graph,
                submitted_completion, true); !completed) return completed;
    }

    if (pending_effects.shadows)
    {
        if (auto completed = owned_view.virtual_shadows.CompleteSubmission(renderer.graph,
                submitted_completion, true); !completed) return completed;
        pending_effects.shadows = false;
    }
    if (pending_effects.local_shadows)
    {
        if (auto completed = owned_view.local_shadows.CompleteSubmission(renderer.graph, submitted_completion, true); !completed) return completed;
        pending_effects.local_shadows = false;
    }
    return Result::Success();
}

void CommitFrameShadows(const FrameSetup &setup, const FrameLights &lights, FrameShadows &shadows)
{
    auto &owned_view = setup.owned_view;
    auto &static_shadow_batch = shadows.static_batch;
    auto &virtual_shadow_inputs = shadows.virtual_inputs;
    const auto &primary_sun = lights.primary_sun;
    if ((primary_sun && owned_view.virtual_shadows.AllocatedBytes() != 0) || owned_view.local_shadows.AllocatedBytes() != 0)
    {
        CommitShadowCasterStorage(owned_view.previous_shadow_casters,owned_view.scratch_shadow_casters,shadows.current_casters);
#if defined(HS_DEVELOPMENT_TOOLS)
        owned_view.static_membership_builds += shadows.membership_build_pending;
        owned_view.static_binding_rebinds += shadows.binding_rebind_pending;
#endif
        if(static_shadow_batch && !static_shadow_batch->settled)
        {
            for(auto &caster:static_shadow_batch->records)
                AdvanceShadowCasterHistory(caster);
            static_shadow_batch->revision=++owned_view.static_shadow_caster_revision;
            static_shadow_batch->settled=true;
        }
        owned_view.static_shadow_casters=std::move(static_shadow_batch);
        if (primary_sun && owned_view.virtual_shadows.AllocatedBytes() != 0) owned_view.shadow_sway = virtual_shadow_inputs.sway;
    }
}

Result CompleteFrameEffects(const FrameSetup &setup, const FrameTimings &timings, FrameGeometry &geometry,
    PendingFrameEffects &pending_effects)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto frame_slot = setup.frame_slot;
    const auto &submitted_completion = pending_effects.completion;
    auto &hlod_graph = geometry.hlod_graph;
    auto &cluster_graph = geometry.cluster_graph;
    owned_view.render_submission_time = timings.recording_start;
    if (pending_effects.hdr_post)
    {
        pending_effects.hdr_post = false;
        if (auto completed = owned_view.hdr_post.CompleteSubmission(renderer.graph,
                submitted_completion, true); !completed) return completed;
    }
    if (pending_effects.probe)
    {
        pending_effects.probe = false;
        if (auto completed = renderer.lighting_probe.CompleteSubmission(renderer.graph,
                submitted_completion, true); !completed) return completed;
    }
    if (pending_effects.transparency)
    {
        pending_effects.transparency = false;
        if (auto completed = owned_view.translucency.CompleteSubmission(renderer.graph,
                submitted_completion, true); !completed) return completed;
    }
    if (pending_effects.diffusion)
    {
        pending_effects.diffusion = false;
        if (auto completed = owned_view.subsurface.CompleteSubmission(renderer.graph,
                submitted_completion, true); !completed) return completed;
    }
    if (pending_effects.reflections)
    {
        pending_effects.reflections = false;
        if (auto completed = owned_view.screen_reflections.CompleteSubmission(renderer.graph,
                submitted_completion, true); !completed) return completed;
    }
    if (pending_effects.ambient)
    {
        pending_effects.ambient = false;
        if (auto completed = owned_view.ambient_occlusion.CompleteSubmission(renderer.graph,
                submitted_completion, true); !completed) return completed;
    }
    if (pending_effects.reconstruction)
    {
        pending_effects.reconstruction = false;
        if (auto completed = owned_view.reconstruction_guides.CompleteSubmission(renderer.graph,
                submitted_completion, true); !completed) return completed;
    }
    if (auto committed = renderer.CommitClusterFrameGraph(owned_view, frame_slot, cluster_graph,
            submitted_completion); !committed) return committed;
    if (auto committed = renderer.CommitHlodFrameGraph(frame_slot, hlod_graph, submitted_completion); !committed) return committed;
    return Result::Success();
}

Result CommitFrameStreaming(const FrameSetup &setup, const FrameTimings &timings, const FrameScene &scene,
    const FrameUploads &uploads, const FrameDescriptors &descriptors, const FrameResources &resources,
    const PendingFrameEffects &pending_effects, const FrameSubmission &submission)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto frame_slot = setup.frame_slot;
    const bool use_visibility = setup.use_visibility;
    const auto &snapshot = setup.input.snapshots.current;
    auto &transient_pool = owned_view.targets.transient_pools[frame_slot];
    const auto &static_scene = scene.static_scene;
    auto &dynamic_lod_state = owned_view.dynamic_lod_states;
    auto *static_lod_state = resources.static_lod_state;
    const auto &submitted_completion = pending_effects.completion;
#if defined(HS_DEVELOPMENT_TOOLS)
    frame.cpu_recording_ms = std::chrono::duration<float, std::milli>(
        std::chrono::steady_clock::now() - timings.recording_start).count();
    frame.cpu_recording_ms_valid = std::isfinite(frame.cpu_recording_ms) && frame.cpu_recording_ms > 0;
#else
    frame.cpu_recording_ms = 0;
    frame.cpu_recording_ms_valid = false;
#endif
    if (use_visibility) owned_view.visibility_targets_initialized = true;
    renderer.back_buffer_completion[setup.output_index] = renderer.graph.ResourceCompletion(resources.back_buffer);
    if (resources.initialize_dynamic_lod) renderer.CommitLodStateBuffer(dynamic_lod_state);
    if (resources.initialize_static_lod) renderer.CommitLodStateBuffer(*static_lod_state);
    if (uploads.environment_geometry)
    for (const auto &upload : resources.geometry_uploads)
    {
        auto &stream = *upload.stream;
        stream.upload_completion = renderer.graph.ResourceCompletion(upload.buffer);
        if (!renderer.streaming.SubmitUpload(
                stream.request,
                renderer.resource_generation_id,
                stream.upload_completion))
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                                   "Streamed environment geometry upload completion was rejected.");
        if (!renderer.residency.Retire(
                stream.upload_residency,
                stream.upload_completion))
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                                   "Streamed environment geometry staging retirement was rejected.");
        stream.upload_pending = false;
        stream.upload_submitted = true;
    }
    renderer.MarkEnvironmentStreamingUse(frame_slot, submitted_completion);
    transient_pool.SetClaimCompletion(submitted_completion);
    frame.timestamps_recorded = submission.CollectsGpuTiming();
    renderer.render_session_id = snapshot.header.session_id;
    owned_view.last_presented_index = setup.output_index;
    owned_view.transient_textures_start_common = false;
    owned_view.material_sidecars_initialized = true;
    owned_view.view_targets_initialized = true;
    owned_view.exposure_initialized = true;
    owned_view.exposure_sample_time = setup.input.display_sample.time;
    if (descriptors.initialize_temporal_targets) owned_view.temporal_targets_initialized = true;
    if (static_scene && renderer.static_gpu_scene)
    {
        renderer.static_gpu_scene->last_completion =
            renderer.graph.ResourceCompletion(resources.static_instances);
        renderer.static_gpu_scene->last_completion.Merge(
            renderer.static_gpu_scene->lod_states.states.graph_completion);
        if (resources.static_refs)
        {
            auto &refs = *renderer.static_gpu_scene->refs;
            refs.storage.graph_access = renderer.graph.FinalAccess(resources.static_refs);
            refs.storage.graph_queue = renderer.graph.FinalQueue(resources.static_refs);
            refs.storage.graph_completion = renderer.graph.ResourceCompletion(resources.static_refs);
            refs.last_completion.Merge(refs.storage.graph_completion);
            renderer.static_gpu_scene->last_completion.Merge(refs.last_completion);
            if (uploads.static_refs)
            {
                refs.submitted = true;
                refs.upload_completion = refs.storage.graph_completion;
            }
        }
        if (uploads.static_scene)
        {
            renderer.static_gpu_scene->submitted = true;
            renderer.static_gpu_scene->upload_completion =
                renderer.graph.ResourceCompletion(resources.static_instances);
        }
    }
    return Result::Success();
}

void CommitFrameHistory(const FrameSetup &setup, const FrameHistory &history, const FrameCamera &camera,
    const FrameConstants &constants, const FrameScene &scene, const FrameInstances &instances,
    const FrameDescriptors &descriptors, const FrameShadows &shadows, const FrameTranslucency &translucency,
    const FramePost &post, const FrameResources &resources)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto &view_input = setup.view_input;
    const auto frame_slot = setup.frame_slot;
    const auto &snapshot = setup.input.snapshots.current;
    const auto &static_scene = scene.static_scene;
    auto &hero_outputs = translucency.outputs;
    owned_view.previous_submission_valid = true;
    owned_view.previous_skin_deformation = instances.staged_skin;
    std::copy_n(constants.grass_benders, 32, owned_view.previous_grass_benders.begin());
    owned_view.previous_grass_state = {constants.camera_time.w,
        static_cast<float>(constants.grass_bender_count.x), 1.0f, 0.0f};
    owned_view.previous_instances = renderer.canonical_instance_current;
    owned_view.skin_history.Commit();
    if (history.view_scene_changed)
    {
        ++owned_view.history_generation;
    }
    owned_view.scene_lease = static_scene;
    owned_view.view_session_id = snapshot.header.session_id;
    if (!post.reconstruction) owned_view.temporal_read_index = descriptors.temporal_write_index;
    owned_view.temporal_history_valid = post.temporal_enabled;
    owned_view.hzb_read_index = resources.hzb_write_index;
    owned_view.hzb_history_valid = true;
    owned_view.previous_view_projection = constants.view_projection;
    owned_view.previous_unjittered_view_projection = constants.current_unjittered_view_projection;
    owned_view.previous_projection_depth = {camera.lod_projection._33, camera.lod_projection._34,
        camera.lod_projection._43, camera.lod_projection._44};
    owned_view.previous_jitter_uv = {constants.surface_jitter_uv.x, constants.surface_jitter_uv.y};
    owned_view.previous_geometry_page_versions.fill(0);
    for (const auto &record : frame.geometry_draw_records_cpu)
        if (record.instance_count != 0 && record.page_slot < kGeometryPageCapacity)
            owned_view.previous_geometry_page_versions[record.page_slot] = record.geometry_generation;
    if (renderer.cluster_runtime)
        for (const auto &page : renderer.cluster_runtime->frames[frame_slot].snapshot)
            if (page.resident && page.physical_page_slot < kGeometryPageCapacity)
                owned_view.previous_geometry_page_versions[page.physical_page_slot] = page.page_version;
    owned_view.temporal_previous_eye = {camera.position.x,
                                    camera.position.y,
                                    camera.position.z};
    owned_view.temporal_previous_fov = view_input.camera.vertical_fov_degrees;
    if (view_input.camera_cut)
    {
        ++owned_view.history_generation;
        if (renderer.cluster_runtime && frame_slot < kClusterRuntimeFrames)
            renderer.cluster_runtime->frames[frame_slot].history_generation = owned_view.history_generation;
    }
    owned_view.last_history_frame_slot = frame_slot;
    ++owned_view.frame_number;
#if defined(HS_DEVELOPMENT_TOOLS)
    owned_view.translucency_capture_active = static_cast<bool>(hero_outputs.depth.resource);
    owned_view.shadow_atlas_active = shadows.csm_required;
#endif
}

Result PresentFrame(const FrameSetup &setup, FrameSubmission &submission,
    [[maybe_unused]] const RendererFrameCapture *capture, RendererFrameResult &frame_result)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto &view_input = setup.view_input;
    static_cast<RenderViewSample &>(frame_result.rendered_view) = view_input;
    frame_result.rendered_view.output_extent = owned_view.state.output_extent;
    frame_result.rendered_view.render_capacity = owned_view.state.render_capacity;
    frame_result.rendered_view.render_active = owned_view.state.render_active;
#if defined(HS_DEVELOPMENT_TOOLS)
    submission.present_begin_qpc = renderer.config.capture_timing_stream ? RendererDiagnosticsCounter() : 0;
    auto *present_observation = capture && renderer.config.capture_timing_stream ? &submission.present_count : nullptr;
#else
    constexpr RendererStreamlinePresentCount *present_observation = nullptr;
#endif
    bool native_presented{};
    const auto presented = renderer.sdk_presentation.Present(renderer.swap_chain.Get(), owned_view.sdk_frame_identity,
        renderer.config.vsync ? 1 : 0,
        (!renderer.config.vsync && (renderer.swap_chain_flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING))
            ? DXGI_PRESENT_ALLOW_TEARING : 0, native_presented, present_observation);
    renderer.native_input_phase = NativeInputPhase::Idle;
    renderer.frame_latency.Presented();
    if (native_presented)
        frame_result.presented_ui_packet_generation = setup.input.ui_packet_generation;
    if (!presented)
    {
        const auto device_reason = renderer.device->GetDeviceRemovedReason();
        if (FAILED(device_reason)) return renderer.CheckDevice(device_reason, "SDK Present");
        return presented;
    }
    frame.auto_fg_cadence_pending = renderer.auto_fg_cadence_tracking;
    if (frame.auto_fg_cadence_pending)
    {
        LARGE_INTEGER frequency{};
        frame.auto_fg_cadence_submit_qpc = submission.submit_qpc;
        frame.auto_fg_cadence_sequence = ++renderer.auto_fg_cadence_sequence;
        frame.auto_fg_cadence_qpc_frequency = QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0
            ? static_cast<std::uint64_t>(frequency.QuadPart) : 0;
        frame.auto_fg_cadence_validation = renderer.config.validation;
        frame.auto_fg_cadence_gpu_validation = renderer.config.gpu_validation;
    }
    return Result::Success();
}

void DescribeFrameResult(const FrameSetup &setup, const FrameUi &ui, RendererFrameResult &frame_result)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto &view_input = setup.view_input;
    const auto &snapshot = setup.input.snapshots.current;
    frame_result.frame = owned_view.frame_number;
    frame_result.rendered_tick = snapshot.header.tick;
#if defined(HS_DEVELOPMENT_TOOLS)
    frame_result.capture_mouse = renderer.config.devtools_visible && ImGui::GetIO().WantCaptureMouse;
    frame_result.capture_keyboard = renderer.config.devtools_visible && ImGui::GetIO().WantCaptureKeyboard;
#endif
    frame_result.debug_command = ui.command.command;
    frame_result.debug_value = ui.command.value;
    frame_result.debug_secondary = ui.command.secondary;
#if defined(HS_DEVELOPMENT_TOOLS)
    frame_result.preview = ui.preview;
#endif
    frame_result.identity = {snapshot.header.tick, renderer.active_render_package_id,
        view_input.id, owned_view.sdk_frame_identity.presentation_id, 0, false};
    if (renderer.streamline_session)
        if (const auto token = renderer.streamline_session->NativeFrameToken(owned_view.sdk_frame_identity))
        {
            frame_result.identity.provider_token = *token;
            frame_result.identity.provider_token_known = true;
        }
}
}
