#include "simulation_thread_diagnostics.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <mutex>
#include <utility>

namespace hs::runtime_detail
{

SimulationThreadDiagnostics::SimulationThreadDiagnostics(SimulationThreadContext &context) : context_(context)
{
    if (context.config.skill_vfx_capture < kCombatSkillCount)
        captured_skill_ = static_cast<SkillKind>(context.config.skill_vfx_capture);
    if (context.config.diagnostic_enemy_count && !context.config.artifact_directory.empty())
    {
        cost_file_.open(context.config.artifact_directory / "simulation.csv", std::ios::binary);
        cost_file_ << "tick,begin_qpc,simulated_qpc,refilled_qpc,published_qpc,enemies,spawned,kills,"
                      "player_projectiles,enemy_projectiles,pickups,signals,cast\n";
    }
}

SimulationConfig SimulationThreadDiagnostics::StartupConfig() const noexcept
{
    const auto &config = context_.config;
    const bool scripted_arena = config.diagnostic_enemy_count != 0 || config.test_room;
    return {.seed = context_.effective_seed,
            .automatic_choices = config.smoke,
            .start_in_main_menu = !config.smoke && !config.test_room,
            .scenario = {.player_stationary = config.test_room_capture.has_value(),
                         .player_invulnerable = scripted_arena,
                         .progression_enabled = !scripted_arena,
                         .automatic_spawning = !scripted_arena},
            .capture_checksums = !scripted_arena && (config.smoke || config.record_playtest || context_.replaying),
            .capture_detailed_balance = config.record_playtest,
            .capture_hit_rates = config.record_playtest};
}

Result SimulationThreadDiagnostics::Apply(GameSimulation &simulation, const DebugCommand &command)
{
    world_edited_ = true;
    return simulation.ApplyDebugCommand(command);
}

Result SimulationThreadDiagnostics::RefillEnemies(GameSimulation &simulation)
{
    const auto target = context_.config.diagnostic_enemy_count;
    if (!target) return Result::Success();
    const auto probe = simulation.GetSessionProbe();
    if (probe.normal_enemy_count > target || probe.boss_count != 0)
        return Result::Failure(ErrorCode::InvalidState, "hs_runtime", "Diagnostic enemy fixture exceeded its population.");
    const auto deficit = target - probe.normal_enemy_count;
    cost_.spawned = deficit;
    // With every relic, spawns inside skill reach die in one endless explosion chain, so they walk in from outside it.
    const auto [spawn_radius, spawn_width] = context_.config.diagnostic_skill_rotation
        ? std::pair{18.0, 8.0} : std::pair{6.0, 4.0};
    for (std::uint32_t i = 0; i < deficit; ++i, ++spawn_index_)
    {
        const auto angle = static_cast<double>(spawn_index_) * 2.39996322972865332;
        const auto radius = spawn_radius + spawn_width * static_cast<double>(spawn_index_ % 101) / 100.0;
        const Float2 position{probe.player_position.x + static_cast<float>(std::cos(angle) * radius),
                              probe.player_position.y + static_cast<float>(std::sin(angle) * radius)};
        const auto kind = spawn_index_ % 4 == 3 ? EnemyKind::Ranged : EnemyKind::Melee;
        if (auto result = Apply(simulation,
                {DebugCommandKind::SpawnEnemy, static_cast<std::uint64_t>(kind), 0, position}); !result)
            return result;
    }
    const auto after = simulation.GetSessionProbe();
    if (after.normal_enemy_count != target || after.boss_count != 0)
        return Result::Failure(ErrorCode::InvalidState, "hs_runtime", "Diagnostic enemy fixture could not fill its population.");
    return Result::Success();
}

Result SimulationThreadDiagnostics::PrepareFixture(GameSimulation &simulation)
{
    const auto &config = context_.config;
    if (captured_skill_ != SkillKind::Count)
    {
        const auto skill = static_cast<std::uint64_t>(captured_skill_);
        if (captured_skill_ != SkillKind::BasicAttack)
            if (auto granted = Apply(simulation, {DebugCommandKind::GrantSkill, skill}); !granted) return granted;
        for (std::uint32_t upgrade = 0; upgrade < kUpgradeCount; ++upgrade)
        {
            if ((config.skill_vfx_upgrade_mask & (1u << upgrade)) == 0) continue;
            if (auto granted = Apply(simulation, {DebugCommandKind::GrantUpgrade, skill, upgrade}); !granted)
                return granted;
        }
        constexpr std::array enemy_positions{
            Float2{-2.0f, 5.0f}, Float2{0.0f, 5.0f}, Float2{2.0f, 5.0f},
            Float2{-3.0f, 7.0f}, Float2{-1.0f, 7.0f}, Float2{1.0f, 7.0f},
            Float2{3.0f, 7.0f},  Float2{-2.0f, 9.0f}, Float2{0.0f, 9.0f},
            Float2{2.0f, 9.0f},  Float2{-1.0f, 11.0f}, Float2{1.0f, 11.0f}};
        for (const auto position : enemy_positions)
            if (auto spawned = Apply(simulation, {DebugCommandKind::SpawnEnemy, 0, 0, position}); !spawned)
                return spawned;
    }
    if (config.monster_preview_asset < kEnemyArchetypeCount)
    {
        constexpr auto first_boss = static_cast<std::uint32_t>(kNormalEnemyKindCount);
        const bool boss = config.monster_preview_asset >= first_boss;
        if (auto spawned = Apply(simulation,
                {boss ? DebugCommandKind::SpawnBoss : DebugCommandKind::SpawnEnemy,
                 boss ? config.monster_preview_asset - first_boss : config.monster_preview_asset}); !spawned)
            return spawned;
    }
    if (config.boss_phase2_capture || config.boss_vfx_capture < kBossKindCount)
        if (auto spawned = Apply(simulation, {DebugCommandKind::SpawnBoss,
                config.boss_phase2_capture ? 2u : config.boss_vfx_capture}); !spawned)
            return spawned;
    if (config.diagnostic_skill_rotation)
    {
        for (std::uint32_t skill = 0; skill < kCombatSkillCount; ++skill)
            for (std::uint32_t upgrade = 0; upgrade < kUpgradeCount; ++upgrade)
                if (auto granted = Apply(simulation, {DebugCommandKind::GrantUpgrade, skill, upgrade}); !granted)
                    return granted;
        for (std::uint32_t relic = 0; relic < kRelicCount; ++relic)
            if (auto granted = Apply(simulation, {DebugCommandKind::GrantRelic, relic}); !granted) return granted;
        constexpr Tick crowd_survives_growth = 240 * 60 * 60;
        if (auto grown = Apply(simulation, {DebugCommandKind::SetGrowthTick, crowd_survives_growth}); !grown) return grown;
    }
    return RefillEnemies(simulation);
}

std::shared_ptr<const StaticRenderScene> SimulationThreadDiagnostics::TestRoomScene() const
{
    if (!context_.config.test_room) return nullptr;
    auto scene = std::make_shared<StaticRenderScene>();
    scene->content_generation_id = context_.deployment_id;
    return scene;
}

bool SimulationThreadDiagnostics::ReplaceGround(std::shared_ptr<const MeadowGroundQuery> &ground) const
{
    if (!context_.config.test_room) return false;
    auto room_ground = context_.channels.room_ground.load(std::memory_order_acquire);
    if (!room_ground || room_ground == ground) return false;
    ground = std::move(room_ground);
    return true;
}

void SimulationThreadDiagnostics::HoldCapturedSkill(TickInput &input) const
{
    const auto &config = context_.config;
    auto &frame = input.frame;
    frame.held.aim_world = {config.skill_vfx_aim.x, 0.0f, config.skill_vfx_aim.y};
    if (config.skill_vfx_move)
    {
        frame.held.move_held = true;
        frame.held.move_target_world = {config.skill_vfx_move->x, 0.0f, config.skill_vfx_move->y};
    }
    frame.held.basic_attack_held = captured_skill_ == SkillKind::BasicAttack && frame.target_tick >= 5;
    const auto add_edge = [&](EdgeKind kind) {
        input.edges[input.edge_count++] =
            {static_cast<Sequence>(0xF000u + frame.target_tick), GameAction::SkillQ, kind};
        frame.ordered_edges = input.edges.first(input.edge_count);
    };
    if (captured_skill_ != SkillKind::BasicAttack && frame.target_tick == 5) add_edge(EdgeKind::Pressed);
    if (captured_skill_ == SkillKind::ChargedShot && frame.target_tick == 65) add_edge(EdgeKind::Released);
}

Result SimulationThreadDiagnostics::DriveEnemyFixture(const GameSimulation &simulation, TickInput &input) const
{
    auto &frame = input.frame;
    const auto player = simulation.GetSessionProbe().player_position;
    constexpr std::array route{Float3{25, 0, 10}, Float3{38, 0, -22}, Float3{8, 0, -42},
                               Float3{-28, 0, -34}, Float3{-42, 0, 2}, Float3{-24, 0, 36},
                               Float3{12, 0, 42}, Float3{0, 0, 0}};
    constexpr std::uint64_t leg_ticks = 600, attack_ticks = 90;
    const auto leg_tick = (frame.target_tick - 1) % leg_ticks;
    frame.held.move_held = leg_tick < leg_ticks - attack_ticks && leg_tick % 60 == 0;
    frame.held.move_target_world = route[((frame.target_tick - 1) / leg_ticks) % route.size()];
    frame.held.basic_attack_held = leg_tick >= leg_ticks - attack_ticks;
    frame.held.aim_world = {player.x, 0, player.y + 8};
    if (frame.target_tick < 180 || (frame.target_tick - 180) % 90 != 0) return Result::Success();
    if (input.edge_count == input.edges.size())
        return Result::Failure(ErrorCode::InvalidState, "hs_runtime", "Diagnostic input edge capacity exceeded.");
    constexpr std::array skills{GameAction::SkillQ, GameAction::SkillW, GameAction::SkillE, GameAction::SkillR};
    input.edges[input.edge_count++] = {static_cast<Sequence>(0xF0000000ull + frame.target_tick),
        skills[((frame.target_tick - 180) / 90) % skills.size()], EdgeKind::Pressed};
    frame.ordered_edges = input.edges.first(input.edge_count);
    return Result::Success();
}

Result SimulationThreadDiagnostics::DriveSkillRotation(GameSimulation &simulation, TickInput &input)
{
    constexpr Tick warmup_ticks = 480, cast_ticks = 60;
    constexpr Tick full_charge_ticks = 55;
    constexpr double golden_angle = 2.39996322972865332;
    auto &frame = input.frame;
    if (frame.target_tick < warmup_ticks) return Result::Success();
    const auto cast = (frame.target_tick - warmup_ticks) / cast_ticks;
    const auto cast_tick = (frame.target_tick - warmup_ticks) % cast_ticks;
    const auto skill = static_cast<SkillKind>(1 + cast % kActiveSkillCount);
    const auto slot = static_cast<std::uint32_t>(cast % kPlayerSkillSlotCount);
    const auto player = simulation.GetSessionProbe().player_position;
    const auto angle = static_cast<double>(cast) * golden_angle;
    frame.held.aim_world = {player.x + static_cast<float>(std::cos(angle) * 6.0), 0,
                            player.y + static_cast<float>(std::sin(angle) * 6.0)};
    const bool press = cast_tick == 0;
    if (!press && !(skill == SkillKind::ChargedShot && cast_tick == full_charge_ticks)) return Result::Success();
    if (input.edge_count == input.edges.size())
        return Result::Failure(ErrorCode::InvalidState, "hs_runtime", "Diagnostic input edge capacity exceeded.");
    if (press)
        if (auto ready = Apply(simulation, {DebugCommandKind::ReadySkill, static_cast<std::uint64_t>(skill), slot});
            !ready)
            return ready;
    constexpr std::array actions{GameAction::SkillQ, GameAction::SkillW, GameAction::SkillE, GameAction::SkillR};
    input.edges[input.edge_count++] = {static_cast<Sequence>(0xF0000000ull + frame.target_tick), actions[slot],
                                       press ? EdgeKind::Pressed : EdgeKind::Released};
    frame.ordered_edges = input.edges.first(input.edge_count);
    return Result::Success();
}

Result SimulationThreadDiagnostics::BeforeTick(GameSimulation &simulation, TickInput input)
{
    const auto &config = context_.config;
    if (context_.replaying)
    {
        if (replay_frame_index_ >= context_.replay.frames.size())
        {
            context_.control.request_stop();
            return Result::Success();
        }
        input.frame = context_.replay.frames[replay_frame_index_].View();
    }
    else if (captured_skill_ != SkillKind::Count)
        HoldCapturedSkill(input);
    if (config.diagnostic_enemy_count)
        if (auto driven = config.diagnostic_skill_rotation ? DriveSkillRotation(simulation, input)
                                                           : DriveEnemyFixture(simulation, input); !driven)
            return driven;

    const auto target_tick = input.frame.target_tick;
    const auto &timeline = config.timeline_actions;
    if (next_timeline_action_ < timeline.size() && timeline[next_timeline_action_].target_tick < target_tick)
        return Result::Failure(ErrorCode::InvalidState, "hs_runtime", "Timeline action missed its target tick.");
    while (next_timeline_action_ < timeline.size() && timeline[next_timeline_action_].target_tick == target_tick)
    {
        const auto &scheduled = timeline[next_timeline_action_++];
        if (auto applied = Apply(simulation, {static_cast<DebugCommandKind>(scheduled.kind), scheduled.value,
                                              scheduled.secondary, scheduled.position}); !applied)
            return applied;
    }
    if (config.boss_phase2_capture && config.smoke && !context_.replaying && target_tick == 10)
        if (auto damaged = Apply(simulation, {DebugCommandKind::DamageFinalBoss, 2250}); !damaged) return damaged;

    DebugCommand command;
    while (context_.channels.debug_commands.TryPop(command))
        if (auto applied = Apply(simulation, command); !applied) return applied;
    if (cost_file_.is_open()) cost_.begin_qpc = ReadDiagnosticQpc();
    return Result::Success();
}

Result SimulationThreadDiagnostics::AfterTick(GameSimulation &simulation)
{
    if (!cost_file_.is_open()) return RefillEnemies(simulation);
    cost_.simulated_qpc = ReadDiagnosticQpc();
    const auto signals = simulation.PendingDomainSignals();
    const auto used = std::ranges::find(signals, DomainSignalKind::AbilityUsed, &DomainSignal::kind);
    cost_.cast = used == signals.end() ? SkillKind::Count : static_cast<SkillKind>(used->context);
    cost_.signals = static_cast<std::uint32_t>(signals.size());
    auto refilled = RefillEnemies(simulation);
    cost_.probe = simulation.GetSessionProbe();
    cost_.refilled_qpc = ReadDiagnosticQpc();
    return refilled;
}

void SimulationThreadDiagnostics::NotifyCompleted()
{
    if (cost_file_.is_open())
        cost_file_ << std::format("{},{},{},{},{},{},{},{},{},{},{},{},{}\n", cost_.probe.tick, cost_.begin_qpc,
            cost_.simulated_qpc, cost_.refilled_qpc, ReadDiagnosticQpc(), cost_.probe.normal_enemy_count,
            cost_.spawned, cost_.probe.kills, cost_.probe.player_projectile_count, cost_.probe.enemy_projectile_count,
            cost_.probe.pickup_count, cost_.signals, static_cast<unsigned>(cost_.cast));
    context_.notify_smoke();
}

bool SimulationThreadDiagnostics::IsFinalSmokeTick(const TickResult &tick) const noexcept
{
    return context_.config.smoke && (tick.tick >= context_.config.maximum_ticks ||
                                     tick.phase == SessionPhase::Victory || tick.phase == SessionPhase::Defeat);
}

Result SimulationThreadDiagnostics::CheckReplay(const TickResult &tick)
{
    if (!context_.replaying) return Result::Success();
    const auto expected = context_.replay.frames[replay_frame_index_++].expected_checksum;
    if (context_.config.replay_compare || tick.checksum == expected) return Result::Success();
    return Result::Failure(ErrorCode::InvalidState, "hs_playtest",
                           std::format("Replay checksum mismatch at tick {}.", tick.tick));
}

Result SimulationThreadDiagnostics::RecordTick(const InputFrame &input, const TickResult &tick,
                                               const SessionProbe &probe, const GameSimulation &simulation,
                                               std::uint64_t session_id)
{
    if (!context_.config.record_playtest) return Result::Success();
    return context_.playtest_recorder.Record(input, tick.checksum, probe, simulation.GetBalanceTelemetry(),
                                             recorded_events_, session_id);
}

void SimulationThreadDiagnostics::WaitForRender(Tick tick) const
{
    std::unique_lock lock(context_.smoke_mutex);
    context_.smoke_cv.wait(lock, [&] {
        return context_.rendered_tick.load(std::memory_order_acquire) >= tick ||
               context_.channels.stop_requested.load(std::memory_order_acquire);
    });
}

}
