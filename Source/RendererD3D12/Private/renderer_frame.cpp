#include "renderer_frame_stages.hpp"

#include "renderer_quality.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace hs
{
namespace
{
Result FrameViewFailure(std::string_view message)
{
    return Result::Failure(ErrorCode::InvalidArgument, "hs_render_view", std::string(message));
}

Result WaitForFrameSlot(const FrameSetup &setup, FrameTimings &timings, FrameSubmission &submission)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto frame_slot = setup.frame_slot;
#if defined(HS_DEVELOPMENT_TOOLS)
    if (renderer.config.capture_timing_stream)
        timings.cpu.frame_slot_wait_begin_qpc = RendererDiagnosticsCounter();
#endif
    if (auto result = renderer.WaitForFrame(frame); !result)
    {
        return result;
    }
    if (frame.auto_fg_cadence_pending)
    {
        const auto sequence = frame.auto_fg_cadence_sequence;
        renderer.auto_fg_cadence_samples[sequence % renderer.auto_fg_cadence_samples.size()] = {
            sequence, frame.submitted_frame_id, frame.auto_fg_cadence_submit_qpc,
            frame.auto_fg_cadence_qpc_frequency, frame.auto_fg_cadence_validation,
            frame.auto_fg_cadence_gpu_validation};
        renderer.auto_fg_cadence_completed_sequence =
            std::max(renderer.auto_fg_cadence_completed_sequence, sequence);
        frame.auto_fg_cadence_pending = false;
    }
    renderer.WriteOptionTargetDescriptors(owned_view, frame_slot);
#if defined(HS_DEVELOPMENT_TOOLS)
    if (renderer.config.capture_timing_stream)
        timings.cpu.frame_slot_wait_end_qpc = RendererDiagnosticsCounter();
#endif
    if (renderer.sdk_presentation.LatencyOwner() != SdkLatencyOwner::None && renderer.native_input_phase != NativeInputPhase::SimulationCompleted)
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Native latency rendering requires acknowledged input sampling and simulation for this frame token.");
    if (renderer.sdk_presentation.IsEnabled())
    {
        std::array<ID3D12CommandQueue *, 3> queues{};
        std::size_t queue_count = 0;
        for (const auto hint : {QueueHint::Direct, QueueHint::Compute, QueueHint::Copy})
            if (auto *native = renderer.graph_queue_executor.NativeQueue(hint)) queues[queue_count++] = native;
        if (auto reusable = renderer.sdk_presentation.WaitUntilInputsReusable(
                std::span<ID3D12CommandQueue *const>(queues.data(), queue_count), submission.presentation_inputs_reusable); !reusable)
            return reusable;
    }
    timings.cpu.wait_us = timings.clock.Stage();
    return Result::Success();
}

Result UpdateDynamicResolution(const FrameSetup &setup, FrameTimings &timings)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto &view_input = setup.view_input;
    timings.recording_start = std::chrono::steady_clock::now();
    if (auto completed = renderer.ReadFrameGpuTimings(frame); completed.valid)
    {
#if defined(HS_DEVELOPMENT_TOOLS)
        if (renderer.config.capture_timing_stream)
            renderer.diagnostics.RecordCompleted(completed);
#endif
        if (completed.completed_frame_id > owned_view.completed_gpu_timings.completed_frame_id)
            owned_view.completed_gpu_timings = completed;
    }
#if defined(HS_DEVELOPMENT_TOOLS)
    frame.constants_submission_id = 0;
#endif
    owned_view.state.view_id = view_input.id.value;
    owned_view.state.metric_generation = renderer.view_configuration_revision;
    if (!owned_view.state.quality_generation ||
        owned_view.timing_last_active != owned_view.state.render_active)
    {
        ++owned_view.state.quality_generation;
        owned_view.timing_last_active = owned_view.state.render_active;
    }
    if (!owned_view.state.provider_generation ||
        owned_view.timing_last_provider != owned_view.reconstruction_provider.get())
    {
        ++owned_view.state.provider_generation;
        owned_view.timing_last_provider = owned_view.reconstruction_provider.get();
    }
    if (const auto &timing = owned_view.completed_gpu_timings;
        timing.completed_frame_id > owned_view.dynamic_resolution_sample_id)
    {
        owned_view.dynamic_resolution_sample_id = timing.completed_frame_id;
        const DynamicResolutionConfig resolution_config{
            renderer.config.dynamic_resolution,
            static_cast<double>(renderer.config.target_render_fps),
            renderer.config.dynamic_min_percent, renderer.config.dynamic_max_percent};
        const bool current_timing = timing.view_id == view_input.id.value &&
            timing.metric_generation == renderer.view_configuration_revision &&
            timing.resize_epoch == owned_view.state.resize_epoch &&
            timing.render_active == owned_view.state.render_active;
        DynamicResolutionSample sample;
        if (timing.metric_kind == GpuFrameTimingKind::SourceOutputReady)
        {
            sample.completed = current_timing && timing.fence_completed;
            sample.generated = timing.generated_frame;
            sample.metric_kind = DynamicResolutionMetricKind::SourceOutputReady;
            sample.view_id = timing.view_id;
            sample.source_frame_id = timing.source_frame_id;
            sample.metric_generation = timing.metric_generation;
            sample.quality_generation = timing.quality_generation;
            sample.provider_generation = timing.provider_generation;
            sample.render_active = timing.render_active;
            sample.calibration_valid = timing.calibration_valid;
            sample.calibration_drift = timing.calibration_drift;
            sample.cadence_valid = timing.cadence_valid;
            sample.span_valid = timing.span_valid;
            sample.gpu_backlog_proven = timing.gpu_backlog_proven;
            sample.cadence_gap = timing.cadence_gap;
            sample.closure_span_gap = timing.closure_span_gap;
            sample.source_ready_cadence_ms = timing.source_ready_cadence_ms;
            sample.output_dependency_span_ms = timing.output_dependency_span_ms;
        }
        else
            sample = {current_timing && timing.critical_path_valid, timing.generated_frame,
                timing.gpu_limited, timing.critical_path_ms,
                timing.metric_kind == GpuFrameTimingKind::OutputDependencyInterval
                    ? DynamicResolutionMetricKind::OutputDependencyInterval
                    : DynamicResolutionMetricKind::Unavailable};
        auto selected = owned_view.dynamic_resolution_controller.Select(
            owned_view.state, resolution_config, sample);
        if (owned_view.reconstruction_provider && owned_view.reconstruction_provider->Initialized())
        {
            const auto &plan = owned_view.reconstruction_plan;
            selected.active_extent.width = std::clamp(selected.active_extent.width,
                plan.input_minimum.width, plan.input_maximum.width);
            selected.active_extent.height = std::clamp(selected.active_extent.height,
                plan.input_minimum.height, plan.input_maximum.height);
            selected.changed = selected.active_extent != owned_view.state.render_active;
        }
        if (selected.changed)
        {
            owned_view.state.render_active = selected.active_extent;
            ++owned_view.state.quality_generation;
            owned_view.timing_last_active = selected.active_extent;
            owned_view.render_width = selected.active_extent.width;
            owned_view.render_height = selected.active_extent.height;
            owned_view.targets.hzb_layout = MakeHzbLayout(owned_view.render_width, owned_view.render_height);
            owned_view.hzb_history_valid = false;
        }
    }
    return Result::Success();
}
}

