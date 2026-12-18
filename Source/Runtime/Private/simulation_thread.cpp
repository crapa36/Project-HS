#include "simulation_thread.hpp"

#include <hs/runtime/application.hpp>
#include <hs/render_data/render_snapshot_storage.hpp>
#include <hs/runtime/shipping_content.hpp>
#include <hs/runtime/prepared_content.hpp>
#include <hs/runtime/vfx_image_io.hpp>
#include <hs/core/shipped_content_owner.hpp>
#ifdef HS_DEVELOPMENT_TOOLS
#include <hs/game_rules/simulation_rules_io.hpp>
#include <hs/asset_manifest/selected_generation.hpp>
#endif
#include <hs/presentation/projector.hpp>
#include <hs/presentation/meadow_surface.hpp>
#include <hs/presentation/process_scene.hpp>

#include "runtime_channels.hpp"
#if defined(HS_DEVELOPMENT_TOOLS)
#include "preview_scene.hpp"
#include "asset_test_room.hpp"
#endif
#include "native_input_frame.hpp"
#include "precise_sleep.hpp"
#include "ui_command_admission.hpp"
#include "runtime_diagnostics.hpp"
#include "translucency_diagnostics_log.hpp"
#include "audio_session.hpp"
#include "vfx_catalog.hpp"
#include "vfx_typed_frame_adapter.hpp"
#include "vfx_typed_ground_commands.hpp"
#include "vfx_upgrade_dispatch.hpp"
#include "vfx_typed_light_commands.hpp"
#include "vfx_typed_distortion_commands.hpp"
#include "vfx_typed_decal_commands.hpp"
#include "vfx_typed_volume_commands.hpp"
#include "vfx_typed_screen_commands.hpp"
#include "vfx_typed_mesh_commands.hpp"
#include "vfx_typed_fresnel_commands.hpp"
#include "vfx_typed_ribbon_commands.hpp"
#include "vfx_typed_flash_commands.hpp"
#include "vfx_typed_mote_commands.hpp"
#include "vfx_typed_ballistic_commands.hpp"
#include "vfx_birth_admission.hpp"
#include "vfx_profile_admission.hpp"
#include "vfx_birth_retirement.hpp"
#include "vfx_visible_outputs.hpp"
#include "frame_performance_schema.hpp"
#include "vfx_session_state.hpp"
#include "renderer_receipts.hpp"
#include "renderer_settings_projection.hpp"
#include "startup_graphics_settings.hpp"
#include "window.hpp"
#include "camera_pose.hpp"

#include <hs/core/fixed_step_clock.hpp>
#include <hs/gameplay/game_simulation.hpp>
#include <hs/jobs/task_system.hpp>
#include <hs/renderer/renderer.hpp>
#include <hs/render_data/render_package.hpp>
#include <hs/runtime/audio_engine.hpp>
#ifdef HS_DEVELOPMENT_TOOLS
#include <hs/runtime/playtest_recording.hpp>
#endif
#include <hs/runtime/save_store.hpp>
#include <hs/runtime/settings_projection.hpp>

#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <stop_token>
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

#ifdef HS_DEVELOPMENT_TOOLS
Result RefillDiagnosticEnemies(GameSimulation &simulation, std::uint32_t target,
                               std::uint64_t &spawn_index, std::uint32_t &added)
{
    if (!target) return Result::Success();
    const auto probe = simulation.GetSessionProbe();
    if (probe.normal_enemy_count > target || probe.boss_count != 0)
        return Result::Failure(ErrorCode::InvalidState, "hs_runtime", "Diagnostic enemy fixture exceeded its population.");
    const auto deficit = target - probe.normal_enemy_count;
    for (std::uint32_t i = 0; i < deficit; ++i, ++spawn_index)
    {
        const auto angle = static_cast<double>(spawn_index) * 2.39996322972865332;
        const auto radius = 6.0 + 4.0 * static_cast<double>(spawn_index % 101) / 100.0;
        const Float2 position{probe.player_position.x + static_cast<float>(std::cos(angle) * radius),
                              probe.player_position.y + static_cast<float>(std::sin(angle) * radius)};
        if (auto result = simulation.ApplyDebugCommand({DebugCommandKind::SpawnEnemy,
                spawn_index % 4 == 3 ? static_cast<std::uint64_t>(EnemyKind::Ranged) :
                                      static_cast<std::uint64_t>(EnemyKind::Melee), 0, position}); !result)
            return result;
    }
    const auto after = simulation.GetSessionProbe();
    if (after.normal_enemy_count != target || after.boss_count != 0)
        return Result::Failure(ErrorCode::InvalidState, "hs_runtime", "Diagnostic enemy fixture could not fill its population.");
    added += deficit;
    return Result::Success();
}
#endif

} // namespace

