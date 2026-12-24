#include "simulation_thread.hpp"

#include "camera_pose.hpp"
#include "native_input_frame.hpp"
#include "precise_sleep.hpp"
#include "simulation_thread_diagnostics.hpp"
#include "ui_command_admission.hpp"

#include <hs/core/fixed_step_clock.hpp>
#include <hs/gameplay/game_simulation.hpp>
#include <hs/presentation/meadow_surface.hpp>
#include <hs/presentation/process_scene.hpp>
#include <hs/presentation/projector.hpp>
#include <hs/render_data/render_snapshot_storage.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <exception>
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

using runtime_detail::GraphicsUiPhase;
using runtime_detail::SetThreadName;
using runtime_detail::SettingsConfirmButton;
using runtime_detail::SettingsStatusText;

constexpr FixedStepClock::Duration kTickLead = std::chrono::milliseconds(2);

void RunSimulationThreadBody(runtime_detail::SimulationThreadContext &context)
{
    auto &channels = context.channels;
    const auto &config = context.config;
    const auto &simulation_rules = context.simulation_rules;
    const auto &presentation_catalog = context.presentation_catalog;
    const auto &runtime_camera = context.runtime_camera;
    const auto &deployment_id = context.deployment_id;
    const auto &initial_projection_settings = context.initial_projection_settings;
    auto &native_input_frame = context.native_input_frame;
    const auto &display_modal_phase = context.display_modal_phase;
    const auto record_thread_failure = [&](Result failure) { context.control.record_failure(std::move(failure)); };
    const auto request_stop = [&] { context.control.request_stop(); };
    const auto finish_simulation = [&] { context.control.finish_simulation(); };
    runtime_detail::SimulationThreadDiagnostics diagnostics(context);
    const bool realtime = diagnostics.Realtime();
    SetThreadName(L"HS Simulation");
    GameSimulation simulation;
    SettingsData projection_settings = initial_projection_settings;
    if (auto initialized = simulation.Initialize(diagnostics.StartupConfig(), simulation_rules); !initialized)
    {
        record_thread_failure(initialized);
        finish_simulation();
        return;
    }
    if (auto prepared = diagnostics.PrepareFixture(simulation); !prepared)
    {
        record_thread_failure(prepared);
        finish_simulation();
        return;
    }
    FixedStepClock clock;
    auto now = FixedStepClock::Clock::now();
    (void)clock.Advance(now);
    std::uint64_t observed_focus_epoch{};
    Sequence publish_sequence{};
    RenderSnapshotStorage dynamic_previous(1'024, 256, 4, 0);
    RenderSnapshotStorage dynamic_current(1'024, 256, 4, 0);
    bool has_dynamic_sample{};
    bool has_previous_dynamic_sample{};
    std::vector<DomainSignal> retained_line_signals;
    std::uint64_t retained_line_session{};
    Sequence retained_line_sequence_high_water{};
    Tick retained_line_last_tick{};
    bool retained_line_state_initialized{};
    std::uint64_t display_clock_epoch{};
    RenderClockMode display_clock_mode{RenderClockMode::Scripted};
    std::uint64_t dynamic_pair_revision{};
    std::optional<std::uint64_t> rendered_session_barrier;
    bool rendered_playing_barrier{};
    std::shared_ptr<const UiFrame> prepared_ui;
    std::array<ActionEdge, 256> action_storage{};
    std::array<UiAction, 64> ui_action_storage{};
    auto previous_phase = config.smoke ? SessionPhase::Playing : SessionPhase::MainMenu;
    EnemyAnimationState enemy_animations;
    RippleTimeline ripples;
    std::shared_ptr<const StaticRenderScene> launch_environment;
    std::shared_ptr<const MeadowGroundQuery> launch_ground = std::make_shared<MeadowGroundQuery>();
    const auto configure_dynamic_camera = [&] {
        const auto zoom_percent = static_cast<float>(channels.camera_zoom_percent.load(std::memory_order_acquire));
        const auto pose = ComputeRuntimeCameraPose(runtime_camera.distance_m,
            runtime_camera.pitch_degrees, zoom_percent);
        dynamic_current.camera.yaw_degrees = runtime_camera.yaw_degrees;
        dynamic_current.camera.pitch_degrees = pose.pitch_degrees;
        dynamic_current.camera.vertical_fov_degrees = runtime_camera.vertical_fov_degrees;
        dynamic_current.camera.distance = pose.distance_m;
        dynamic_current.camera.target_height_offset = pose.target_height_m;
        dynamic_current.camera.target.y = pose.target_height_m +
            launch_ground->Height({dynamic_current.camera.target.x, dynamic_current.camera.target.z});
    };
    const auto retain_line_signals = [&](const TickReadView &model) {
        if (!retained_line_state_initialized || retained_line_session != model.session_id ||
            model.tick < retained_line_last_tick)
        {
            retained_line_signals.clear();
            retained_line_sequence_high_water = 0;
            retained_line_session = model.session_id;
            retained_line_state_initialized = true;
        }
        const auto is_line_signal = [](DomainSignalKind kind) {
            switch (kind)
            {
            case DomainSignalKind::BurnTransferred:
            case DomainSignalKind::RelicChainLinked: return true;
            default: return false;
            }
        };
        std::erase_if(retained_line_signals, [&](const DomainSignal &signal) {
            return signal.tick + 11 <= model.tick;
        });
        for (const auto &signal : model.domain_signals)
        {
            if (signal.sequence <= retained_line_sequence_high_water) continue;
            retained_line_sequence_high_water = signal.sequence;
            if (!is_line_signal(signal.kind) || signal.session_id != model.session_id ||
                signal.tick > model.tick || signal.tick + 11 <= model.tick ||
                (signal.flags & static_cast<std::uint8_t>(DomainSignalFlag::HasTarget)) == 0)
                continue;
            retained_line_signals.push_back(signal);
        }
        retained_line_last_tick = model.tick;
    };
    {
        auto read_scope = simulation.BorrowTickReadView();
        const auto &model = read_scope.View();
        retain_line_signals(model);
        enemy_animations.Update(model, {});
        launch_environment = diagnostics.TestRoomScene();
        if (!launch_environment)
            launch_environment = ProcessSceneView(BuildProcessSceneAtLaunch(model, presentation_catalog.environment_props, deployment_id));
        auto ground = std::make_shared<MeadowGroundQuery>();
        if (auto prepared = ground->Prepare(launch_environment->instances); !prepared)
        { record_thread_failure(prepared); finish_simulation(); return; }
        launch_ground = std::move(ground);
        (void)diagnostics.ReplaceGround(launch_ground);
        if (auto projected = ProjectDynamicTick(model, dynamic_current,
                launch_environment, *launch_ground, &enemy_animations, retained_line_signals); !projected)
        {
            record_thread_failure(projected);
            finish_simulation();
            return;
        }
        configure_dynamic_camera();
        now = FixedStepClock::Clock::now();
        clock.Realign(now);
        display_clock_epoch = 1;
        display_clock_mode = !realtime ? RenderClockMode::Scripted
            : model.session.phase == SessionPhase::Playing ? RenderClockMode::RealtimeRunning
                                                           : RenderClockMode::Frozen;
        dynamic_current.header.clock = {display_clock_epoch, display_clock_mode,
            realtime ? now : FixedStepClock::Clock::time_point{}};
        dynamic_current.header.dynamic_pair_revision = ++dynamic_pair_revision;
        has_dynamic_sample = true;
    }
    bool smoke_finished{};
    runtime_detail::PreciseSleeper simulation_sleeper;
    while (!channels.stop_requested.load(std::memory_order_acquire))
    {
        const auto native_token = native_input_frame.AwaitSimulation();
        if (channels.stop_requested.load(std::memory_order_acquire)) break;
        std::uint32_t tick_count = 1;
        FixedStepClock::Clock::time_point first_tick_boundary{};
        if (realtime)
        {
            const auto tick_lead = native_token ? FixedStepClock::Duration::zero() : kTickLead;
            now = FixedStepClock::Clock::now();
            const auto advanced = clock.Advance(now + tick_lead);
            tick_count = advanced.tick_count;
            first_tick_boundary = advanced.first_tick_boundary;
            if (tick_count == 0)
            {
                if (native_token) { native_input_frame.Simulated(native_token); continue; }
                simulation_sleeper.SleepUntil(clock.NextTickBoundary() - tick_lead);
                continue;
            }
        }

        bool stop_remaining_admitted_steps{};
        for (std::uint32_t local_tick = 0;
             local_tick < tick_count &&
             !smoke_finished && !stop_remaining_admitted_steps;
             ++local_tick)
        {
            bool snapshot_published{};
            SettingsData updated_presentation_settings;
            while (channels.presentation_settings.TryPop(
                updated_presentation_settings))
                projection_settings = updated_presentation_settings;
            std::size_t ui_action_count{};
            runtime_detail::UiActionEnvelope queued_ui_action;
            if (channels.ui_actions.TryPop(queued_ui_action))
            {
                const auto authoritative_session = simulation.GetSessionProbe();
                const auto authoritative_session_id = channels.current_session_id.load(
                    std::memory_order_acquire);
                if (runtime_detail::UiActionCurrent(queued_ui_action, authoritative_session_id,
                                                    authoritative_session))
                    ui_action_storage[ui_action_count++] = queued_ui_action.action;
                else
                    channels.ui_input_rejected.store(true, std::memory_order_release);
            }
            const auto focus_epoch = channels.focus_epoch.load(std::memory_order_acquire);
            if (focus_epoch != observed_focus_epoch)
            {
                channels.action_edges.ClearConsumer();
                observed_focus_epoch = focus_epoch;
            }

            std::size_t action_count{};
            ActionEdge action;
            while (action_count < action_storage.size() &&
                   channels.action_edges.TryPop(action))
            {
                const auto current_phase = static_cast<SessionPhase>(
                    channels.session_phase.load(std::memory_order_acquire));
                const auto ui_page = static_cast<UiPage>(
                    channels.ui_page.load(std::memory_order_acquire));
                if (action.kind == EdgeKind::Pressed &&
                    action.action == GameAction::Pause &&
                    ((current_phase == SessionPhase::Paused &&
                      ui_page == UiPage::PauseSettings) ||
                     (current_phase == SessionPhase::MainMenu &&
                      ui_page != UiPage::Root)))
                {
                    channels.ui_page.store(static_cast<std::uint8_t>(UiPage::Root),
                                           std::memory_order_release);
                    channels.character_details_page.store(0, std::memory_order_release);
                    continue;
                }
                if (action.kind == EdgeKind::Pressed && action.action == GameAction::Pause &&
                    current_phase == SessionPhase::Paused &&
                    (ui_page == UiPage::CharacterOverview || ui_page == UiPage::CharacterSkills ||
                     ui_page == UiPage::CharacterStats))
                {
                    channels.ui_page.store(static_cast<std::uint8_t>(UiPage::Root),
                                           std::memory_order_release);
                    channels.character_details_page.store(0, std::memory_order_release);
                    channels.loadout_source.store(0xFF, std::memory_order_release);
                }
                if (action.kind == EdgeKind::Pressed &&
                    action.action == GameAction::CharacterPage)
                {
                    channels.ui_page.store(
                        static_cast<std::uint8_t>(
                            current_phase == SessionPhase::Playing
                                ? UiPage::CharacterOverview
                                : UiPage::Root),
                        std::memory_order_release);
                    channels.loadout_source.store(0xFF, std::memory_order_release);
                    channels.character_details_page.store(0, std::memory_order_release);
                }
                action_storage[action_count++] = action;
            }

            InputFrame input;
            input.target_tick = channels.completed_tick.load(std::memory_order_relaxed) + 1;
            input.held = channels.held_input.load(std::memory_order_acquire);
            input.ordered_edges = std::span(action_storage.data(), action_count);
            input.ui_actions = std::span(ui_action_storage.data(), ui_action_count);
            if (auto prepared = diagnostics.BeforeTick(simulation, {input, action_storage, action_count}); !prepared)
            {
                record_thread_failure(prepared);
                break;
            }
            if (channels.stop_requested.load(std::memory_order_acquire))
                break;
            const auto tick = simulation.TickFixed(input);
            if (auto refilled = diagnostics.AfterTick(simulation); !refilled)
            {
                record_thread_failure(refilled);
                break;
            }
            const bool world_edited = diagnostics.TakeWorldEdited();
            const bool final_smoke_frame = diagnostics.IsFinalSmokeTick(tick);
            {
                auto read_scope = simulation.BorrowTickReadView();
                const auto &model = read_scope.View();
                const bool new_session = !has_dynamic_sample ||
                    dynamic_current.header.session_id != model.session_id;
                const bool tick_changed = !has_dynamic_sample ||
                    dynamic_current.header.tick != model.tick;
                const bool ground_changed = diagnostics.ReplaceGround(launch_ground);
                retain_line_signals(model);
                const bool project_dynamic = new_session || tick_changed || tick.world_changed ||
                    world_edited || ground_changed;
                if (project_dynamic)
                {
                    enemy_animations.Update(model, model.domain_signals);
                }
                const auto &probe = model.session;
                channels.PublishSessionProbe(probe, model.session_id);
                if (auto matched = diagnostics.CheckReplay(tick); !matched)
                {
                    record_thread_failure(matched);
                    break;
                }
                channels.camera_target_x.store(probe.player_position.x,
                                               std::memory_order_release);
                channels.camera_target_z.store(probe.player_position.y,
                                               std::memory_order_release);
                channels.session_phase.store(static_cast<std::uint8_t>(tick.phase),
                                             std::memory_order_release);
                if ((tick.phase == SessionPhase::Victory ||
                     tick.phase == SessionPhase::Defeat) &&
                    tick.phase != previous_phase)
                {
                    channels.completed_run_kills += probe.kills;
                    if (tick.phase == SessionPhase::Victory)
                    {
                        ++channels.completed_run_wins;
                    }
                    channels.best_level = std::max(channels.best_level,
                                                   static_cast<std::uint32_t>(probe.level));
                }
                previous_phase = tick.phase;

                const auto stop_after_partial_fanout = [&](const char *reason) {
                    record_thread_failure(Result::Failure(ErrorCode::TaskFailed, "hs_runtime", reason));
                };
                try
                {
                    channels.PublishAudioTick({model.session_id, probe.tick, tick.phase,
                        {probe.player_position.x, 0.0f, probe.player_position.y}});
                    channels.ProjectDomainSignalsOnce(model.domain_signals, *launch_ground,
                        diagnostics.TracesEvents(), diagnostics.RecordedEvents());
                    const auto step = project_dynamic ? enemy_animations.Step() : std::nullopt;
                    if (const auto footstep = ProjectPlayerFootstep(model, step, *launch_ground))
                        channels.PublishAudioEvent(*footstep);
                    ripples.Advance(model, step, *launch_ground);
                    if (auto recorded = diagnostics.RecordTick(input, tick, probe, simulation, model.session_id);
                        !recorded)
                    {
                        record_thread_failure(recorded);
                        break;
                    }
                }
                catch (const std::exception &failure)
                {
                    stop_after_partial_fanout(failure.what());
                    break;
                }
                catch (...)
                {
                    stop_after_partial_fanout("Simulation tick presentation failed.");
                    break;
                }

                const auto next_clock_mode = !realtime ? RenderClockMode::Scripted
                    : tick.phase == SessionPhase::Playing ? RenderClockMode::RealtimeRunning
                                                        : RenderClockMode::Frozen;
                auto current_boundary = first_tick_boundary + FixedStepClock::kFixedStep * local_tick;
                if (realtime && has_dynamic_sample &&
                    (new_session || model.tick < dynamic_current.header.tick ||
                     (display_clock_mode != RenderClockMode::RealtimeRunning &&
                      next_clock_mode == RenderClockMode::RealtimeRunning)))
                {
                    current_boundary = FixedStepClock::Clock::now();
                    clock.Realign(current_boundary);
                    stop_remaining_admitted_steps = true;
                }
                if (new_session || next_clock_mode != display_clock_mode ||
                    (has_dynamic_sample && model.tick < dynamic_current.header.tick))
                    ++display_clock_epoch;
                display_clock_mode = next_clock_mode;
                if (new_session || tick_changed)
                {
                    has_previous_dynamic_sample = has_dynamic_sample && !new_session &&
                        model.tick > dynamic_current.header.tick &&
                        model.tick - dynamic_current.header.tick == 1;
                    std::swap(dynamic_previous, dynamic_current);
                }
                if (project_dynamic) dynamic_current.Clear();
                if (project_dynamic)
                {
                    if (auto projected = ProjectDynamicTick(model, dynamic_current,
                            launch_environment, *launch_ground, &enemy_animations, retained_line_signals); !projected)
                    {
                        record_thread_failure(projected);
                        break;
                    }
                    dynamic_current.SetRipples(ripples.Ripples());
                }
                if (project_dynamic) ++dynamic_pair_revision;
                dynamic_current.header.checksum = model.checksum;
                dynamic_current.header.dynamic_pair_revision = dynamic_pair_revision;
                dynamic_current.header.clock = {display_clock_epoch, display_clock_mode,
                    realtime ? current_boundary
                             : FixedStepClock::Clock::time_point{}};
                configure_dynamic_camera();
                has_dynamic_sample = true;

                if (local_tick + 1 == tick_count || stop_remaining_admitted_steps ||
                    final_smoke_frame || config.smoke_render_lockstep)
                {
                    auto slot = channels.snapshots.TryBeginRetainedWrite();
                    while (!slot && final_smoke_frame &&
                           !channels.stop_requested.load(std::memory_order_acquire))
                    {
                        std::this_thread::yield();
                        slot = channels.snapshots.TryBeginRetainedWrite();
                    }
                    if (slot)
                    {
                        const auto graphics_ui = channels.presentation_graphics_ui.load(std::memory_order_acquire);
                        const PresentationUiState ui_draw_state{
                            static_cast<UiPage>(channels.ui_page.load(std::memory_order_acquire)),
                            channels.collection_skill.load(std::memory_order_acquire),
                            channels.character_skill.load(std::memory_order_acquire),
                            channels.loadout_source.load(std::memory_order_acquire),
                            channels.settings_group.load(std::memory_order_acquire),
                            channels.settings_page.load(std::memory_order_acquire),
                            channels.character_details_page.load(std::memory_order_acquire)};
                        const auto modal_phase = display_modal_phase.load(std::memory_order_acquire);
                        const auto pending_rebind = channels.pending_rebind_slot.load(std::memory_order_acquire);
                        const auto input_rejected = channels.ui_input_rejected.load(std::memory_order_acquire);
                        try
                        {
                            (void)slot->Storage().CopyRetainedDynamicFrom(dynamic_current.View());
                            auto ui_projection_facts = CaptureUiProjectionFacts(model, ui_draw_state,
                                projection_settings, pending_rebind,
                                static_cast<std::uint8_t>(modal_phase), input_rejected);
                            const bool reuse_draw = prepared_ui &&
                                runtime_detail::SameUiDrawInputs(*prepared_ui,
                                    ui_projection_facts, graphics_ui);
                            std::shared_ptr<const UiDrawContent> draw_content = reuse_draw
                                ? prepared_ui->draw_content : nullptr;
                            std::shared_ptr<const UiProjectionFacts> draw_facts = reuse_draw
                                ? prepared_ui->draw_facts : nullptr;
                            if (!reuse_draw)
                            {
                                ProjectTickUi(ui_projection_facts, presentation_catalog,
                                    graphics_ui.get(), slot->Storage());
                                const auto page = ui_draw_state.page;
                                if ((page == UiPage::MainMenuSettings || page == UiPage::PauseSettings) &&
                                    modal_phase != GraphicsUiPhase::Applied)
                                {
                                    UiModel backdrop;
                                    backdrop.kind = UiModel::Kind::Panel;
                                    backdrop.anchor_pixels = {550, 360};
                                    backdrop.size_pixels = {820, 360};
                                    backdrop.color_argb = 0xF0202430u;
                                    const auto title = SettingsStatusText(
                                        modal_phase == GraphicsUiPhase::AwaitingDisplayConfirmation
                                            ? "화면 모드를 유지하시겠습니까? (15초 안에 확인)"
                                            : modal_phase == GraphicsUiPhase::RestoringDisplay
                                                ? "이전 화면 모드로 복원 중..."
                                                : "화면 모드 적용 중...", {620, 440});
                                    slot->Storage().AddUi(backdrop);
                                    slot->Storage().AddUi(title);
                                    if (modal_phase == GraphicsUiPhase::AwaitingDisplayConfirmation)
                                    {
                                        slot->Storage().AddUi(SettingsConfirmButton("유지", runtime_detail::kDisplayKeepButton));
                                        slot->Storage().AddUi(SettingsConfirmButton("취소", runtime_detail::kDisplayCancelButton));
                                    }
                                }
                                if (input_rejected)
                                    slot->Storage().AddUi(SettingsStatusText(
                                        "입력을 처리하지 못했습니다. 잠시 후 다시 눌러 주세요.",
                                        {500, 1000}, 0xFF80C0FFu));
                                auto content = std::make_shared<UiDrawContent>();
                                content->models = slot->Storage().TakeUiModels();
                                draw_content = std::move(content);
                                draw_facts = std::make_shared<const UiProjectionFacts>(
                                    std::move(ui_projection_facts));
                            }
                            auto ui_frame = std::make_shared<UiFrame>();
                            ui_frame->generation = publish_sequence + 1;
                            ui_frame->session_id = model.session_id;
                            ui_frame->session = model.session;
                            ui_frame->ui = ui_draw_state;
                            ui_frame->settings = projection_settings;
                            ui_frame->graphics_model = graphics_ui;
                            ui_frame->modal_phase = static_cast<std::uint8_t>(modal_phase);
                            ui_frame->pending_rebind_slot = pending_rebind;
                            ui_frame->input_rejected = input_rejected;
                            ui_frame->draw_facts = std::move(draw_facts);
                            ui_frame->draw_content = std::move(draw_content);
                            const auto previous_sample = dynamic_previous.View();
                            if (realtime) simulation_sleeper.SleepUntil(current_boundary);
                            std::move(*slot).Publish(publish_sequence + 1,
                                has_previous_dynamic_sample ? &previous_sample : nullptr, ui_frame);
                            ++publish_sequence;
                            prepared_ui = std::move(ui_frame);
                            snapshot_published = true;
                        }
                        catch (const std::bad_alloc &)
                        {
                            std::move(*slot).Abandon();
                            record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                                "UI frame could not be prepared."));
                            break;
                        }
                        catch (...)
                        {
                            std::move(*slot).Abandon();
                            throw;
                        }
                    }
                    else if (final_smoke_frame || config.smoke_render_lockstep)
                    {
                        record_thread_failure(Result::Failure(
                            ErrorCode::InvalidState, "hs_gameplay",
                            "Smoke render snapshot could not be published."));
                        break;
                    }
                }
            }
            simulation.ClearDomainSignals();
            channels.completed_tick.store(tick.tick, std::memory_order_release);
            diagnostics.NotifyCompleted();
            channels.gameplay_checksum.store(tick.checksum, std::memory_order_release);
            const bool new_rendered_session = !rendered_session_barrier ||
                *rendered_session_barrier != dynamic_current.header.session_id;
            if (realtime && snapshot_published &&
                (new_rendered_session || (tick.phase == SessionPhase::Playing && !rendered_playing_barrier)))
            {
                if (native_token) native_input_frame.Simulated(native_token);
                if (!native_input_frame.WaitPresentedSession(dynamic_current.header.session_id, tick.tick)) break;
                rendered_session_barrier = dynamic_current.header.session_id;
                if (new_rendered_session) rendered_playing_barrier = false;
                if (tick.phase == SessionPhase::Playing) rendered_playing_barrier = true;
                clock.Realign(FixedStepClock::Clock::now());
                stop_remaining_admitted_steps = true;
            }
            if (config.smoke_render_lockstep && !final_smoke_frame)
            {
                diagnostics.WaitForRender(tick.tick);
                if (channels.stop_requested.load(std::memory_order_acquire))
                    break;
            }
            if (tick.phase == SessionPhase::QuitRequested)
            {
                request_stop();
                break;
            }

            if (final_smoke_frame)
            {
                smoke_finished = true;
                break;
            }
        }

        if (native_token) native_input_frame.Simulated(native_token);
        if (smoke_finished) break;
    }
    if (auto shutdown = simulation.Shutdown(); !shutdown)
    {
        record_thread_failure(shutdown);
    }
    native_input_frame.Cancel();
    finish_simulation();
}

}

void RunSimulationThread(runtime_detail::SimulationThreadContext context, std::stop_token stop)
{
    const std::stop_callback on_owner_stop(stop, [&] { context.control.request_stop(); });
    try
    {
        RunSimulationThreadBody(context);
    }
    catch (const std::bad_alloc &)
    {
        context.control.record_failure(Result::Failure(ErrorCode::TaskFailed, "hs_runtime", "Out of memory"));
        context.native_input_frame.Cancel();
        context.control.finish_simulation();
    }
}

}