Result D3D12Renderer::Render(const RenderPackage &input, RendererFrameResult &result)
{
    return RenderFrame(input, result, nullptr);
}

#if defined(HS_DEVELOPMENT_TOOLS)
Result D3D12Renderer::Render(const RenderPackage &input, RendererFrameResult &result, RendererFrameCapture &capture)
{
    return RenderFrame(input, result, &capture);
}
#endif

Result D3D12Renderer::RenderFrame(const RenderPackage &source_input, RendererFrameResult &frame_result,
    RendererFrameCapture *capture)
{
    frame_result.render_history_committed = false;
    frame_result.presented_ui_packet_generation = 0;
#if defined(HS_DEVELOPMENT_TOOLS)
    const bool capture_cpu = impl_->config.capture_timing_stream;
    const auto wrapper_start = capture_cpu ? std::chrono::steady_clock::now()
                                          : std::chrono::steady_clock::time_point{};
#endif
    if (!impl_->initialized || impl_->frame_submission_faulted)
        return Result::Failure(ErrorCode::InvalidState, "hs_render_view", "Renderer is not available for frame submission.");
    auto main_view = MainViewInput(source_input.camera);
    main_view.camera_cut = source_input.camera_cut;
    const std::span<const RenderViewSample> views(&main_view.Sample(), 1);
    if (impl_->sdk_presentation.LatencyOwner() != SdkLatencyOwner::None &&
        impl_->native_input_phase != NativeInputPhase::SimulationCompleted)
        return FrameViewFailure("Native latency rendering requires acknowledged input sampling and simulation.");
    if (impl_->streamline_session && impl_->streamline_session->Initialized() && impl_->render_package_id >= UINT32_MAX)
        return FrameViewFailure("Native rendered-package identity is exhausted; reinitialize the renderer.");
    auto input = source_input;
    const auto package_time = input.display_sample.time;
    const auto alpha = input.display_sample.interpolation;
    if (!(alpha >= 0.0f && alpha <= 1.0f) || (alpha < 1.0f && !input.snapshots.has_previous))
        return FrameViewFailure("Display interpolation requires a finite fraction and a previous snapshot.");
    const bool interpolating = alpha < 1.0f;
    if (interpolating)
    {
        const auto &previous = input.snapshots.previous.header;
        const auto &current = input.snapshots.current.header;
        if (previous.session_id != current.session_id ||
            previous.clock.epoch != current.clock.epoch || previous.tick >= current.tick ||
            current.tick - previous.tick != 1 || previous.simulation_time >= current.simulation_time)
            return FrameViewFailure("Display interpolation requires adjacent samples from the same session and clock.");
    }
    auto &sample_header = input.snapshots.current.header;
    const auto current_time = sample_header.simulation_time;
    auto display_time = current_time;
    if (interpolating)
    {
        const auto previous_time = input.snapshots.previous.header.simulation_time;
        display_time = previous_time + std::chrono::nanoseconds(static_cast<std::int64_t>(
            static_cast<double>((current_time - previous_time).count()) * alpha));
    }
    const auto previous_count = interpolating
        ? input.snapshots.previous.instances.size() : 0;
    if (input.snapshots.current.instances.size() > UINT32_MAX ||
        previous_count > UINT32_MAX - input.snapshots.current.instances.size())
        return FrameViewFailure("Display sample exceeds native instance addressing.");
    impl_->render_scene_sample.Prepare(input.snapshots, alpha,
        [&](const RenderInstance &instance, CharacterAnimationClip clip) {
            const auto index = static_cast<std::size_t>(clip);
            if (instance.mesh == RenderMesh::Archer)
                return index < impl_->archer_clips.size() && impl_->archer_clips[index].looping != 0;
            if (instance.mesh >= RenderMesh::MonsterMelee && instance.mesh <= RenderMesh::BossFinal)
            {
                const auto &asset = impl_->monster_assets[static_cast<std::size_t>(instance.mesh) -
                    static_cast<std::size_t>(RenderMesh::MonsterMelee)];
                return index < asset.clip_meta.size() && asset.clip_meta[index].z != 0;
            }
            return false;
        });
    input.snapshots.current = impl_->render_scene_sample.View(input.snapshots.current);
    sample_header.simulation_time = display_time;
    impl_->prepared_archer_palettes.clear();
    if (auto r = impl_->PrepareFramePayload(input); !r) return r;
    const auto main_entry = impl_->owned_views.find(kMainRenderViewId.value);
    if (main_entry == impl_->owned_views.end() || !main_entry->second->ready)
        return FrameViewFailure("Main render view has no initialized GPU owner.");
    auto &owner = *main_entry->second;
    impl_->active_render_package_id = impl_->render_package_id + 1;
    if (auto r = impl_->BeginHlodViewPackage(input, views); !r) return r;
    auto &prepared_scene = impl_->prepared_scene_package;
    prepared_scene.ReleaseBorrowed();
    struct PreparedSceneLease
    {
        Impl::PreparedScenePackage &scene;
        ~PreparedSceneLease() { scene.ReleaseBorrowed(); }
    } prepared_scene_lease{prepared_scene};
    if (main_view.camera_cut) owner.ResetHistory(Impl::OwnedView::HistoryReset::CameraCut);
#if defined(HS_DEVELOPMENT_TOOLS)
    const auto view_start = capture_cpu ? std::chrono::steady_clock::now()
                                        : std::chrono::steady_clock::time_point{};
#endif
    const auto elapsed_delta = owner.exposure_sample_time.time_since_epoch().count() == 0 ? 1.0f / 60.0f
        : std::chrono::duration<float>(package_time - owner.exposure_sample_time).count();
#if defined(HS_DEVELOPMENT_TOOLS)
    const auto delta = input.devtools.delta_seconds.value_or(elapsed_delta);
#else
    const auto delta = elapsed_delta;
#endif
    RendererFrameResult rendered{};
    const auto result = RenderView(input, main_view, delta, rendered, capture);
#if defined(HS_DEVELOPMENT_TOOLS)
    if (capture && capture_cpu)
        capture->cpu_timings.wrapper_us = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(view_start - wrapper_start).count());