namespace
{

void RunSimulationThreadBody(runtime_detail::SimulationThreadContext &context)
{
    // Names match the Main-scope objects this body used to capture by reference.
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
#ifdef HS_DEVELOPMENT_TOOLS
    auto &rendered_tick = context.rendered_tick;
    const bool realtime = context.realtime;
    const bool capture_diagnostics = context.capture_diagnostics;
    const bool replaying = context.replaying;
    const auto effective_seed = context.effective_seed;
    auto &replay = context.replay;
    auto &playtest_recorder = context.playtest_recorder;
    auto &smoke_mutex = context.smoke_mutex;
    auto &smoke_cv = context.smoke_cv;
    const auto notify_smoke = [&] { context.notify_smoke(); };
#else
    constexpr bool realtime = true;
    constexpr bool capture_diagnostics = false;
    constexpr bool replaying = false;
#endif
    SetThreadName(L"HS Simulation");
    GameSimulation simulation;
    SettingsData projection_settings = initial_projection_settings;
#ifdef HS_DEVELOPMENT_TOOLS
    if (auto initialized = simulation.Initialize(
            {.seed = effective_seed, .automatic_choices = config.smoke,
             .start_in_main_menu = !config.smoke && !config.test_room,
             .scenario = {.player_stationary = config.test_room_capture.has_value(),
                          .player_invulnerable = config.diagnostic_enemy_count != 0 || config.test_room,
                          .progression_enabled = config.diagnostic_enemy_count == 0 && !config.test_room,
                          .automatic_spawning = config.diagnostic_enemy_count == 0 && !config.test_room},
             .capture_checksums = config.diagnostic_enemy_count == 0 && !config.test_room &&
                                  (config.smoke || config.record_playtest || replaying),
             .capture_detailed_balance = config.record_playtest,
             .capture_hit_rates = config.record_playtest},
            simulation_rules);
        !initialized)
    {
        record_thread_failure(initialized);
        finish_simulation();
        return;
    }
#else
    if (auto initialized = simulation.Initialize(
            {.seed = config.seed, .automatic_choices = false, .start_in_main_menu = true,
             .capture_checksums = false,
             .capture_detailed_balance = false, .capture_hit_rates = false},
            simulation_rules);
        !initialized)
    {
        record_thread_failure(initialized);
        finish_simulation();
        return;
    }
#endif

#ifdef HS_DEVELOPMENT_TOOLS
    const auto captured_skill =
        config.skill_vfx_capture < kCombatSkillCount
            ? static_cast<SkillKind>(config.skill_vfx_capture)
            : SkillKind::Count;
    if (captured_skill != SkillKind::Count)
    {
        if (captured_skill != SkillKind::BasicAttack)
        {
            if (auto granted = simulation.ApplyDebugCommand(
                    {DebugCommandKind::GrantSkill,
                     static_cast<std::uint64_t>(captured_skill)});
                !granted)
            {
                record_thread_failure(granted);
                finish_simulation();
                return;
            }
        }
        for (std::uint32_t upgrade = 0; upgrade < kUpgradeCount; ++upgrade)
        {
            if ((config.skill_vfx_upgrade_mask & (1u << upgrade)) == 0) continue;
            if (auto granted = simulation.ApplyDebugCommand(
                    {DebugCommandKind::GrantUpgrade,
                     static_cast<std::uint64_t>(captured_skill), upgrade});
                !granted)
            {
                record_thread_failure(granted);
                finish_simulation();
                return;
            }
        }
        constexpr std::array enemy_positions{
            Float2{-2.0f, 5.0f}, Float2{0.0f, 5.0f}, Float2{2.0f, 5.0f},
            Float2{-3.0f, 7.0f}, Float2{-1.0f, 7.0f}, Float2{1.0f, 7.0f},
            Float2{3.0f, 7.0f},  Float2{-2.0f, 9.0f}, Float2{0.0f, 9.0f},
            Float2{2.0f, 9.0f},  Float2{-1.0f, 11.0f}, Float2{1.0f, 11.0f}};
        for (const auto position : enemy_positions)
        {
            if (auto spawned = simulation.ApplyDebugCommand(
                    {DebugCommandKind::SpawnEnemy, 0, 0, position});
                !spawned)
            {
                record_thread_failure(spawned);
                finish_simulation();
                return;
            }
        }
    }
    if (config.monster_preview_asset < kEnemyArchetypeCount)
    {
        const auto boss = config.monster_preview_asset >= kNormalEnemyKindCount;
        if (auto spawned = simulation.ApplyDebugCommand(
                {boss ? DebugCommandKind::SpawnBoss : DebugCommandKind::SpawnEnemy,
                 boss ? config.monster_preview_asset - static_cast<std::uint32_t>(kNormalEnemyKindCount) : config.monster_preview_asset,
                 0, {0.0f, 0.0f}});
            !spawned)
        {
            record_thread_failure(spawned);
            finish_simulation();
            return;
        }
    }
    if (config.boss_phase2_capture || config.boss_vfx_capture < kBossKindCount)
    {
        if (auto spawned = simulation.ApplyDebugCommand(
                {DebugCommandKind::SpawnBoss,
                 config.boss_phase2_capture ? 2u : config.boss_vfx_capture});
            !spawned)
        {
            record_thread_failure(spawned);
            finish_simulation();
            return;
        }
    }
#endif

#ifdef HS_DEVELOPMENT_TOOLS
    std::uint64_t diagnostic_spawn_index{};
    std::uint32_t initial_added{};
    {
        if (auto filled = RefillDiagnosticEnemies(simulation, config.diagnostic_enemy_count, diagnostic_spawn_index, initial_added); !filled)
        {
            record_thread_failure(filled);
            finish_simulation();
            return;
        }
    }
#endif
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
    std::vector<std::uint64_t> ui_projection_facts;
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
            case DomainSignalKind::RicochetLinked:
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
            // Gameplay appends DomainSignals in sequence order. Advance over
            // every event so repeated read seeds cannot re-admit an old line.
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
        // Seed the preceding endpoint without consuming or replaying pending events.
        enemy_animations.Update(model, {});
#ifdef HS_DEVELOPMENT_TOOLS
        if (config.test_room)
        {
            auto room_scene = std::make_shared<StaticRenderScene>();
            room_scene->content_generation_id = deployment_id;
            launch_environment = std::move(room_scene);
        }
        else launch_environment = ProcessSceneView(BuildProcessSceneAtLaunch(model, presentation_catalog.environment_props, deployment_id));
#else
        launch_environment = ProcessSceneView(BuildProcessSceneAtLaunch(model, presentation_catalog.environment_props, deployment_id));
#endif
        auto ground = std::make_shared<MeadowGroundQuery>();
        if (auto prepared = ground->Prepare(launch_environment->instances); !prepared)
        { record_thread_failure(prepared); finish_simulation(); return; }
        launch_ground = std::move(ground);
#if defined(HS_DEVELOPMENT_TOOLS)
        if (config.test_room)
            if (auto room_ground = channels.room_ground.load(std::memory_order_acquire)) launch_ground = std::move(room_ground);
#endif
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
#ifdef HS_DEVELOPMENT_TOOLS
    std::vector<PresentationEvent> record_events;
#endif
#ifdef HS_DEVELOPMENT_TOOLS
    std::size_t next_timeline_action{};
    std::size_t replay_frame_index{};
#endif
#ifdef HS_DEVELOPMENT_TOOLS
    bool smoke_finished{};
#else
    constexpr bool smoke_finished = false;
#endif
    runtime_detail::PreciseSleeper simulation_sleeper;
    while (!channels.stop_requested.load(std::memory_order_acquire))
    {
        const auto native_token = native_input_frame.AwaitSimulation();
        if (channels.stop_requested.load(std::memory_order_acquire)) break;
        std::uint32_t tick_count = 1;
        FixedStepClock::Clock::time_point first_tick_boundary{};
        if (realtime)
        {
            now = FixedStepClock::Clock::now();
            const auto advanced = clock.Advance(now);
            tick_count = advanced.tick_count;
            first_tick_boundary = advanced.first_tick_boundary;
            if (tick_count == 0)
            {
                if (native_token) { native_input_frame.Simulated(native_token); continue; }
                simulation_sleeper.SleepFor(std::chrono::milliseconds(1));
                continue;
            }
        }

        bool stop_remaining_admitted_steps{};
        for (std::uint32_t local_tick = 0;
             local_tick < tick_count &&
             !smoke_finished && !stop_remaining_admitted_steps;
             ++local_tick)
        {
#ifdef HS_DEVELOPMENT_TOOLS
            auto harness_added = std::exchange(initial_added, 0u);
#else
            constexpr std::uint32_t harness_added = 0;
#endif
            bool snapshot_published{};
            bool forced_dynamic_refresh{};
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
#ifdef HS_DEVELOPMENT_TOOLS
            if (replaying)
            {
                if (replay_frame_index >= replay.frames.size())
                {
                    request_stop();
                    break;
                }
                input = replay.frames[replay_frame_index].View();
            }
            else
#endif
            {
                input.target_tick =
                    channels.completed_tick.load(std::memory_order_relaxed) + 1;
                input.held = channels.held_input.load(std::memory_order_acquire);
                input.ordered_edges = std::span(action_storage.data(), action_count);
                input.ui_actions =
                    std::span(ui_action_storage.data(), ui_action_count);
            }
#ifdef HS_DEVELOPMENT_TOOLS
            if (captured_skill != SkillKind::Count && !replaying)
            {
                input.held.aim_world = {config.skill_vfx_aim.x, 0.0f,
                                        config.skill_vfx_aim.y};
                input.held.basic_attack_held =
                    captured_skill == SkillKind::BasicAttack && input.target_tick >= 5;
                const auto add_edge = [&](GameAction action, EdgeKind kind) {
                    action_storage[action_count++] =
                        {static_cast<Sequence>(0xF000u + input.target_tick), action, kind};
                    input.ordered_edges =
                        std::span(action_storage.data(), action_count);
                };
                if (captured_skill != SkillKind::BasicAttack && input.target_tick == 5)
                    add_edge(GameAction::SkillQ, EdgeKind::Pressed);
                if (captured_skill == SkillKind::ChargedShot && input.target_tick == 65)
                    add_edge(GameAction::SkillQ, EdgeKind::Released);
            }
#endif
#ifdef HS_DEVELOPMENT_TOOLS
            if (config.diagnostic_enemy_count)
            {
                const auto player = simulation.GetSessionProbe().player_position;
                constexpr std::array route{Float3{25, 0, 10}, Float3{38, 0, -22}, Float3{8, 0, -42},
                                           Float3{-28, 0, -34}, Float3{-42, 0, 2}, Float3{-24, 0, 36},
                                           Float3{12, 0, 42}, Float3{0, 0, 0}};
                // Right-click style move orders: a one-tick press routes through the player flow
                // field. Basic attack roots the player and clears the order, so it closes each leg.
                constexpr std::uint64_t leg_ticks = 600, attack_ticks = 90;
                const auto leg_tick = (input.target_tick - 1) % leg_ticks;
                input.held.move_held = leg_tick < leg_ticks - attack_ticks && leg_tick % 60 == 0;
                input.held.move_target_world = route[((input.target_tick - 1) / leg_ticks) % route.size()];
                input.held.basic_attack_held = leg_tick >= leg_ticks - attack_ticks;
                input.held.aim_world = {player.x, 0, player.y + 8};
                if (input.target_tick >= 180 && (input.target_tick - 180) % 90 == 0)
                {
                    if (action_count == action_storage.size())
                    {
                        record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_runtime", "Diagnostic input edge capacity exceeded."));
                        break;
                    }
                    constexpr std::array skills{GameAction::SkillQ, GameAction::SkillW, GameAction::SkillE, GameAction::SkillR};
                    action_storage[action_count++] = {static_cast<Sequence>(0xF0000000ull + input.target_tick),
                        skills[((input.target_tick - 180) / 90) % skills.size()], EdgeKind::Pressed};
                    input.ordered_edges = std::span(action_storage.data(), action_count);
                }
            }
#endif
#ifdef HS_DEVELOPMENT_TOOLS
            if (next_timeline_action < config.timeline_actions.size() &&
                config.timeline_actions[next_timeline_action].target_tick < input.target_tick)
            {
                record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                                            "Timeline action missed its target tick."));
                break;
            }
            while (next_timeline_action < config.timeline_actions.size() &&
                   config.timeline_actions[next_timeline_action].target_tick ==
                       input.target_tick)
            {
                forced_dynamic_refresh = true;
                const auto &scheduled = config.timeline_actions[next_timeline_action++];
                if (auto applied = simulation.ApplyDebugCommand(
                        {static_cast<DebugCommandKind>(scheduled.kind), scheduled.value,
                         scheduled.secondary, scheduled.position});
                    !applied)
                {
                    record_thread_failure(applied);
                    break;
                }
            }
#endif
#ifdef HS_DEVELOPMENT_TOOLS
            if (config.boss_phase2_capture && config.smoke && !replaying &&
                input.target_tick == 10)
            {
                forced_dynamic_refresh = true;
                if (auto damaged = simulation.ApplyDebugCommand(
                        {DebugCommandKind::DamageFinalBoss, 2250}); !damaged)
                {
                    record_thread_failure(damaged);
                    break;
                }
            }
#endif
            if (channels.stop_requested.load(std::memory_order_acquire))
                break;
#ifdef HS_DEVELOPMENT_TOOLS
            DebugCommand debug_command;
            while (channels.debug_commands.TryPop(debug_command))
            {
                forced_dynamic_refresh = true;
                if (auto applied = simulation.ApplyDebugCommand(debug_command); !applied)
                {
                    record_thread_failure(applied);
                    break;
                }
            }
#endif
            const auto tick = simulation.TickFixed(input);
#ifdef HS_DEVELOPMENT_TOOLS
            if (config.diagnostic_enemy_count)
            {
                if (auto filled = RefillDiagnosticEnemies(simulation, config.diagnostic_enemy_count, diagnostic_spawn_index, harness_added); !filled)
                {
                    record_thread_failure(filled);
                    break;
                }
            }
#endif
#ifdef HS_DEVELOPMENT_TOOLS
            const bool final_smoke_frame =
                config.smoke &&
                (tick.tick >= config.maximum_ticks ||
                 tick.phase == SessionPhase::Victory ||
                 tick.phase == SessionPhase::Defeat);
#else
            constexpr bool final_smoke_frame = false;
#endif
            {
                auto read_scope = simulation.BorrowTickReadView();
                const auto &model = read_scope.View();
                const bool new_session = !has_dynamic_sample ||
                    dynamic_current.header.session_id != model.session_id;
                const bool tick_changed = !has_dynamic_sample ||
                    dynamic_current.header.tick != model.tick;
                bool ground_changed = false;
#if defined(HS_DEVELOPMENT_TOOLS)
                if (config.test_room)
                    if (auto room_ground = channels.room_ground.load(std::memory_order_acquire);
                        room_ground && room_ground != launch_ground)
                    { launch_ground = std::move(room_ground); ground_changed = true; }
#endif
                retain_line_signals(model);
                const bool project_dynamic = new_session || tick_changed || tick.world_changed ||
                    forced_dynamic_refresh || ground_changed || harness_added != 0;
                if (project_dynamic)
                {
                    enemy_animations.Update(model, model.domain_signals);
                }
                const auto &probe = model.session;
                channels.PublishSessionProbe(probe, model.session_id);
#ifdef HS_DEVELOPMENT_TOOLS
                if (replaying && !config.replay_compare && tick.checksum !=
                                     replay.frames[replay_frame_index].expected_checksum)
                {
                    record_thread_failure(Result::Failure(
                        ErrorCode::InvalidState, "hs_playtest",
                        std::format("Replay checksum mismatch at tick {}.", tick.tick)));
                    break;
                }
                if (replaying) ++replay_frame_index;
#endif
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

                try
                {
                    channels.PublishAudioTick({model.session_id, probe.tick, tick.phase,
                        {probe.player_position.x, 0.0f, probe.player_position.y}});
#ifdef HS_DEVELOPMENT_TOOLS
                    channels.ProjectDomainSignalsOnce(model.domain_signals, *launch_ground,
                        capture_diagnostics, config.record_playtest ? &record_events : nullptr);
#else
                    channels.ProjectDomainSignalsOnce(model.domain_signals, *launch_ground,
                        false, nullptr);
#endif
                    const auto step = project_dynamic ? enemy_animations.Step() : std::nullopt;
                    if (const auto footstep = ProjectPlayerFootstep(model, step, *launch_ground))
                        channels.PublishAudioEvent(*footstep);
                    ripples.Advance(model, step, *launch_ground);
#ifdef HS_DEVELOPMENT_TOOLS
                    if (config.record_playtest)
                    {
                        if (auto recorded = playtest_recorder.Record(
                                input, tick.checksum, probe, simulation.GetBalanceTelemetry(),
                                record_events, model.session_id); !recorded)
                        {
                            record_thread_failure(recorded);
                            break;
                        }
                    }
#endif
                }
                catch (const std::exception &failure)
                {
                    // Fanout may already be partial. Stop instead of replaying this tick.
                    record_thread_failure(Result::Failure(ErrorCode::TaskFailed, "hs_runtime", failure.what()));
                    break;
                }
                catch (...)
                {
                    record_thread_failure(Result::Failure(ErrorCode::TaskFailed, "hs_runtime",
                        "Simulation tick presentation failed."));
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

                // Retain every actual dynamic sample, but publish UI only once after catch-up.
                if (local_tick + 1 == tick_count || stop_remaining_admitted_steps ||
                    final_smoke_frame || config.smoke_render_lockstep)
                {
                    auto slot = channels.snapshots.TryBeginRetainedWrite();
                    // The terminal snapshot must reach the renderer.  Waiting
                    // here only applies to exchange backpressure for that final
                    // frame; it never advances the simulation another tick.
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
                            CaptureUiProjectionFacts(model, presentation_catalog, ui_draw_state,
                                projection_settings, static_cast<std::uint8_t>(modal_phase),
                                pending_rebind, input_rejected, ui_projection_facts);
                            const bool reuse_draw = prepared_ui &&
                                runtime_detail::SameUiDrawInputs(*prepared_ui,
                                    ui_projection_facts, graphics_ui);
                            std::shared_ptr<const UiDrawContent> draw_content = reuse_draw
                                ? prepared_ui->draw_content : nullptr;
                            std::shared_ptr<const std::vector<std::uint64_t>> draw_facts = reuse_draw
                                ? prepared_ui->draw_facts : nullptr;
                            if (!reuse_draw)
                            {
                                ProjectTickUi(model, presentation_catalog, ui_draw_state,
                                    projection_settings, slot->Storage(), pending_rebind, graphics_ui.get());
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
                                draw_facts = std::make_shared<const std::vector<std::uint64_t>>(
                                    ui_projection_facts);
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
            } // Read borrows end before clearing signals or the next mutation.
            simulation.ClearDomainSignals();
            channels.completed_tick.store(tick.tick, std::memory_order_release);
#ifdef HS_DEVELOPMENT_TOOLS
            notify_smoke();
#endif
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
#ifdef HS_DEVELOPMENT_TOOLS
                std::unique_lock lock(smoke_mutex);
                smoke_cv.wait(lock, [&] {
                    return rendered_tick.load(std::memory_order_acquire) >= tick.tick ||
                        channels.stop_requested.load(std::memory_order_acquire);
                });
#endif
                if (channels.stop_requested.load(std::memory_order_acquire))
                    break;
            }
            if (tick.phase == SessionPhase::QuitRequested)
            {
                request_stop();
                break;
            }

            // TickFixed does not advance a terminal gameplay clock.
#ifdef HS_DEVELOPMENT_TOOLS
            if (final_smoke_frame)
            {
                smoke_finished = true;
                break;
            }
#endif
        }

        if (native_token) native_input_frame.Simulated(native_token);
#ifdef HS_DEVELOPMENT_TOOLS
        if (smoke_finished)
        {
            break;
        }
#endif
    }
    if (auto shutdown = simulation.Shutdown(); !shutdown)
    {
        record_thread_failure(shutdown);
    }
    native_input_frame.Cancel();
    finish_simulation();
}

} // namespace

void RunSimulationThread(runtime_detail::SimulationThreadContext context, std::stop_token stop)
{
    const std::stop_callback on_owner_stop(stop, [&] { context.control.request_stop(); });
    try
    {
        RunSimulationThreadBody(context);
    }
    catch (const std::bad_alloc &)
    {
        // Same boundary as the render thread: report and stop, instead of
        // std::terminate from an exception escaping the thread function.
        context.control.record_failure(Result::Failure(ErrorCode::TaskFailed, "hs_runtime", "Out of memory"));
        context.native_input_frame.Cancel();
        context.control.finish_simulation();
    }
}

} // namespace hs
