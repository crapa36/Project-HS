#include "renderer_frame_stages.hpp"

#include <algorithm>
#include <array>
#include <ranges>
#include <string>

namespace hs
{
namespace
{
constexpr std::uint32_t kTextureStreamingFirstPass = 0x10000u;
}

Result PumpFrameStreaming(const FrameSetup &setup, FrameStreaming &streaming)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto frame_slot = setup.frame_slot;
    streaming.completed = renderer.graph_queue_executor.Completed();
    renderer.UpdateResidencyBudget();
    if (auto result = renderer.asset_io.CollectCancelled(renderer.streaming, renderer.residency); !result) return result;
    if (auto result = renderer.texture_feedback.Consume(frame_slot, streaming.completed,
            renderer.active_render_package_id, renderer.texture_streaming); !result) return result;
    if (auto result = renderer.PumpEnvironmentGeometryStreaming(); !result)
    {
        return result;
    }
    if (auto result = renderer.PumpHlodDemand(); !result) return result;
    if (auto result = renderer.PumpClusterStreaming(frame_slot); !result) return result;
    if (auto result = renderer.CaptureClusterFrame(frame_slot); !result) return result;
    if (auto result = renderer.BeginGeometryDrawRecords(frame_slot); !result)
        return result;
    renderer.WriteGeometryPageDescriptors(frame_slot);
    frame.timestamps_recorded = false;
#if defined(HS_DEVELOPMENT_TOOLS)
    renderer.last_frame_graph_stats = {};
#endif
#if defined(HS_DEVELOPMENT_TOOLS)
    frame.texture_upload_timing.recorded = false;
#endif
    if (!renderer.static_scene_fence_unreliable)
    {
        const auto completed = renderer.graph_queue_executor.Completed();
        std::erase_if(renderer.retired_static_gpu_scenes, [&](const auto &scene) {
            if (!scene->last_completion.IsSatisfiedBy(completed) ||
                (scene->refs && !scene->refs->last_completion.IsSatisfiedBy(completed)))
                return false;
            return std::ranges::all_of(scene->retired_refs, [&](const auto &refs) {
                return refs->last_completion.IsSatisfiedBy(completed);
            });
        });
        if (renderer.static_gpu_scene && renderer.static_gpu_scene->submitted &&
            renderer.static_gpu_scene->upload.resource &&
            renderer.static_gpu_scene->upload_completion.IsSatisfiedBy(completed))
            renderer.static_gpu_scene->upload.Reset();
        if (renderer.static_gpu_scene)
        {
            std::erase_if(renderer.static_gpu_scene->retired_refs, [&](const auto &refs) {
                return refs->last_completion.IsSatisfiedBy(completed);
            });
            auto &refs = renderer.static_gpu_scene->refs;
            if (refs && refs->submitted && refs->upload.resource &&
                refs->upload_completion.IsSatisfiedBy(completed)) refs->upload.Reset();
        }
    }
    auto &transient_pool = owned_view.targets.transient_pools[frame_slot];
    transient_pool.ResetCompletedClaims(renderer.graph_queue_executor.Completed());
    return Result::Success();
}

Result DemandFrameStreaming(const FrameSetup &setup, FrameTimings &timings, const FrameLights &lights,
    const FrameCamera &camera, const FrameConstants &constants, FrameScene &scene, const FrameInstances &instances,
    StreamingDemandViews &demand_views, const FrameShadows &shadows)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto frame_slot = setup.frame_slot;
    auto &prepared_scene = renderer.prepared_scene_package;
    const auto &render_instances = prepared_scene.ordered_instances;
    const auto &static_scene = scene.static_scene;
    auto &static_draws = *scene.static_draws;
    const auto &primary_sun = lights.primary_sun;
    const auto &grass_contact = instances.grass_contact;
    if (auto built = BuildStreamingDemandViews(constants, camera.view * camera.projection, camera.lod_view,
            shadows.csm_required ? kGpuVisibilityViewCount : 1u, demand_views); !built) return built;
#if defined(HS_DEVELOPMENT_TOOLS)
    frame.visibility_active_views = demand_views.count;