#endif
    if (result)
    {
        frame_result = std::move(rendered);
        return result;
    }
    frame_result.render_history_committed = rendered.render_history_committed;
    if (rendered.presented_ui_packet_generation)
    {
        frame_result.presented_ui_packet_generation = rendered.presented_ui_packet_generation;
        frame_result.rendered_view = rendered.rendered_view;
    }
    if (!rendered.render_history_committed)
        owner.ResetHistory(Impl::OwnedView::HistoryReset::FailedSubmission);
    const auto removed = impl_->device->GetDeviceRemovedReason();
    if (FAILED(removed)) return impl_->CheckDevice(removed, "Render view submission");
    return result;
}

Result D3D12Renderer::RenderView(const RenderPackage &input, const RenderViewSample &view_input,
    float delta_seconds, RendererFrameResult &frame_result, RendererFrameCapture *capture)
{
    if (impl_->frame_submission_faulted)
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "A partial frame submission requires renderer reinitialization.");
    if (!impl_->initialized)
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12", "Renderer not initialized.");

    auto &owned_view = *impl_->owned_views.at(view_input.id.value);
    struct GrassHistoryAttempt
    {
        DirectX::XMFLOAT4 &state;
        bool succeeded{};
        ~GrassHistoryAttempt() { if (!succeeded) state.z = 0.0f; }
    } grass_history_attempt{owned_view.previous_grass_state};

    const auto output_index = impl_->swap_chain->GetCurrentBackBufferIndex();
    const auto frame_slot = static_cast<std::uint32_t>(impl_->rendered_submission_count % kFrameCount);
    const FrameSetup setup{
        .renderer = *impl_,
        .input = input,
        .view_input = view_input,
        .views = std::span(&view_input, 1),
        .delta_seconds = delta_seconds,
        .owned_view = owned_view,
        .frame_slot = frame_slot,
        .output_index = output_index,
        .frame = impl_->frames[frame_slot],
        .visibility_frame = impl_->visibility_frames[frame_slot],
        .volumetric_data = impl_->config.volumetric_quality == GraphicsOptionalQuality::Off
            ? nullptr : impl_->volumetric_media.get(),
        .active_features = impl_->ResolveFeatures(impl_->config),
        .use_visibility = impl_->config.surface_frontend == SurfaceFrontend::VisibilityBuffer,
#if defined(HS_DEVELOPMENT_TOOLS)
        .full_timing_capture = impl_->config.capture_timing_stream && impl_->config.capture_gpu_timings,
#endif
    };
    FrameTimings timings{
#if defined(HS_DEVELOPMENT_TOOLS)
        .clock = {.enabled = impl_->config.capture_timing_stream},
#endif
    };
    auto &cpu = timings.cpu;
    auto &clock = timings.clock;

    FrameLights lights;
    if (auto r = PrepareFrameSources(setup, timings, lights); !r) return r;
