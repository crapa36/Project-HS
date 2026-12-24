#include "gameplay_test_support.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <string_view>
#include <vector>

namespace gameplay_test
{

namespace
{

constexpr hs::Tick kTicksPerMinute = 60 * 60;

}


void TestLevelUpSelectionInputGuard()
{
    hs::GameSimulation simulation;
    Check(simulation.Initialize({84}, QuietGameData()).Succeeded(),
          "selection input guard initialize");
    Debug(simulation, hs::DebugCommandKind::GrantExperience, 20);
    hs::HeldInputState held;
    held.basic_attack_held = true;
    held.cursor_normalized = NormalizedCursor(500.0f, 400.0f);
    (void)Tick(simulation, held);
    Check(simulation.GetObservation().phase == hs::SessionPhase::CardSelection,
          "level up opens card selection");

    hs::Sequence sequence{};
    (void)TickEdge(simulation, hs::GameAction::BasicAttack, hs::EdgeKind::Pressed,
                   sequence, held);
    Check(simulation.GetObservation().phase == hs::SessionPhase::CardSelection,
          "held combat click cannot select a level card");

    held.basic_attack_held = false;
    for (std::uint32_t frame = 0; frame < 12; ++frame) (void)Tick(simulation, held);
    held.basic_attack_held = true;
    (void)TickEdge(simulation, hs::GameAction::BasicAttack, hs::EdgeKind::Pressed,
                   sequence, held);
    Check(simulation.GetObservation().phase == hs::SessionPhase::StatAllocation,
          "released deliberate click selects a level card");

    (void)TickEdge(simulation, hs::GameAction::BasicAttack, hs::EdgeKind::Pressed,
                   sequence, held);
    Check(simulation.GetObservation().phase == hs::SessionPhase::StatAllocation &&
              simulation.GetObservation().pending_stat_points == 1,
          "card click cannot spill into stat allocation");
    held.basic_attack_held = false;
    for (std::uint32_t frame = 0; frame < 12; ++frame) (void)Tick(simulation, held);
    held.basic_attack_held = true;
    (void)TickEdge(simulation, hs::GameAction::BasicAttack, hs::EdgeKind::Pressed,
                   sequence, held);
    Check(simulation.GetObservation().phase == hs::SessionPhase::Playing &&
              simulation.GetObservation().pending_stat_points == 0,
          "released deliberate click assigns a stat");
    Check(simulation.Shutdown().Succeeded(), "selection input guard shutdown");
}

void TestMagnetPickupCollectsAllExperience()
{
    auto data = QuietGameData();
    data.arena_obstacle_count = 0;
    data.enemies[0].health = 1;
    data.growth.utility_pickup_base_chance = 1.0f;
    data.growth.utility_pickup_miss_increment = 0.0f;
    data.growth.magnet_pickup_chance_multiplier = 1.0f;
    data.relic_drop.healing_pickup_probability = 1.0f;
    data.relic_drop.healing_pickup_interval_ticks = 0;
    data.growth.magnet_pickup_interval_ticks = 0;

    hs::GameSimulation simulation;
    Check(simulation.Initialize({22}, data).Succeeded(), "magnet pickup initialize");

    hs::HeldInputState held;
    held.basic_attack_held = true;
    held.aim_world = {-20.0f, 0.0f, 0.0f};
    Debug(simulation, hs::DebugCommandKind::SpawnEnemy, 0, 0, {-17.0f, 0.0f});
    for (std::uint32_t tick = 0; tick < 180 && simulation.GetObservation().kills < 1; ++tick)
        (void)Tick(simulation, held);

    held.basic_attack_held = false;
    held.move_held = true;
    held.move_target_world = {40.0f, 0.0f, 0.0f};
    for (std::uint32_t tick = 0;
         tick < 600 && simulation.GetObservation().player_position.x < 39.0f; ++tick)
        (void)Tick(simulation, held);

    held.move_held = false;
    held.basic_attack_held = true;
    held.aim_world = {60.0f, 0.0f, 0.0f};
    Debug(simulation, hs::DebugCommandKind::SpawnEnemy, 0, 0, {50.0f, 0.0f});
    for (std::uint32_t tick = 0; tick < 180 && simulation.GetObservation().kills < 2; ++tick)
        (void)Tick(simulation, held);
    Check(simulation.GetObservation().pickup_count == 6,
          "two kills independently drop experience, heal, and magnet pickups");
    {
        const auto read = simulation.BorrowTickReadView();
        std::vector<hs::PickupView> dropped;
        for (const auto &pickup : read.View().pickups) dropped.push_back(pickup);
        bool apart = dropped.size() == 6;
        for (std::size_t a = 0; a < dropped.size(); ++a)
            for (std::size_t b = a + 1; b < dropped.size(); ++b)
                apart = apart && std::hypot(dropped[a].position.x - dropped[b].position.x,
                                            dropped[a].position.y - dropped[b].position.y) > 0.6f;
        Check(apart, "pickups dropped by one enemy land apart");
    }
    held.basic_attack_held = false;
    held.move_held = true;
    held.move_target_world = {50.0f, 0.0f, 0.0f};
    for (std::uint32_t tick = 0; tick < 600 && simulation.GetObservation().experience < 2; ++tick)
        (void)Tick(simulation, held);
    Check(simulation.GetObservation().experience == 2,
          "magnet-attracted experience keeps tracking beyond the old three-second window");
    Check(simulation.GetObservation().pickup_count == 2,
          "magnet pull leaves unrelated distant utility pickups on the field");
    Check(simulation.Shutdown().Succeeded(), "magnet pickup shutdown");
}

void TestTimedBossEventsAndSpawnStop()
{
    hs::GameSimulation simulation;
    Check(simulation.Initialize({51}, DefaultSimulationRules()).Succeeded(),
          "timeline initialize");

    Debug(simulation, hs::DebugCommandKind::SetGrowthTick, 5 * kTicksPerMinute - 2);
    (void)Tick(simulation);
    Check(simulation.GetObservation().boss_count == 0, "5-minute pre-boundary");
    (void)Tick(simulation);
    Check(simulation.GetObservation().boss_count == 0 &&
              HasVfx(simulation, hs::DomainSignalKind::BossSpawnWarning),
          "5-minute boss warning");
    for (std::uint32_t tick = 0; tick < 89; ++tick) (void)Tick(simulation);
    Check(simulation.GetObservation().boss_count == 0, "5-minute warning window");
    (void)Tick(simulation);
    Check(simulation.GetObservation().boss_count == 1, "5-minute boss event");

    Debug(simulation, hs::DebugCommandKind::SetGrowthTick, 10 * kTicksPerMinute - 2);
    (void)Tick(simulation);
    Check(simulation.GetObservation().boss_count == 1, "10-minute pre-boundary");
    (void)Tick(simulation);
    Check(simulation.GetObservation().boss_count == 1 &&
              HasVfx(simulation, hs::DomainSignalKind::BossSpawnWarning),
          "10-minute boss warning");
    for (std::uint32_t tick = 0; tick < 89; ++tick) (void)Tick(simulation);
    Check(simulation.GetObservation().boss_count == 1, "10-minute warning window");
    (void)Tick(simulation);
    Check(simulation.GetObservation().boss_count == 2, "10-minute boss event");

    Debug(simulation, hs::DebugCommandKind::SetGrowthTick, 15 * kTicksPerMinute - 2);
    (void)Tick(simulation);
    Check(!simulation.GetObservation().final_boss_spawned, "15-minute pre-boundary");
    (void)Tick(simulation);
    Check(simulation.GetObservation().final_boss_spawned &&
              simulation.GetObservation().boss_count == 2 &&
              HasVfx(simulation, hs::DomainSignalKind::BossSpawnWarning),
          "15-minute final boss warning");
    for (std::uint32_t tick = 0; tick < 89; ++tick) (void)Tick(simulation);
    Check(simulation.GetObservation().boss_count == 2, "15-minute warning window");
    (void)Tick(simulation);
    const auto final_spawn = simulation.GetObservation();
    Check(final_spawn.final_boss_spawned && final_spawn.boss_count == 3 &&
              std::ranges::any_of(
                  simulation.PendingDomainSignals(), [](const hs::DomainSignal &signal) {
                      return signal.kind == hs::DomainSignalKind::BossSpawned &&
                             signal.context ==
                                 static_cast<std::uint8_t>(hs::BossKind::Final);
                  }),
          "15-minute final boss event");

    const auto normal_count = final_spawn.normal_enemy_count;
    for (std::uint32_t tick = 0; tick < 10; ++tick)
    {
        (void)Tick(simulation);
    }
    const auto after_final = simulation.GetObservation();
    Check(after_final.phase == hs::SessionPhase::Playing &&
              after_final.normal_enemy_count == normal_count &&
              after_final.boss_count == 3,
          "final boss stops new normal enemy spawns");
    Check(after_final.growth_ticks == 15 * kTicksPerMinute &&
              after_final.boss_fight_ticks == 100,
          "final boss switches growth clock to boss clock");
    Check(simulation.Shutdown().Succeeded(), "timeline shutdown");
}

void TestBossWarningExecutionAndPhaseCancellation()
{
    hs::GameSimulation simulation;
    Check(simulation.Initialize({53}, QuietGameData()).Succeeded(),
          "boss warning initialize");
    Debug(simulation, hs::DebugCommandKind::SpawnBoss,
          static_cast<std::uint64_t>(hs::BossKind::FiveMinute));

    for (std::uint32_t attempt = 0;
         attempt < 100 && simulation.GetObservation().boss_warning_count == 0; ++attempt)
    {
        (void)Tick(simulation);
    }
    const auto warning = simulation.GetObservation();
    Check(warning.boss_warning_count > 0 && warning.boss_dashing_count == 0 &&
              warning.enemy_projectile_count == 0 && warning.enemy_area_count == 0,
          "boss attack is warned before it becomes damaging");

    bool executed{};
    for (std::uint32_t attempt = 0; attempt < 70; ++attempt)
    {
        (void)Tick(simulation);
        const auto probe = simulation.GetObservation();
        if (probe.boss_dashing_count > 0 || probe.enemy_projectile_count > 0 ||
            probe.enemy_area_count > 0)
        {
            executed = true;
            break;
        }
    }
    Check(executed, "warned boss attack executes after its delay");
    Check(simulation.Shutdown().Succeeded(), "boss warning shutdown");

    const auto dash_path = [](const hs::ArenaObstacle2D *rock) {
        auto data = QuietGameData();
        data.arena_obstacle_count = rock ? 1 : 0;
        if (rock) data.arena_obstacles[0] = *rock;
        hs::GameSimulation dash;
        Check(dash.Initialize({53}, data).Succeeded(), "boss dash initialize");
        Debug(dash, hs::DebugCommandKind::SpawnBoss, static_cast<std::uint64_t>(hs::BossKind::FiveMinute));
        std::vector<hs::Float2> path;
        for (std::uint32_t attempt = 0; attempt < 2'000; ++attempt)
        {
            (void)Tick(dash);
            if (dash.GetObservation().boss_dashing_count == 0)
            {
                if (!path.empty()) break;
                continue;
            }
            const auto read = dash.BorrowTickReadView();
            path.push_back(read.View().enemies.begin()->position);
        }
        Check(dash.Shutdown().Succeeded(), "boss dash shutdown");
        return path;
    };
    const auto clear_path = dash_path(nullptr);
    Check(clear_path.size() > 2, "boss dashes");
    const hs::ArenaObstacle2D rock{hs::ArenaObstacleKind::Rock, clear_path.back(), 0.5f};
    const auto rock_path = dash_path(&rock);
    Check(std::ranges::equal(clear_path, rock_path, [](hs::Float2 left, hs::Float2 right) {
              return left.x == right.x && left.y == right.y;
          }), "boss dash passes a rock");

    hs::GameSimulation phase_simulation;
    Check(phase_simulation.Initialize({54}, QuietGameData()).Succeeded(),
          "boss phase initialize");
    Debug(phase_simulation, hs::DebugCommandKind::SpawnBoss,
          static_cast<std::uint64_t>(hs::BossKind::Final));
    for (std::uint32_t attempt = 0;
         attempt < 100 && phase_simulation.GetObservation().boss_warning_count == 0; ++attempt)
    {
        (void)Tick(phase_simulation);
    }
    Check(phase_simulation.GetObservation().boss_warning_count > 0,
          "final boss warning queued before phase transition");
    Debug(phase_simulation, hs::DebugCommandKind::DamageFinalBoss,
          static_cast<std::uint64_t>(QuietGameData().bosses[2].health / 2));
    (void)Tick(phase_simulation);
    const auto phase_two = phase_simulation.GetObservation();
    Check(phase_two.final_boss_phase_two && phase_two.boss_warning_count == 0 &&
              phase_two.boss_dashing_count == 0 &&
              phase_two.enemy_projectile_count == 0 &&
              phase_two.enemy_area_count == 0,
          "phase transition cancels queued and active boss attacks");
    Check(phase_simulation.Shutdown().Succeeded(), "boss phase shutdown");
}

void TestRerollExcludesDisplayedCards()
{
    hs::GameSimulation simulation;
    Check(simulation.Initialize({73}, QuietGameData()).Succeeded(), "reroll initialize");
    Debug(simulation, hs::DebugCommandKind::GrantExperience, 20);
    (void)Tick(simulation);
    const auto before = simulation.GetObservation();
    Check(before.phase == hs::SessionPhase::CardSelection && before.card_count == 3,
          "level cards displayed");
    Check(std::ranges::none_of(before.cards, [](const hs::CardView &card) {
              return card.kind == hs::CardKind::BonusStatPoint;
          }), "stat point fallback is absent while upgrades are available");
    Debug(simulation, hs::DebugCommandKind::Reroll);
    const auto after = simulation.GetObservation();
    Check(std::ranges::none_of(after.cards, [](const hs::CardView &card) {
              return card.kind == hs::CardKind::BonusStatPoint;
          }), "reroll does not mix stat point fallback into upgrade candidates");
    for (std::size_t left = 0; left < before.card_count; ++left)
    {
        for (std::size_t right = 0; right < after.card_count; ++right)
        {
            const auto &a = before.cards[left];
            const auto &b = after.cards[right];
            Check(a.kind != b.kind || a.subject != b.subject || a.upgrade != b.upgrade,
                  "reroll excludes displayed candidates when pool is sufficient");
        }
    }
    Check(after.level_rerolls_remaining == 2, "level reroll consumes level count");
    Check(after.relic_rerolls_remaining == 3, "level reroll preserves relic count");
    Check(simulation.Shutdown().Succeeded(), "reroll shutdown");
}

void RunGameplayProgressionTests()
{
    TestLevelUpSelectionInputGuard();
    TestMagnetPickupCollectsAllExperience();
    TestTimedBossEventsAndSpawnStop();
    TestBossWarningExecutionAndPhaseCancellation();
    TestRerollExcludesDisplayedCards();
}

}