#endif
    {
        auto *hlod_view = renderer.ActiveHlodView();
        WriteClusterDemandViews(demand_views, constants, renderer.material_parameter_bases,
            renderer.mesh_shader_enabled, scene.cluster_inputs,
            hlod_view && hlod_view->frames[frame_slot].enabled
                ? std::span<GpuHlodView>(hlod_view->frames[frame_slot].views) : std::span<GpuHlodView>{});
    }
    if (auto prepared = renderer.PrepareClusterFrame(owned_view, frame_slot, constants, scene.cluster_inputs); !prepared) return prepared;
    timings.cpu.scene_cluster_prepare_us = timings.clock.Lap(timings.scene_lap);
    const StaticStreamingSource static_source{
        .instances = static_scene ? static_scene->instances : std::span<const RenderInstance>{},
        .cells = static_draws.geometry_demand_cells, .environment_ranges = static_draws.ranges,
        .foliage_density = static_draws.foliage_density, .ground_present = static_draws.ground_range.second != 0};
    if (auto updated = UpdatePreferredTextures(renderer.preferred_textures, static_scene, static_source, render_instances,
            renderer.material_texture_stream_ids, renderer.texture_streaming); !updated) return updated;
    const auto geometry_demand = AccumulateEnvironmentGeometryDemand({
        .views = demand_views, .constants = constants, .camera_view = camera.lod_view, .instances = render_instances,
        .static_source = static_source, .cluster_active = scene.cluster_active,
        .variant_radii = renderer.environment_variant_radii, .meshes = renderer.environment_meshes,
        .wind_radius = grass_contact.visibility_radius, .virtual_shadow_pages = primary_sun && !shadows.csm_required});
    for (std::uint32_t ordinal = 0; ordinal < geometry_demand.error.size(); ++ordinal)
        if (geometry_demand.error[ordinal] > constants.lod_options.x || geometry_demand.shadow_page[ordinal])
            if (auto requested = renderer.DemandEnvironmentGeometry(ordinal,
                    HsEncodeStreamingPriority(HS_STREAMING_PRIORITY_REFINEMENT,
                        geometry_demand.error[ordinal] / constants.lod_options.x));
                !requested) return requested;
    timings.cpu.scene_geometry_demand_us = timings.clock.Lap(timings.scene_lap);
    DemandMaterialTextures({
        .views = demand_views, .geometry = geometry_demand, .constants = constants, .instances = render_instances,
        .static_source = static_source, .variant_radii = renderer.environment_variant_radii,
        .material_texture_ids = renderer.material_texture_stream_ids,
        .shadow_opacity_textures = renderer.shadow_opacity_textures,
        .shadow_opacity_materials = shadows.opacity_materials, .eye = camera.position,
        .render_width = owned_view.render_width, .render_height = owned_view.render_height,
        .package = renderer.active_render_package_id, .wind_radius = grass_contact.visibility_radius,
        .grid_floor_probe = renderer.config.grid_floor_probe,
        .environment_textures_ready = renderer.environment_textures[0].resource != nullptr,
        .terrain_preferred = renderer.preferred_textures.materials[kTerrainMaterialOrdinal]},
        renderer.texture_streaming);
    renderer.DemandTerrainPages(setup.views, renderer.active_render_package_id);
    return Result::Success();
}