#if defined(HS_DEVELOPMENT_TOOLS)
    const bool wait_for_streaming = input.devtools.wait_for_streaming;
#else
    constexpr bool wait_for_streaming = false;
#endif
    impl_->asset_io.SetWaitForReads(wait_for_streaming);
    if (wait_for_streaming)
        if (auto waited = impl_->WaitForGpu(); !waited) return waited;
    FrameSubmission submission;
    if (auto r = WaitForFrameSlot(setup, timings, submission); !r) return r;
    if (auto r = UpdateDynamicResolution(setup, timings); !r) return r;
    FrameStreaming streaming;
    if (auto r = PumpFrameStreaming(setup, streaming); !r) return r;
    struct PendingScenePreparation
    {
        PersistentGpuSceneSlots &slots;
        SkinCache &skin;
        ~PendingScenePreparation()
        {
            slots.Abort();
            skin.Abort();
        }
    } pending_scene{impl_->dynamic_scene_slots, owned_view.skin_history};
    cpu.streaming_us = clock.Stage();

    FrameHistory history;
    FrameCamera camera;
    FrameScene scene;
    FrameGeometry geometry;
    FrameUploadLayout frame_upload;
    if (auto r = OrderFrameInstances(setup, history, camera); !r) return r;
    if (auto r = PrepareStaticScene(setup, history, scene); !r) return r;
    if (auto r = PlanSceneRanges(setup, scene, geometry); !r) return r;
    if (auto r = PrepareGeometryRecords(setup, history, scene, geometry); !r) return r;
    if (auto r = PrepareStaticDrawRefs(setup, scene); !r) return r;
    if (setup.use_visibility)
        if (auto r = PrepareVisibilityRaster(setup, scene, geometry); !r) return r;
    if (auto r = PrepareFrameUpload(setup, scene, geometry, frame_upload); !r) return r;
    if (auto r = EnsureVisibilityArguments(setup, geometry); !r) return r;

    FrameUi ui;
    FramePost post;
    FrameConstants constants{};
    FrameInstances instances;
