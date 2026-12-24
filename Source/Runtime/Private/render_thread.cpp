#include "render_thread.hpp"

#include "render_thread_diagnostics.hpp"

#include "display_output.hpp"
#include "native_input_frame.hpp"
#include "precise_sleep.hpp"
#include "prepared_pair_facts.hpp"
#include "renderer_receipts.hpp"
#include "renderer_settings_projection.hpp"
#include "startup_graphics_settings.hpp"
#include "vfx_combat_director.hpp"
#include "vfx_session_state.hpp"
#include "vfx_typed_entity_surface_commands.hpp"
#include "vfx_typed_frame_adapter.hpp"
#include "vfx_typed_screen_commands.hpp"
#include "window.hpp"

#include <hs/core/shipped_content_owner.hpp>
#include <hs/render_data/render_package.hpp>
#include <hs/renderer/renderer.hpp>
#include <hs/runtime/prepared_content.hpp>
#include <hs/runtime/save_store.hpp>
#include <hs/runtime/shipping_content.hpp>

#include <Windows.h>
#include <algorithm>
#include <chrono>
#include <memory>
#include <optional>
#include <span>
#include <thread>
#include <utility>
#include <vector>

namespace hs
{
namespace
{

constexpr auto kMinimizedFrameInterval = std::chrono::milliseconds(100);

using runtime_detail::GraphicsUiPhase;
using runtime_detail::ResolveGraphicsDisplayOutput;
using runtime_detail::SetThreadName;
using runtime_detail::FrameWait;

// The main thread pumps messages until readiness is published, so leaving startup by any path must publish it.
class StartupReadySignal
{
  public:
    explicit StartupReadySignal(RenderPorts &channels) noexcept : channels_(channels) {}
    StartupReadySignal(const StartupReadySignal &) = delete;
    StartupReadySignal &operator=(const StartupReadySignal &) = delete;
    ~StartupReadySignal() { Publish(); }
    void Publish() noexcept
    {
        if (std::exchange(published_, true)) return;
        channels_.render_ready.store(true, std::memory_order_release);
        channels_.NotifyMain();
    }