Result UploadStreamedTextures(const FrameSetup &setup, FrameStreaming &streaming)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto frame_slot = setup.frame_slot;
    auto &transient_pool = owned_view.targets.transient_pools[frame_slot];
    if (auto result = renderer.texture_streaming.Pump(renderer.active_render_package_id, streaming.completed,
            renderer.asset_io, renderer.streaming, renderer.residency); !result) return result;
    if (renderer.texture_streaming.HasPendingUploads())
    {
        auto &upload_graph = renderer.texture_upload_graph;
        upload_graph.Reset();
        if (auto added = renderer.texture_streaming.AddUploadPass(upload_graph,
                renderer.graph_queue_executor.NativeQueue(QueueHint::Copy), kTextureStreamingFirstPass); !added)
            return added;
        GraphExecutionStats *upload_prepare_capture{};
#if defined(HS_DEVELOPMENT_TOOLS)
        if (renderer.config.capture_timing_stream) upload_prepare_capture = &streaming.upload_prepare_stats;
#endif
        if (auto prepared = upload_graph.Prepare(transient_pool, upload_prepare_capture); !prepared)
            return prepared;
        GraphExecutionOptions upload_options;
        upload_options.task_system = renderer.config.task_system;
#if defined(HS_DEVELOPMENT_TOOLS)
        if (setup.full_timing_capture)
        {
            CalibrateQueueClocks(renderer.graph_queue_executor, setup.full_timing_capture, frame.timing_clock_before);
            auto &timing = frame.texture_upload_timing;
            const auto frequency = renderer.graph_queue_executor.TimestampFrequency(QueueHint::Copy);
            timing.count = upload_graph.PassCount();
            for (std::uint32_t index = 0; index < timing.count; ++index)
            {
                timing.passes[index] = {upload_graph.CompiledPassId(index), std::string(upload_graph.CompiledPassName(index)),
                    RenderQueue::Copy, 0, renderer.copy_queue_timestamp_queries_supported && frequency != 0};
                timing.passes[index].timestamp_frequency = frequency;
            }
            if (renderer.copy_queue_timestamp_queries_supported)
            {
                if (auto prepared = renderer.PrepareTextureUploadTimestamps(frame); !prepared) return prepared;
                const auto copy = static_cast<std::size_t>(QueueHint::Copy);
                upload_options.timestamp_query_heaps[copy] = timing.heap.Get();
                upload_options.timestamp_readbacks[copy] = timing.readback.resource.Get();
            }
            upload_options.cpu_pass_timings = timing.passes.data();
            upload_options.cpu_pass_timing_count = timing.count;
        }
#endif
        if (auto marked = renderer.sdk_presentation.Marker(owned_view.sdk_frame_identity,
                SdkLatencyMarker::RenderSubmitStart); !marked) return marked;
        streaming.submit_started = true;
        const auto uploaded = renderer.graph_queue_executor.Execute(upload_graph, kFrameCount + frame_slot,
            renderer.enhanced ? BarrierMode::Enhanced : BarrierMode::Legacy,
            streaming.upload_completion, &upload_options);
        frame.completion.Merge(streaming.upload_completion);
#if defined(HS_DEVELOPMENT_TOOLS)
        streaming.upload_stats = renderer.graph_queue_executor.LastExecutionStats();
        renderer.last_frame_graph_stats = streaming.upload_stats;
#endif
        if (!uploaded)
        {
            if (streaming.upload_completion.direct || streaming.upload_completion.compute ||
                streaming.upload_completion.copy || renderer.texture_streaming.HasStartedWork())
                renderer.frame_submission_faulted = true;
            return uploaded;
        }
        renderer.texture_streaming.MarkSubmitted(streaming.upload_completion, renderer.streaming);
#if defined(HS_DEVELOPMENT_TOOLS)
        frame.texture_upload_timing.recorded = setup.full_timing_capture;
#endif
    }
    return Result::Success();
}

Result PrepareTextureFeedback(const FrameSetup &setup, FrameTimings &timings, const FrameStreaming &streaming)
{
    auto &renderer = setup.renderer;
    const auto frame_slot = setup.frame_slot;
    renderer.PublishEnvironmentMaterialTextures(frame_slot);
    if (auto result = renderer.PublishTerrainStreaming(frame_slot); !result) return result;
    const auto terrain_feedback_planes = renderer.terrain_static_pages_current
        ? std::span<const TextureStreamId>(renderer.terrain_plane_stream_ids)
        : std::span<const TextureStreamId>{};
    if (auto result = renderer.texture_feedback.PrepareFrame(frame_slot, streaming.completed,
            renderer.material_texture_stream_ids, terrain_feedback_planes,
            renderer.texture_streaming, renderer.residency, renderer.config.anisotropic_filtering); !result) return result;
    auto feedback_cpu = renderer.srv_cpu_heap->GetCPUDescriptorHandleForHeapStart();
    feedback_cpu.ptr += (static_cast<SIZE_T>(frame_slot) * kTextureDescriptorCount +
        kTextureFeedbackDescriptorOffset) * renderer.srv_stride;
    auto feedback_gpu = renderer.srv_gpu_heap->GetGPUDescriptorHandleForHeapStart();
    feedback_gpu.ptr += (static_cast<UINT64>(frame_slot) * kTextureDescriptorCount +
        kTextureFeedbackDescriptorOffset) * renderer.srv_stride;
    auto terrain_feedback_cpu = renderer.srv_cpu_heap->GetCPUDescriptorHandleForHeapStart();
    terrain_feedback_cpu.ptr += (static_cast<SIZE_T>(frame_slot) * kTextureDescriptorCount +
        kTerrainPageDescriptorOffset + HS_TERRAIN_REQUEST_DESCRIPTOR) * renderer.srv_stride;
    if (auto result = renderer.texture_feedback.WriteDescriptors(frame_slot, renderer.srv_gpu_heap.Get(),
            feedback_cpu, feedback_gpu, terrain_feedback_cpu, renderer.srv_stride); !result) return result;
    timings.cpu.scene_texture_prepare_us = timings.clock.Lap(timings.scene_lap);
    return Result::Success();
}
}