#if defined(HS_DEVELOPMENT_TOOLS)
    ui.preview = input.devtools.preview;
#endif
    if (auto r = PrepareFrameUi(setup, timings, ui); !r) return r;
    if (auto r = PrepareViewConstants(setup, lights, history, camera, constants, frame_upload, post,
        ui); !r) return r;
    if (auto r = PrepareVfxLights(setup, timings, lights, camera); !r) return r;
    if (auto r = PrepareCharacterConstants(setup, timings, history, constants, scene, instances,
        frame_upload); !r) return r;
    if (auto r = PrepareFrameSkins(setup, timings, lights, history, constants, instances); !r) return r;
    if (auto r = ReconcileFrameInstances(setup, timings, history, scene, instances, frame_upload); !r) return r;
    if (auto r = ReserveSkinCache(setup, timings, instances); !r) return r;
    if (auto r = ReserveDynamicScene(setup, timings, constants, instances); !r) return r;

    FrameShadows shadows;
    StreamingDemandViews demand_views;
    FrameUploads uploads;
    FrameDescriptors descriptors;
    if (auto r = PrepareFrameShadows(setup, lights, history, camera, scene, instances, geometry,
        shadows); !r) return r;
    if (shadows.csm_required) PrepareCascadeConstants(setup, lights, camera, constants);
    cpu.scene_shadow_prepare_us = clock.Lap(timings.scene_lap);
    if (auto r = DemandFrameStreaming(setup, timings, lights, camera, constants, scene, instances, demand_views,
        shadows); !r) return r;
    if (auto r = UploadStreamedTextures(setup, streaming); !r) return r;
    if (auto r = PrepareTextureFeedback(setup, timings, streaming); !r) return r;
    if (auto r = PlanDynamicSceneUpload(setup, timings, scene, instances, frame_upload, uploads); !r) return r;
    if (auto r = PrepareFrameDescriptors(setup, history, scene, instances, frame_upload, descriptors,
        post); !r) return r;
    cpu.prepare_render_data_us = clock.Stage();
    timings.graph_lap = clock.Now();
    timings.graph_resource_lap = clock.Now();

    FrameTranslucency translucency;
    FrameLighting lighting;
    if (auto r = PrepareTranslucency(setup, camera, constants, scene, geometry, translucency, post); !r) return r;
    geometry.cluster_record = impl_->PrepareClusterFrameRecordData(frame_slot, setup.use_visibility);
    cpu.graph_resource_pre_shadow_us += clock.Lap(timings.graph_resource_lap);
    submission.output_dependency_interval = impl_->config.dynamic_resolution && !setup.full_timing_capture;
    CollectGeometryPageSlots(setup);
    if (owned_view.local_shadows.AllocatedBytes() != 0)
        if (auto r = PrepareLocalShadows(setup, lights, history, camera, shadows); !r) return r;
    cpu.graph_local_shadow_prepare_us += clock.Lap(timings.graph_resource_lap);
    if (auto r = PrepareFrameLighting(setup, lights, history, camera, constants, scene, geometry,
        lighting); !r) return r;
    if (auto r = impl_->PrepareHlodFrameRecordData(view_input, frame_slot, demand_views.ActiveMask(),
            geometry.hlod_record); !r) return r;
    cpu.graph_resource_scene_hlod_us += clock.Lap(timings.graph_resource_lap);

    if (auto r = CertifyBackBuffer(setup); !r) return r;
    impl_->graph.Reset();
    FrameResources resources{impl_->graph, impl_->device.Get()};
    FrameVersions versions;
    if (auto r = ImportMaterialSampling(setup, resources, versions); !r) return r;
    if (auto r = ImportSceneResources(setup, history, scene, instances, uploads, resources, versions); !r) return r;
    if (auto r = ImportViewTargets(setup, descriptors, post, resources, versions); !r) return r;
    cpu.graph_resource_layout_remainder_us += clock.Lap(timings.graph_resource_lap);
    cpu.graph_resources_us = clock.Lap(timings.graph_lap);

    if (auto r = AddTargetInitializationPasses(setup, descriptors, ui, resources, versions); !r) return r;
    if (auto r = AddSceneUploadPasses(setup, instances, uploads, resources, versions); !r) return r;
    if (auto r = AddSkinCachePass(setup, scene, instances, frame_upload, descriptors, resources,
        versions); !r) return r;
    PendingHlodFrame pending_hlod{*impl_, setup.frame, geometry.hlod_graph};
    if (auto r = AddVisibilityPasses(setup, scene, instances, geometry, frame_upload, demand_views, descriptors,
        resources, versions); !r) return r;
    if (setup.use_visibility)
        if (auto r = AddVisibilityClearPasses(setup, descriptors, versions); !r) return r;
    if (auto r = AddGBufferPasses(setup, timings, history, scene, instances, geometry, frame_upload, descriptors,
        resources, versions); !r) return r;
    if (setup.use_visibility)
        if (auto r = AddMaterialResolvePasses(setup, history, scene, instances, geometry, descriptors, resources,
            versions); !r) return r;
    PendingFrameEffects pending_effects{*impl_, owned_view, setup.frame};
    submission.completed = impl_->graph_queue_executor.Completed();
    WriteSurfaceDescriptors(descriptors.heaps, {
        .base = owned_view.targets.gbuffer_base.resource.Get(),
        .normal = owned_view.targets.gbuffer_normal.resource.Get(),
        .material = owned_view.targets.gbuffer_material.resource.Get(),
    });
    cpu.graph_base_passes_us = clock.Lap(timings.graph_lap);

    if (auto r = AddShadowMapPasses(setup, lights, scene, instances, frame_upload, descriptors, shadows, resources,
        versions, pending_effects); !r) return r;
    if (auto r = AddCascadedShadowPass(setup, timings, scene, instances, geometry, frame_upload, descriptors,
        shadows, resources, versions); !r) return r;
    if (auto r = AddLightSourcePasses(setup, timings, lights, camera, scene, descriptors, shadows, lighting,
        versions, pending_effects, submission); !r) return r;
    if (auto r = AddAdaptiveShadingPasses(setup, timings, history, shadows, lighting, versions, pending_effects,
        submission); !r) return r;
    if (auto r = AddAmbientOcclusionPasses(setup, timings, history, constants, descriptors, lighting, versions,
        pending_effects, submission); !r) return r;
    if (auto r = AddDeferredLightingPasses(setup, camera, constants, descriptors, shadows, lighting, resources,
        versions, pending_effects, submission); !r) return r;
    if (auto r = AddReflectionPasses(setup, history, camera, constants, descriptors, lighting, resources, versions,
        pending_effects, submission); !r) return r;
    if (auto r = AddVolumetricPasses(setup, lights, history, camera, constants, descriptors, shadows, lighting,
        resources, versions, pending_effects, submission); !r) return r;
    if (auto r = AddLayeredTranslucencyPasses(setup, timings, history, constants, scene, instances, geometry,
        frame_upload, descriptors, shadows, lighting, translucency, resources, versions, pending_effects,
        submission); !r) return r;
    if (auto r = AddTransparentPass(setup, timings, history, scene, instances, geometry, frame_upload, descriptors,
        shadows, lighting, translucency, resources, versions); !r) return r;
    if (auto r = AddCompositePass(setup, frame_upload, descriptors, shadows, lighting, translucency, resources,
        versions, pending_effects); !r) return r;
    if (auto r = AddScreenOverlayPass(setup, constants, descriptors, post, resources, versions, pending_effects,
        submission); !r) return r;
    if (auto r = AddReconstructionPasses(setup, history, camera, constants, descriptors, translucency, post,
        versions, pending_effects, submission); !r) return r;
    if (auto r = AddPostPasses(setup, timings, history, camera, constants, descriptors, translucency, post, ui,
        versions, pending_effects, submission); !r) return r;
    if (impl_->sdk_presentation.IsEnabled())
        if (auto r = AddSdkPresentationPasses(setup, translucency, post, ui, versions, pending_effects,
            submission); !r) return r;
    if (auto r = FinalizeFrameGraph(setup, timings, history, instances, uploads, resources, versions,
        pending_effects, submission); !r) return r;
    cpu.graph_build_us = clock.Stage();

    if (auto r = PrepareFrameExecution(setup, timings, constants, streaming, descriptors, lighting, translucency,
        resources, submission); !r) return r;
    cpu.descriptors_us = clock.Stage();
    if (auto r = ExecuteFrameGraph(setup, history, instances, streaming, resources, pending_effects,
        submission); !r) return r;
    CommitFrameInstances(setup, history, scene, instances, resources);
    RecordFrameSubmission(setup, timings, streaming, ui, resources, pending_effects, submission);
    if (auto r = CompleteFrameServices(setup, scene, lighting, versions, pending_effects); !r) return r;
    CommitFrameShadows(setup, lights, shadows);
    if (auto r = CompleteFrameEffects(setup, timings, geometry, pending_effects); !r) return r;
    pending_hlod.completed = true;
    if (auto r = CommitFrameStreaming(setup, timings, scene, uploads, descriptors, resources, pending_effects,
        submission); !r) return r;
    CommitFrameHistory(setup, history, camera, constants, scene, instances, descriptors, shadows, translucency, post,
        resources);
    frame_result.render_history_committed = true;
    grass_history_attempt.succeeded = true;
    cpu.post_submit_us = clock.Stage();

    if (auto r = PresentFrame(setup, submission, capture, frame_result); !r) return r;
    cpu.present_us = clock.Stage();
#if defined(HS_DEVELOPMENT_TOOLS)
    if (impl_->config.capture_timing_stream)
        impl_->diagnostics.RecordRenderedFrame(setup.frame.submitted_frame_id, submission.submit_qpc,
            submission.present_begin_qpc, RendererDiagnosticsCounter(), setup.frame.cpu_qpc_frequency,
            LastQueueStats(), impl_->DiagnosticsMemory(), impl_->config.validation, impl_->config.gpu_validation,
            view_input.id.value);
#endif
    DescribeFrameResult(setup, ui, frame_result);
#if defined(HS_DEVELOPMENT_TOOLS)
    if (auto collected = impl_->CountValidationErrors(); !collected) return collected;
#endif
    cpu.diagnostics_us = clock.Stage();
#if defined(HS_DEVELOPMENT_TOOLS)
    if (capture)
    {
        capture->cpu_timings = cpu;
        capture->streamline_present = submission.present_count;
    }
#endif
    return Result::Success();
}
}