  private:
    RenderPorts &channels_;
    bool published_{};
};

// The producer pushes a tick's events before publishing its snapshot; draining second makes all of them visible.
RenderSnapshotExchange::ReadPair AcquireSnapshotThenDrainEvents(RenderSnapshotExchange::Consumer &snapshots,
    auto &pending, auto &queue, auto &&observe)
{
    auto pair = snapshots.AcquireLatest();
    pending.DrainIngress(queue, observe);
    return pair;
}

void RunRenderThreadBody(runtime_detail::RenderThreadContext &context)
{
    auto &channels = context.channels;
    const auto &config = context.config;
    const auto &content_owner = context.content_owner;
    auto &prepared_content = context.prepared_content;
    const auto &shipped_content = context.shipped_content;
    const auto &deployment_id = context.deployment_id;
    const auto &vfx_image = context.vfx_image;
    auto &task_system = context.task_system;
    auto &window = context.window;
    const auto &initial_renderer_settings = context.initial_renderer_settings;
    const auto &startup_graphics = context.startup_graphics;
    const auto &initial_native_output = context.initial_native_output;
    auto &native_input_frame = context.native_input_frame;
    auto &rendered_tick = context.rendered_tick;
    const auto record_thread_failure = [&](Result failure) { context.control.record_failure(std::move(failure)); };
    runtime_detail::RenderThreadDiagnostics diagnostics(context);
    const bool realtime = diagnostics.Realtime();
    const bool validation_enabled = diagnostics.ValidationEnabled();
    SetThreadName(L"HS Render");
    StartupReadySignal startup_ready(channels);
    try
    {
    const std::shared_ptr<const void> render_content_owner = content_owner;
    D3D12Renderer renderer;
    RendererConfig renderer_config = ProjectRendererConfig(initial_renderer_settings, startup_graphics);
    const auto user_data_root = SaveStore::DefaultRoot();
    if (!user_data_root.empty())
        renderer_config.pipeline_cache_directory = user_data_root / L"Cache" / L"Pipeline";
    std::vector<std::byte> startup_font;
    const auto font_result = [&]() -> Result {
#if defined(HS_DEVELOPMENT_TOOLS)
        if (!shipped_content)
        {
            ShippedContentOwner font_file;
            if (auto opened = ShippedContentOwner::Open(context.runtime_directory / L"Fonts" / L"NotoSansKR.ttf", font_file); !opened) return opened;
            if (!font_file.Size() || font_file.Size() > UINT32_MAX)
                return Result::Failure(ErrorCode::InvalidArgument, "hs_runtime", "Developer font extent is invalid.");
            startup_font.resize(static_cast<std::size_t>(font_file.Size()));
            return font_file.ReadExact(0, startup_font);
        }
#endif
        return shipping::ReadFont(*shipped_content, shipping::ImageInfo(), startup_font);
    }();
    if (!font_result)
    {
        record_thread_failure(font_result);
        return;
    }
    renderer_config.font_bytes = startup_font;
    renderer_config.display_output = initial_native_output;
    renderer_config.task_system = &task_system;
    renderer_config.window = window.Handle();
    diagnostics.Configure(renderer_config);
    renderer_config.surface_frontend = config.surface_frontend.value_or(SurfaceFrontend::VisibilityBuffer);
    if (config.geometry_frontend) renderer_config.geometry_frontend = *config.geometry_frontend;
    renderer_config.frame_generation_allowed = false;
    renderer_config.interpolate = realtime;
    renderer_config.content_generation_id = deployment_id;
    renderer_config.content_generation_lease = content_owner;
    renderer_config.packed_content = shipped_content;
    if (shipped_content) renderer_config.UseRendererCatalog(prepared_content.renderer);

    diagnostics.BeginRendererStartup();
    auto initialized = renderer.Initialize(std::move(renderer_config));
    diagnostics.EndRendererStartup(renderer, initialized.Succeeded());
    std::vector<std::byte>().swap(startup_font);
    if (!initialized)
    {
        record_thread_failure(initialized);
        return;
    }
    GraphicsSettings active_graphics = startup_graphics;
    SettingsData active_renderer_settings = initial_renderer_settings;
    GraphicsDisplayId active_native_output = initial_native_output;
    std::uint64_t active_settings_generation{};
    const auto restore_renderer_settings = [&] {
        GraphicsDisplayId restored_output;
        if (auto resolved = ResolveGraphicsDisplayOutput(window.Handle(),
                                                         active_native_output,
                                                         restored_output); !resolved)
            return resolved;
        auto restored = renderer.Resize(active_renderer_settings.width, active_renderer_settings.height);
        if (restored) restored = renderer.RequestGraphicsSettings(
            GraphicsSettingsRequest{active_settings_generation,
                GraphicsSettingsRequestCause::Recovery, active_graphics, restored_output});
        if (restored) active_native_output = std::move(restored_output);
        return restored;
    };
    diagnostics.OpenLogs();
    bool execution_receipt_pending{true};
    const auto publish_graphics_receipt = [&]() {
        execution_receipt_pending = true;
        const auto canonical = renderer.GetGraphicsSettingsStatus();
        const auto receipt = RendererGraphicsReceipt(renderer, active_graphics, active_settings_generation,
            canonical, static_cast<HWND>(window.Handle()), validation_enabled);
        channels.renderer_graphics_ui.store(receipt, std::memory_order_release);
        channels.NotifyMain();
        diagnostics.LogGraphicsSettings(active_graphics, active_settings_generation, canonical, *receipt);
    };
    publish_graphics_receipt();
    auto previous_ui_presentation = renderer.GetPresentationStatus();
    auto previous_receipt_phase = channels.session_phase.load(std::memory_order_acquire);
    bool settings_was_open{};
    startup_ready.Publish();

    auto active_frame_cap = initial_renderer_settings.frame_cap;
    auto active_borderless = initial_renderer_settings.borderless;
    auto active_vfx_quality = active_graphics.particle_quality == GraphicsQuality::Low
        ? VfxQuality::Low
        : active_graphics.particle_quality == GraphicsQuality::Medium
            ? VfxQuality::Medium : VfxQuality::High;
    bool renderer_settings_suspended{};

    if (auto prepared = diagnostics.PrepareTestRoom(renderer); !prepared)
    {
        record_thread_failure(prepared);
        return;
    }
    RenderSnapshotExchange::Consumer snapshot_consumer(channels.snapshots);
    runtime_detail::VfxSessionState vfx_session;
    runtime_detail::PreparedPairFacts vfx_pair_facts;
    runtime_detail::VfxTypedFrameInputs typed_vfx;
    std::vector<VfxScreenInput> typed_screen;
    std::vector<VfxLightInput> typed_lights;
    std::vector<VfxEntitySurfaceCommand> typed_surfaces;
    std::vector<runtime_detail::VfxEntitySurfacePersistentCapture> surface_persistent;
    runtime_detail::VfxEventTraces vfx_traces;
    runtime_detail::VfxCombatDirector combat_director;
    combat_director.Prepare(vfx_image);
    const auto drain_gpu_capture = [&] { return diagnostics.CollectGpuTimings(renderer, true); };
    bool frame_generation_allowed{};
    const auto set_frame_generation_allowed = [&](bool allowed) -> Result {
        if (frame_generation_allowed == allowed) return Result::Success();
        if (renderer.GetPresentationStatus().requested.mode != GraphicsFrameGenerationMode::Off)
            if (auto drained = drain_gpu_capture(); !drained) return drained;
        if (auto changed = renderer.SetFrameGenerationAllowed(allowed); !changed) return changed;
        frame_generation_allowed = allowed;
        publish_graphics_receipt();
        return Result::Success();
    };
    bool resized{};
    runtime_detail::PreciseSleeper render_sleeper;
    auto next_frame = std::chrono::steady_clock::now();
    RendererFrameResult frame;
    for (;;)
    {
        diagnostics.BeginFrame();
        GraphicsSettingsCommitRequest renderer_settings;
        bool apply_renderer_settings{};
        while (channels.renderer_settings.TryPop(renderer_settings))
            apply_renderer_settings = true;
        NativeWindowMessage window_message;
        bool display_receipt_changed{};
        while (channels.window_messages.TryPop(window_message))
        {
            renderer.HandleWindowMessage(window_message);
            display_receipt_changed |= window_message.message == WM_DISPLAYCHANGE;
        }
        if (display_receipt_changed) publish_graphics_receipt();
        ResizeCommand resize;
        const bool has_resize = channels.resize_commands.TryPop(resize);
        if (apply_renderer_settings || has_resize)
            if (auto drained = drain_gpu_capture(); !drained)
            {
                record_thread_failure(drained);
                break;
            }
        auto resize_error = ErrorCode::None;
        if (has_resize)
        {
            if (auto resize_result = renderer.Resize(resize.width, resize.height);
                !resize_result)
            {
                if (resize_result.Code() != ErrorCode::TaskFailed)
                {
                    record_thread_failure(resize_result);
                    break;
                }
                diagnostics.LogResizeFailure(resize_result);
                resize_error = resize_result.Code();
            }
            else if (!apply_renderer_settings)
            {
                active_renderer_settings.width = resize.width;
                active_renderer_settings.height = resize.height;
                publish_graphics_receipt();
            }
        }
        if (apply_renderer_settings)
        {
            const auto &effective = renderer_settings.effective;
            bool display_target_changed{};
            if (resize_error == ErrorCode::None &&
                effective.borderless != active_borderless)
            {
                if (auto resize_result = renderer.Resize(effective.width,
                                                          effective.height);
                    !resize_result)
                {
                    if (resize_result.Code() != ErrorCode::TaskFailed)
                    {
                        record_thread_failure(resize_result);
                        break;
                    }
                    diagnostics.LogResizeFailure(resize_result);
                    resize_error = resize_result.Code();
                }
                else
                    active_borderless = effective.borderless;
            }
            auto settings_error = resize_error;
            if (settings_error == ErrorCode::None)
            {
                auto next_graphics = renderer_settings.graphics_until_ack ? *renderer_settings.graphics_until_ack : active_graphics;
                GraphicsDisplayId next_native_output;
                display_target_changed = next_graphics.display_output.value != "auto" &&
                    next_graphics.display_output != active_native_output;
                auto applied = ResolveGraphicsDisplayOutput(window.Handle(),
                                                            next_graphics.display_output,
                                                            next_native_output);
                if (applied)
                {
                    display_target_changed = next_native_output != active_native_output;
                    applied = renderer.RequestGraphicsSettings(
                        GraphicsSettingsRequest{renderer_settings.generation,
                            renderer_settings.cause, next_graphics, next_native_output});
                }
                settings_error = applied.Code();
                if (applied)
                {
                    active_graphics = std::move(next_graphics);
                    active_native_output = std::move(next_native_output);
                    active_settings_generation = renderer_settings.generation;
                    active_renderer_settings = effective;
                    if (renderer_settings.cause == GraphicsSettingsRequestCause::Recovery)
                        renderer_settings_suspended = false;
                    active_frame_cap = effective.frame_cap;
                    active_vfx_quality = active_graphics.particle_quality == GraphicsQuality::Low
                        ? VfxQuality::Low
                        : active_graphics.particle_quality == GraphicsQuality::Medium
                            ? VfxQuality::Medium : VfxQuality::High;
                    publish_graphics_receipt();
                }
                else
                {
                    if (display_target_changed)
                        renderer_settings_suspended = true;
                    else
                    {
                        auto restored = restore_renderer_settings();
                        if (!restored) { record_thread_failure(restored); break; }
                        active_borderless = active_renderer_settings.borderless;
                        publish_graphics_receipt();
                    }
                }
            }
            if (!channels.renderer_settings_acks.TryPush(
                    {renderer_settings.generation, settings_error}))
            {
                record_thread_failure(Result::Failure(
                    ErrorCode::InvalidState, "hs_runtime",
                    "Renderer settings acknowledgment queue capacity exceeded."));
                break;
            }
            channels.NotifyMain();
        }

        if (!config.smoke && channels.resize_commands.Minimized() &&
            !channels.stop_requested.load(std::memory_order_acquire))
            std::this_thread::sleep_for(kMinimizedFrameInterval);
        const bool active_gameplay = AllowGameplayFrameGeneration(static_cast<SessionPhase>(
            channels.session_phase.load(std::memory_order_acquire)));
        if (auto policy = set_frame_generation_allowed(active_gameplay); !policy)
        { record_thread_failure(policy); break; }
        const bool has_current_snapshot = !renderer_settings_suspended && snapshot_consumer.AcquireLatest().has_current;
        std::uint64_t input_token{};
        if (has_current_snapshot)
        {
            const auto timer = diagnostics.Time(FrameWait::BeginInput);
            if (auto begun = renderer.BeginInputFrame(input_token); !begun)
            { record_thread_failure(begun); break; }
        }
        auto current_presentation = renderer.GetPresentationStatus();
        const bool native_latency = current_presentation.low_latency_active;
        if (current_presentation.effective_provider != previous_ui_presentation.effective_provider ||
            current_presentation.active_mode != previous_ui_presentation.active_mode ||
            current_presentation.maximum_multiplier != previous_ui_presentation.maximum_multiplier ||
            current_presentation.low_latency_active != previous_ui_presentation.low_latency_active ||
            current_presentation.availability != previous_ui_presentation.availability ||
            current_presentation.fallback_reason != previous_ui_presentation.fallback_reason)
        {
            previous_ui_presentation = std::move(current_presentation);
            publish_graphics_receipt();
        }
        const bool has_native_snapshot = native_latency && has_current_snapshot;
        if (native_latency && has_native_snapshot && config.smoke)
        {
            record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                "Native input latency requires actual window input; smoke playback has stopped that input source."));
            break;
        }
        native_input_frame.SetEnabled(native_latency && has_native_snapshot);
        if (native_latency && has_native_snapshot)
        {
            const auto token = input_token;
            if (!native_input_frame.RequestInput(token))
            {
                if (!channels.stop_requested.load(std::memory_order_acquire))
                    record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_runtime", "Native input frame request violated its acknowledged token order."));
                break;
            }
            if (const auto timer = diagnostics.Time(FrameWait::WindowInput);
                !native_input_frame.WaitInput(token)) break;
            if (auto sampled = renderer.InputSampled(token); !sampled) { record_thread_failure(sampled); break; }
            if (!native_input_frame.RequestSimulation(token))
            {
                if (!channels.stop_requested.load(std::memory_order_acquire))
                    record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_runtime", "Native simulation request did not match acknowledged input."));
                break;
            }
            if (const auto timer = diagnostics.Time(FrameWait::Simulation);
                !native_input_frame.WaitSimulation(token)) break;
            if (auto simulated = renderer.SimulationCompleted(token); !simulated) { record_thread_failure(simulated); break; }
        }
        auto snapshots = AcquireSnapshotThenDrainEvents(
            snapshot_consumer, vfx_session.raw_events, channels.presentation_events,
            [&](const PresentationEvent &event) { diagnostics.LogEvent(event); });
        if (renderer_settings_suspended)
        {
            if (channels.stop_requested.load(std::memory_order_acquire) &&
                channels.simulation_done.load(std::memory_order_acquire))
                break;
            std::this_thread::yield();
            continue;
        }
        if (snapshots.has_current &&
            (!config.smoke_render_lockstep ||
             snapshots.current.header.tick > rendered_tick.load(std::memory_order_acquire)))
        {
            const Tick source_tick = snapshots.current.header.tick;
            const auto source_session = snapshots.current.header.session_id;
            diagnostics.ReplaceWithTestRoom(snapshots, snapshots.ui_frame);
            const auto &current_snapshot = snapshots.current;
            const auto sample_time = std::chrono::steady_clock::now();
            const auto sample_alpha = RenderSnapshotInterpolation(snapshots, sample_time, realtime);
            const double display_tick = static_cast<double>(current_snapshot.header.tick) -
                (snapshots.has_previous && sample_alpha < 1.0f ? 1.0 - sample_alpha : 0.0);
            if (vfx_session.Synchronize(current_snapshot.header.session_id))
            {
                vfx_traces.Clear();
                combat_director.Clear();
            }
            const auto &ready_batch = vfx_session.raw_events.Prepare(
                current_snapshot.header.tick, vfx_session.session_id);
            if (config.resize_test && !resized &&
                snapshots.current.header.tick >= config.maximum_ticks / 2)
            {
                if (auto drained = drain_gpu_capture(); !drained)
                {
                    record_thread_failure(drained);
                    break;
                }
                if (auto resize_result =
                        renderer.Resize(config.width + 64, config.height + 36);
                    !resize_result)
                {
                    record_thread_failure(resize_result);
                    break;
                }
                resized = true;
            }
            DevToolsFrameData devtools{};
            diagnostics.DescribeFrame(devtools);
            const auto current_vfx = snapshots.has_current
                ? snapshots.current.persistent_vfx
                : std::span<const PersistentVfxVisual>{};
            const auto previous_vfx = snapshots.has_previous &&
                snapshots.previous.header.session_id == snapshots.current.header.session_id
                ? snapshots.previous.persistent_vfx
                : std::span<const PersistentVfxVisual>{};
            vfx_pair_facts.Prepare({
                .session_id = snapshots.current.header.session_id,
                .previous_publication = snapshots.has_previous
                    ? snapshots.previous.header.dynamic_pair_revision
                    : Sequence{},
                .current_publication = snapshots.current.header.dynamic_pair_revision},
                previous_vfx, current_vfx, snapshots.current.instances,
                snapshots.current.captured_instances);
            const runtime_detail::VfxOwnerFrame vfx_owners{current_vfx, previous_vfx, vfx_pair_facts,
                snapshots.current.header.tick, display_tick, sample_alpha};
            typed_vfx.Clear();
            runtime_detail::AppendEventInputs(vfx_image, ready_batch.events, typed_vfx);
            if (!diagnostics.InTestRoom())
                runtime_detail::AppendOwnerInputs(vfx_image, vfx_owners, typed_vfx);
            vfx_traces.Append(vfx_image, ready_batch.events, snapshots.current.header.tick, display_tick, typed_vfx.persistent);
            diagnostics.AppendTestRoomInputs(snapshots.current, typed_vfx);
            if (const auto tick = static_cast<double>(current_snapshot.header.tick); combat_director.BowTick() != tick)
            {
                std::optional<runtime_detail::VfxCombatDirector::BowPose> bow;
                const auto archer = std::ranges::find(current_snapshot.instances, RenderMesh::Archer, &RenderInstance::mesh);
                if (!diagnostics.InTestRoom() && archer != current_snapshot.instances.end())
                {
                    const auto index = static_cast<std::uint32_t>(archer - current_snapshot.instances.begin());
                    const auto pose = std::ranges::find(current_snapshot.poses, index, &AnimationPoseRef::instance_index);
                    if (const auto sampled = renderer.SampleBowPose(*archer,
                            pose == current_snapshot.poses.end() ? nullptr : &*pose))
                        bow = {sampled->grip, sampled->direction};
                }
                combat_director.TrackBow(tick, bow);
            }
            combat_director.Consume(typed_vfx, static_cast<double>(snapshots.current.header.tick), display_tick, sample_alpha,
                [&](VfxEventInput &warning) { return runtime_detail::FollowWarningOwner(warning, vfx_owners); });
            combat_director.Build(display_tick);
            for (const auto &input : combat_director.SurfaceEvents())
                vfx_session.surfaces.push_back({.input = input});
            for (const auto &input : typed_vfx.events)
                if (vfx_image.IsScreenEffect(input.effect_handle))
                    vfx_session.screen_hits.push_back(input);
            vfx_session.raw_events.AcknowledgeActivation();

            const Tick surface_tick = snapshots.current.header.tick;
            const auto surface_instance = [&](std::uint64_t id) -> const RenderInstance * {
                if (const auto *instance = vfx_pair_facts.Instance(id, snapshots.current.instances))
                    return instance;
                if (sample_alpha < 1.0f && snapshots.has_previous)
                {
                    const auto found = std::find_if(snapshots.previous.instances.begin(), snapshots.previous.instances.end(),
                        [id](const auto &instance) { return instance.stable_id == id; });
                    if (found != snapshots.previous.instances.end()) return &*found;
                }
                return nullptr;
            };
            const auto terminal_phase = static_cast<SessionPhase>(
                channels.session_phase.load(std::memory_order_acquire));
            const auto terminal_tick = vfx_session.UpdateTerminalClock(
                surface_tick, terminal_phase, sample_time);
            const double death_current_tick = terminal_phase == SessionPhase::Victory || terminal_phase == SessionPhase::Defeat
                ? static_cast<double>(terminal_tick) : display_tick;
            std::erase_if(vfx_session.surfaces, [&](auto &surface) {
                const auto &input = surface.input;
                const auto *context = std::get_if<VfxContextPayload>(&input.payload);
                if (!context || context->owner_id == 0) return true;
                const bool death = vfx_image.FindEntitySurface(input.effect_handle)->outlives_body != 0;
                const double age = (death ? death_current_tick : display_tick) - static_cast<double>(input.event_tick);
                if (age >= static_cast<double>(vfx_image.Effect(input.effect_handle)->seconds) * 60.0) return true;
                if (surface.captured) return false;
                if (death)
                {
                    if (const auto *body = vfx_pair_facts.Capture(snapshots.current.header.session_id, input.sequence,
                            input.event_tick, context->owner_id, snapshots.current.captured_instances))
                    {
                        surface.instance = body->instance;
                        surface.animation_pose = body->animation_pose;
                        surface.captured = surface.has_animation_pose = true;
                    }
                }
                else if (const auto *body = surface_instance((2ull << 60) | context->owner_id))
                {
                    surface.instance = *body;
                    surface.captured = true;
                }
                return false;
            });
            surface_persistent.clear();
            for (const auto &input : combat_director.SurfaceStates())
            {
                const auto *entity = std::get_if<VfxEntityPayload>(&input.payload);
                if (!entity) continue;
                const auto *actual = surface_instance(entity->render_instance_id);
                const auto *visual = vfx_pair_facts.Current(
                    input.stable_id, PersistentVfxKind::BossPhaseTransition, current_vfx);
                if (!visual || visual->status_episode_generation != input.status_episode_generation)
                    visual = vfx_pair_facts.Previous(
                        input.stable_id, PersistentVfxKind::BossPhaseTransition, previous_vfx);
                if (visual && visual->status_episode_generation != input.status_episode_generation)
                    visual = nullptr;
                if (actual && visual)
                    surface_persistent.push_back({input, *actual, visual->active_tick, visual->expires});
            }
            typed_surfaces.clear();
            runtime_detail::AppendVfxTypedEntitySurfaceCommands(vfx_image,
                vfx_session.surfaces, surface_persistent, active_vfx_quality, display_tick,
                death_current_tick, typed_surfaces);
            diagnostics.CountUnsupportedInputs(typed_vfx);
            std::erase_if(vfx_session.screen_hits, [&](const VfxEventInput &input) {
                return (display_tick - static_cast<double>(input.event_tick)) / 60.0 >= vfx_image.Effect(input.effect_handle)->seconds;
            });
            runtime_detail::BuildVfxTypedScreenCommands(vfx_image, vfx_session.screen_hits, typed_vfx.persistent,
                current_snapshot.header.tick, display_tick, vfx_session.low_health_pulse, typed_screen);
            diagnostics.KeepActiveStationScreenEffects(typed_screen);
            typed_lights.assign(combat_director.Lights().begin(), combat_director.Lights().end());
            diagnostics.BeginRender();
            auto package_snapshots = snapshots;
            auto camera = InterpolateRenderCamera(snapshots, sample_alpha);
            const auto camera_kick = combat_director.CameraKick();
            camera.target = {camera.target.x + camera_kick.x, camera.target.y + camera_kick.y, camera.target.z + camera_kick.z};
            const auto *displayed_ui = diagnostics.OverrideView(package_snapshots, camera)
                ? nullptr : snapshots.ui_frame.get();
            RenderPackage render_input{
                .camera = camera,
                .snapshots = package_snapshots,
                .vfx = {
                    .emitters = combat_director.Emitters(),
                    .lights = typed_lights,
                    .screen = typed_screen,
                    .entity_surfaces = typed_surfaces,
                },
                .devtools = devtools,
                .ui_draw_content = displayed_ui && displayed_ui->draw_content
                    ? displayed_ui->draw_content : EmptyUiDrawContent(),
                .ui_packet_generation = displayed_ui ? displayed_ui->generation : 0,
                .display_sample = RenderDisplaySample{sample_time, sample_alpha},
            };
            diagnostics.OverrideEffects(render_input);
            if (!AllowGameplayFrameGeneration(static_cast<SessionPhase>(channels.session_phase.load(std::memory_order_acquire))))
                if (auto policy = set_frame_generation_allowed(false); !policy)
                { record_thread_failure(policy); break; }
            const auto rendered = diagnostics.Render(renderer, render_input, frame);
            const auto receipts = runtime_detail::AcceptRendererReceipts(frame,
                channels.ui_packets, snapshots.ui_frame,
                snapshots.current.header.session_id);
            if (receipts.ui_receipt_rejected)
                OutputDebugStringA("Presented UI receipt did not match the retained packet; prior accepted frame retained.\n");
            if (!rendered)
            {
                record_thread_failure(rendered);
                break;
            }
            if (auto captured = diagnostics.CaptureViews(renderer, source_tick); !captured)
            { record_thread_failure(captured); break; }
            if (diagnostics.InTestRoom() ? frame.identity.presentation_id != 0
                                         : frame.presented_ui_packet_generation != 0)
                native_input_frame.PresentedSession(source_session,
                    diagnostics.InTestRoom() ? source_tick : frame.rendered_tick);
            if (auto logged = diagnostics.LogFrame(renderer, frame, snapshots, active_graphics,
                    active_settings_generation, active_frame_cap, native_latency); !logged)
            { record_thread_failure(logged); break; }
            if (config.smoke_render_lockstep)
            {
                rendered_tick.store(source_tick, std::memory_order_release);
                diagnostics.NotifyRendered();
            }
            const auto receipt_phase = channels.session_phase.load(std::memory_order_acquire);
            if (execution_receipt_pending || receipt_phase != previous_receipt_phase)
            {
                publish_graphics_receipt();
                execution_receipt_pending = false;
                previous_receipt_phase = receipt_phase;
            }
            const auto settings_page = static_cast<UiPage>(channels.ui_page.load(std::memory_order_acquire));
            const auto settings_phase = static_cast<SessionPhase>(receipt_phase);
            const bool settings_open = (settings_phase == SessionPhase::MainMenu && settings_page == UiPage::MainMenuSettings) ||
                                       (settings_phase == SessionPhase::Paused && settings_page == UiPage::PauseSettings);
            if (settings_open && !settings_was_open) publish_graphics_receipt();
            settings_was_open = settings_open;
            if (settings_open) diagnostics.UpdateSettingsTelemetry(renderer);
            channels.rendered_frames.store(frame.frame, std::memory_order_release);
            channels.devtools_capture_mouse.store(frame.capture_mouse,
                                                   std::memory_order_release);
            channels.devtools_capture_keyboard.store(frame.capture_keyboard,
                                                      std::memory_order_release);
            diagnostics.ForwardDebugCommand(frame);
            diagnostics.SetRenderedTick(source_tick, frame.rendered_tick);
            if (active_frame_cap != 0 && realtime && !renderer.UsesNativeFrameLimiter())
            {
                next_frame += std::chrono::nanoseconds(
                    1'000'000'000ull * renderer.OutputFramesPerRender() / std::clamp(active_frame_cap, 1u, 1000u));
                render_sleeper.SleepUntil(next_frame);
                if (std::chrono::steady_clock::now() > next_frame +
                                                               std::chrono::milliseconds(100))
                {
                    next_frame = std::chrono::steady_clock::now();
                }
            }

        }
        else if (!diagnostics.WaitForSimulationTick())
            render_sleeper.SleepFor(std::chrono::milliseconds(1));

        if (auto finished = diagnostics.FinishSmoke(renderer, snapshots.has_current); !finished)
        {
            record_thread_failure(finished);
            break;
        }
        if (channels.stop_requested.load(std::memory_order_acquire) &&
            channels.simulation_done.load(std::memory_order_acquire) &&
            channels.presentation_events.Size() == 0)
        {
            break;
        }
    }

    native_input_frame.Cancel();
    // Shutdown releases the query readbacks, so the last in-flight captures are collected first.
    const auto shutdown_renderer = [&] {
        if (auto drained = drain_gpu_capture(); !drained) record_thread_failure(drained);
        diagnostics.BeforeRendererShutdown(renderer);
        if (auto shutdown = renderer.Shutdown(); !shutdown) record_thread_failure(shutdown);
    };
    shutdown_renderer();
    diagnostics.Finish(renderer);
    }
    catch (const std::bad_alloc &)
    {
        record_thread_failure(Result::Failure(ErrorCode::TaskFailed, "hs_runtime", "Out of memory"));
    }
}

}

void RunRenderThread(runtime_detail::RenderThreadContext context, std::stop_token stop)
{
    const std::stop_callback on_owner_stop(stop, [&] {
        context.control.request_stop();
        context.control.finish_simulation();
    });
    RunRenderThreadBody(context);
}

}
