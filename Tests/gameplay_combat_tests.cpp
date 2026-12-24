#include "gameplay_test_support.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace gameplay_test
{

void TestSkillMovementPauseAndResume();
void TestChargedShotCancelsForLevelSelection();

void TestEnemyLookupAcrossCleanupAndSpawn()
{
    auto data = QuietGameData();
    data.enemies[0].health = 1;
    data.enemies[0].move_speed = 0.0f;
    hs::GameSimulation simulation;
    Check(simulation.Initialize({143}, data).Succeeded(), "enemy lookup initialize");
    Debug(simulation, hs::DebugCommandKind::SpawnEnemy, 0, 0, {5.0f, 10.0f});
    Debug(simulation, hs::DebugCommandKind::SpawnEnemy, 0, 0, {5.0f, 0.0f});
    Debug(simulation, hs::DebugCommandKind::SpawnEnemy, 0, 0, {5.0f, -10.0f});
    const auto enemy_range = [](const hs::TickReadView &view) {
        hs::EntityId first_id{}, last_id{};
        bool any{};
        for (const auto &enemy : view.enemies)
        {
            if (!any) { first_id = enemy.id; any = true; }
            last_id = enemy.id;
        }
        return std::pair{first_id, last_id};
    };
    hs::EntityId first{}, last{};
    {
        const auto read = simulation.BorrowTickReadView();
        const auto pair = enemy_range(read.View());
        first = pair.first;
        last = pair.second;
    }
    const auto attack = [&] {
        hs::HeldInputState held;
        held.aim_world = {20.0f, 0.0f, 0.0f};
        held.basic_attack_held = true;
        (void)Tick(simulation, held);
        held.basic_attack_held = false;
        for (unsigned tick = 0; tick < 90; ++tick) (void)Tick(simulation, held);
        const auto read = simulation.BorrowTickReadView();
        const auto [cur_first, cur_last] = enemy_range(read.View());
        Check(read.View().enemies.size() == 2 &&
                    cur_first.value == first.value &&
                    cur_last.value == last.value,
              "target lookup preserves surviving IDs across middle removal and respawn");
    };
    attack();
    Debug(simulation, hs::DebugCommandKind::SpawnEnemy, 0, 0, {5.0f, 0.0f});
    attack();
    Debug(simulation, hs::DebugCommandKind::StartSession);
    Debug(simulation, hs::DebugCommandKind::SpawnEnemy, 0, 0, {5.0f, 0.0f});
    {
        const auto read = simulation.BorrowTickReadView();
        Check(read.View().enemies.size() == 1 &&
                  (*read.View().enemies.begin()).id.value > last.value,
              "session reset clears actors without invalidating ID ordering");
    }
    Check(simulation.Shutdown().Succeeded(), "enemy lookup shutdown");
}

void TestBasicAttackSkillCancellationAndBufferRules()
{
    {
        hs::GameSimulation simulation;
        Check(simulation.Initialize({0xCA11u}, QuietGameData()).Succeeded(), "cast cancellation initialize");
        Debug(simulation, hs::DebugCommandKind::GrantSkill, static_cast<std::uint64_t>(hs::SkillKind::PiercingShot));
        hs::HeldInputState held; held.aim_world = {20.0f, 0.0f, 0.0f}; held.basic_attack_held = true;
        (void)Tick(simulation, held);
        hs::Sequence sequence{};
        (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Pressed, sequence, held);
        held.basic_attack_held = false;
        bool basic_emitted{}, skill_emitted{};
        for (std::uint32_t i = 0; i < 30; ++i)
        {
            (void)Tick(simulation, held);
            const auto read = simulation.BorrowTickReadView();
            for (const auto &projectile : read.View().projectiles)
            {
                basic_emitted |= projectile.skill == hs::SkillKind::BasicAttack;
                skill_emitted |= projectile.skill == hs::SkillKind::PiercingShot;
            }
        }
        Check(!basic_emitted && skill_emitted,
              "successful skill cancels only the pending basic release");
        Check(simulation.Shutdown().Succeeded(), "cast cancellation shutdown");
    }
    {
        hs::GameSimulation simulation;
        Check(simulation.Initialize({0xCA12u}, QuietGameData()).Succeeded(), "failed skill preservation initialize");
        hs::HeldInputState held; held.aim_world = {20.0f, 0.0f, 0.0f}; held.basic_attack_held = true;
        (void)Tick(simulation, held);
        hs::Sequence sequence{};
        (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Pressed, sequence, held);
        held.basic_attack_held = false;
        bool basic_emitted{};
        for (std::uint32_t i = 0; i < 30; ++i)
        {
            (void)Tick(simulation, held);
            const auto read = simulation.BorrowTickReadView();
            for (const auto &projectile : read.View().projectiles)
                basic_emitted |= projectile.skill == hs::SkillKind::BasicAttack;
        }
        Check(basic_emitted, "failed skill leaves pending basic release intact");
        Check(simulation.Shutdown().Succeeded(), "failed skill preservation shutdown");
    }
    {
        hs::GameSimulation simulation;
        Check(simulation.Initialize({0xCA13u}, QuietGameData()).Succeeded(), "tap buffer initialize");
        Debug(simulation, hs::DebugCommandKind::GrantSkill, static_cast<std::uint64_t>(hs::SkillKind::PiercingShot));
        hs::HeldInputState held; held.aim_world = {20.0f, 0.0f, 0.0f};
        hs::Sequence sequence{};
        (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Pressed, sequence, held);
        (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Released, sequence, held);
        while (simulation.GetObservation().cooldown_ticks[0] > 9) (void)Tick(simulation, held);
        (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Pressed, sequence, held);
        (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Released, sequence, held);
        bool recast{};
        for (std::uint32_t i = 0; i < 12; ++i) { (void)Tick(simulation, held); recast |= simulation.GetObservation().cooldown_ticks[0] > 9; }
        Check(recast, "tap release preserves buffered skill intent until recovery");
        Check(simulation.Shutdown().Succeeded(), "tap buffer shutdown");
    }
}

void TestAttacksPassTerrain()
{
    const auto player_damage = [](bool wall) {
        auto data = QuietGameData();
        data.arena_obstacle_count = wall ? 1 : 0;
        data.arena_obstacles[0] = {hs::ArenaObstacleKind::Rock, {5.0f, 0.0f}, 1.0f};
        data.enemies[0].health = 1000;
        data.enemies[0].move_speed = 0.0f;
        hs::GameSimulation simulation;
        Check(simulation.Initialize({0x0B51u}, data).Succeeded(), "player terrain initialize");
        Debug(simulation, hs::DebugCommandKind::SpawnEnemy, 0, 0, {8.0f, 0.0f});
        hs::HeldInputState held; held.aim_world = {20, 0, 0}; held.basic_attack_held = true;
        (void)Tick(simulation, held); held.basic_attack_held = false;
        for (int i = 0; i < 80; ++i) (void)Tick(simulation, held);
        const auto damage = simulation.GetObservation().damage_by_skill[0];
        Check(simulation.Shutdown().Succeeded(), "player terrain shutdown");
        return damage;
    };
    const auto clear_damage = player_damage(false);
    Check(clear_damage > 0 && player_damage(true) == clear_damage, "player arrow passes a rock");
    const auto incoming_damage = [](hs::EnemyKind kind, bool wall) {
        auto data = QuietGameData();
        data.arena_obstacle_count = wall ? 1 : 0;
        data.arena_obstacles[0] = {hs::ArenaObstacleKind::Tree, {2.5f, 0.0f}, 0.5f};
        auto &enemy = data.enemies[static_cast<std::size_t>(kind)];
        enemy.move_speed = 0.0f;
        enemy.attack_range = 7.0f;
        enemy.projectile_range = 20.0f;
        hs::GameSimulation simulation;
        Check(simulation.Initialize({0x0B52u}, data).Succeeded(), "enemy terrain initialize");
        Debug(simulation, hs::DebugCommandKind::SpawnEnemy, static_cast<std::uint64_t>(kind), 0, {5, 0});
        const auto health = simulation.GetObservation().health;
        for (int i = 0; i < 180; ++i) (void)Tick(simulation);
        const auto damage = health - simulation.GetObservation().health;
        Check(simulation.Shutdown().Succeeded(), "enemy terrain shutdown");
        return damage;
    };
    for (const auto kind : {hs::EnemyKind::Melee, hs::EnemyKind::Ranged})
    {
        const auto clear = incoming_damage(kind, false);
        Check(clear > 0 && incoming_damage(kind, true) == clear, "enemy attack passes a tree");
    }
}

void TestRedirectedArrowUsesRemainingTick()
{
    std::array<hs::GameplayChecksum, 2> checksums{};
    for (const auto repeat : {false, true})
    for (const bool returning : {false, true})
    {
        auto data = QuietGameData();
        data.enemies[0].health = 1000;
        data.enemies[0].move_speed = 0;
        data.enemies[0].damage = 0;
        hs::GameSimulation simulation;
        Check(simulation.Initialize({0xC05u}, data).Succeeded(), "redirected arrow initialize");
        Debug(simulation, hs::DebugCommandKind::GrantSkill,
              static_cast<std::uint64_t>(hs::SkillKind::RicochetArrow));
        Debug(simulation, hs::DebugCommandKind::GrantUpgrade,
              static_cast<std::uint64_t>(hs::SkillKind::RicochetArrow), returning ? 0 : 1);
        hs::HeldInputState held; held.aim_world = {20, 0, 0};
        hs::Sequence sequence{};
        (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Pressed, sequence, held);
        hs::ProjectileReadValue before;
        for (int i = 0; i < 30 && before.id.value == 0; ++i)
        {
            {
                const auto read = simulation.BorrowTickReadView();
                if (!read.View().projectiles.empty()) before = *read.View().projectiles.begin();
            }
            if (before.id.value == 0) (void)Tick(simulation, held);
        }
        Check(before.id.value != 0 && std::abs(before.position.x - 28.0f / 60.0f) < 0.0001f,
              "fixture launches one unhomed authored-speed arrow");
        Debug(simulation, hs::DebugCommandKind::SpawnEnemy, 0, 0, {0.7f, 1.069f});
        if (!returning)
            Debug(simulation, hs::DebugCommandKind::SpawnEnemy, 0, 0, {-1.3f, 2});
        const auto result = Tick(simulation, held);
        {
            const auto read = simulation.BorrowTickReadView();
            const auto &view = read.View();
            const auto arrow = std::ranges::find_if(view.projectiles, [&](const auto &p) {
                return p.id.value == before.id.value;
            });
            Check(arrow != view.projectiles.end(), "redirected arrow survives its contact");
            Check(arrow->returning == returning && arrow->position.x < 0.66f,
                  "redirect uses its contact point and travels only the remaining tick");
            Check(std::abs(arrow->previous_position.x - before.position.x) < 0.0001f,
                  "render interpolation retains the real tick start");
            if (returning)
            {
                Check(std::abs(arrow->return_start_position.x - 0.6537507f) < 0.0001f &&
                          std::abs(arrow->position.y) < 0.0001f,
                      "return starts at contact and heads back toward the player");
            }
            else
            {
                Check(std::abs(arrow->position.x - 0.4583818f) < 0.0002f &&
                          std::abs(arrow->position.y - 0.1999937f) < 0.0002f,
                      "ricochet endpoint matches the contact-to-target remaining-time segment");
                const auto child = std::ranges::find_if(view.projectiles, [](const auto &p) {
                    return p.origin == hs::EffectOrigin::Derived && p.source_upgrade == 1;
                });
                Check(child != view.projectiles.end() && child->spawned_tick == result.tick &&
                          std::abs(child->position.x - 0.6537507f) < 0.0001f &&
                          child->position.x == child->previous_position.x &&
                          child->position.y == child->previous_position.y,
                      "split child starts at contact and cannot travel during its spawn tick");
            }
        }
        Check(simulation.GetObservation().damage_by_skill[5] > 0, "first enemy still receives damage");
        Check(std::ranges::count_if(simulation.PendingDomainSignals(), [&](const auto &signal) {
                  return signal.tick == result.tick && signal.kind == hs::DomainSignalKind::RicochetArrowHit;
              }) == 1, "redirect departure cannot immediately rehit the same contact");
        if (repeat) Check(checksums[returning] == result.checksum, "redirected paths replay deterministically");
        else checksums[returning] = result.checksum;
        Check(simulation.Shutdown().Succeeded(), "redirected arrow shutdown");
    }
}

void TestProjectilesHitMovingTargets()
{
    struct Case { float projectile_speed, enemy_speed; bool hit; };
    for (const auto fixture : {Case{0, 0, false}, Case{0, 720, true},
                                Case{600, 720, true}, Case{600, 0, true}})
    {
        hs::GameplayChecksum first{};
        for (int repeat = 0; repeat < 2; ++repeat)
        {
            auto data = QuietGameData();
            data.arena_obstacle_count = 0;
            data.enemies[0].health = 1000;
            data.enemies[0].move_speed = fixture.enemy_speed;
            data.enemies[0].damage = 0;
            data.enemies[0].attack_range = 0;
            data.skills[0].projectile_speed = fixture.projectile_speed;
            data.skills[5].projectile_speed = fixture.projectile_speed;
            data.skills[5].range = 100;
            hs::GameSimulation simulation;
            Check(simulation.Initialize({0xC010u}, data).Succeeded(), "moving target initialize");
            Debug(simulation, hs::DebugCommandKind::GrantSkill,
                  static_cast<std::uint64_t>(hs::SkillKind::RicochetArrow));
            hs::HeldInputState held; held.aim_world = {40, 0, 0};
            hs::Sequence sequence{};
            (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Pressed, sequence, held);
            hs::ProjectileReadValue before;
            for (int i = 0; i < 30 && before.id.value == 0; ++i)
            {
                {
                    const auto read = simulation.BorrowTickReadView();
                    if (!read.View().projectiles.empty()) before = *read.View().projectiles.begin();
                }
                if (before.id.value == 0) (void)Tick(simulation, held);
            }
            Check(before.id.value != 0, "moving target fixture launches an original arrow");
            Debug(simulation, hs::DebugCommandKind::SpawnEnemy, 0, 0,
                  {before.position.x + 6, fixture.projectile_speed > 0 ? .6f : 0});
            const auto result = Tick(simulation, held);
            {
                const auto read = simulation.BorrowTickReadView();
                const auto &enemies = read.View().enemies;
                Check(enemies.size() == 1 && ((*enemies.begin()).health < 1000) == fixture.hit,
                      "moving target sweep catches intermediate contacts and preserves static controls");
                if (fixture.enemy_speed > 0)
                    Check((*enemies.begin()).position.x < before.position.x - 4,
                          "crossing fixture ends outside the projectile's final-center broadphase cells");
            }
            if (repeat) Check(first == result.checksum, "moving target collision replay is deterministic");
            else first = result.checksum;
            Check(simulation.Shutdown().Succeeded(), "moving target shutdown");
        }
    }
}

void TestSelfDestructFuse()
{
    struct Outcome { bool exploded, moved_again; std::int32_t damage; };
    const auto run = [](int ticks_before_leaving) {
        auto data = QuietGameData();
        data.arena_obstacle_count = 0;
        data.stats.base_movement_speed_mps = 60;
        auto &enemy = data.enemies[static_cast<std::size_t>(hs::EnemyKind::Suicide)];
        enemy.health = 100000;
        hs::GameSimulation simulation;
        Check(simulation.Initialize({0xF05Eu}, data).Succeeded(), "self destruct initialize");
        Debug(simulation, hs::DebugCommandKind::SpawnEnemy, static_cast<std::uint64_t>(hs::EnemyKind::Suicide), 0, {1.5f, 0});
        const auto health = simulation.GetObservation().health;
        Outcome outcome{};
        int fuse = 0;
        bool lit = false;
        for (int i = 0; i < 240 && !outcome.exploded; ++i)
        {
            hs::HeldInputState held;
            held.move_held = lit && fuse >= ticks_before_leaving;
            held.move_target_world = {-30, 0, 0};
            (void)Tick(simulation, held);
            const auto read = simulation.BorrowTickReadView();
            const auto &enemies = read.View().enemies;
            const auto found = std::ranges::find(enemies, hs::EnemyKind::Suicide, &hs::EnemyView::kind);
            if (found == enemies.end() || found->dead) { outcome.exploded = true; break; }
            if (found->attacking) { lit = true; ++fuse; }
            else if (lit && (found->velocity.x != 0 || found->velocity.y != 0)) { outcome.moved_again = true; break; }
        }
        outcome.damage = health - simulation.GetObservation().health;
        Check(simulation.Shutdown().Succeeded(), "self destruct shutdown");
        return outcome;
    };
    const auto stayed = run(1000), fled = run(5), late = run(30);
    Check(stayed.exploded && stayed.damage > 0, "a completed fuse hurts a player inside the blast");
    Check(!fled.exploded && fled.moved_again && fled.damage == 0, "leaving early burns the fuse back and the chase resumes");
    Check(late.exploded && late.damage == 0, "a committed fuse detonates after the player has left");
}

void TestMovingPlayerHitsStationaryEnemyProjectile()
{
    auto data = QuietGameData();
    data.arena_obstacle_count = 0;
    data.stats.base_movement_speed_mps = 720;
    data.enemies[1].move_speed = 0;
    data.enemies[1].projectile_speed = 0;
    data.enemies[1].attack_range = 10;
    data.enemies[1].damage = 5;
    hs::GameSimulation simulation;
    Check(simulation.Initialize({0xC011u}, data).Succeeded(), "moving player collision initialize");
    Debug(simulation, hs::DebugCommandKind::SpawnEnemy,
          static_cast<std::uint64_t>(hs::EnemyKind::Ranged), 0, {6, 0});
    hs::ProjectileReadValue incoming;
    for (int i = 0; i < 120 && incoming.id.value == 0; ++i)
    {
        (void)Tick(simulation);
        const auto read = simulation.BorrowTickReadView();
        const auto found = std::ranges::find_if(read.View().projectiles,
            [](const auto &projectile) { return !projectile.player_owned; });
        if (found != read.View().projectiles.end()) incoming = *found;
    }
    Check(incoming.id.value != 0 && std::abs(incoming.position.x - 6) < .001f,
          "moving player fixture creates a real stationary ranged projectile");
    const auto health = simulation.GetObservation().health;
    hs::HeldInputState held; held.move_held = true; held.move_target_world = {20, 0, 0};
    (void)Tick(simulation, held);
    Check(simulation.GetObservation().player_position.x > incoming.position.x + 2 &&
              simulation.GetObservation().health < health,
          "enemy projectile hits a player crossing during the tick rather than only its endpoint");
    Check(simulation.Shutdown().Succeeded(), "moving player collision shutdown");
}

void TestRicochetClipsMovingTargetTime()
{
    auto data = QuietGameData();
    data.arena_obstacle_count = 0;
    for (const auto kind : {hs::EnemyKind::Melee, hs::EnemyKind::Ranged})
    {
        auto &enemy = data.enemies[static_cast<std::size_t>(kind)];
        enemy.health = 1000;
        enemy.move_speed = 0;
        enemy.damage = 0;
        enemy.attack_range = 0;
        enemy.collision_radius = .1f;
    }
    data.enemies[1].move_speed = 120;
    auto &skill = data.skills[5];
    skill.projectile_speed = 600;
    skill.collision_radius = .1f;
    skill.range = 100;
    skill.pierce_count = 1;
    hs::GameSimulation simulation;
    Check(simulation.Initialize({0xC012u}, data).Succeeded(), "moving ricochet initialize");
    Debug(simulation, hs::DebugCommandKind::GrantSkill,
          static_cast<std::uint64_t>(hs::SkillKind::RicochetArrow));
    hs::HeldInputState held; held.aim_world = {40, 0, 0};
    hs::Sequence sequence{};
    (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Pressed, sequence, held);
    hs::ProjectileReadValue before;
    for (int i = 0; i < 30 && before.id.value == 0; ++i)
    {
        {
            const auto read = simulation.BorrowTickReadView();
            if (!read.View().projectiles.empty()) before = *read.View().projectiles.begin();
        }
        if (before.id.value == 0) (void)Tick(simulation, held);
    }
    Check(before.id.value != 0 && std::abs(before.position.x - 10) < .001f,
          "moving ricochet fixture launches one ten-metre step");
    Debug(simulation, hs::DebugCommandKind::SpawnEnemy, 0, 0, {14, 0});
    Debug(simulation, hs::DebugCommandKind::SpawnEnemy, 1, 0, {11, 1.5f});
    const auto result = Tick(simulation, held);
    {
        const auto read = simulation.BorrowTickReadView();
        Check(read.View().enemies.size() == 2 &&
                  std::ranges::all_of(read.View().enemies, [](const auto &enemy) { return enemy.health < 1000; }),
              "ricochet tests the moving target only during the remaining global tick interval");
    }
    Check(std::ranges::count_if(simulation.PendingDomainSignals(), [&](const auto &signal) {
              return signal.tick == result.tick && signal.kind == hs::DomainSignalKind::RicochetArrowHit;
          }) == 2, "moving ricochet hits each target once in the same tick");
    Check(simulation.Shutdown().Succeeded(), "moving ricochet shutdown");
}

void TestZeroTimeRicochetsAreBounded()
{
    auto data = QuietGameData();
    data.arena_obstacle_count = 0;
    data.enemies[0].health = 10000;
    data.enemies[0].move_speed = 0;
    data.enemies[0].damage = 0;
    data.skills[5].collision_radius = 100;
    data.skills[5].pierce_count = 200;
    data.skills[5].ricochet_search_radius = 32;
    hs::GameSimulation simulation;
    Check(simulation.Initialize({0xC052u}, data).Succeeded(), "zero-time ricochet initialize");
    Debug(simulation, hs::DebugCommandKind::GrantSkill,
          static_cast<std::uint64_t>(hs::SkillKind::RicochetArrow));
    for (int i = 0; i < 80; ++i)
        Debug(simulation, hs::DebugCommandKind::SpawnEnemy, 0, 0,
              {2.0f + static_cast<float>(i % 10), static_cast<float>(i / 10)});
    hs::HeldInputState held; held.aim_world = {20, 0, 0};
    hs::Sequence sequence{};
    (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Pressed, sequence, held);
    bool progressed{};
    for (int i = 0; i < 30 && !progressed; ++i)
    {
        (void)Tick(simulation, held);
        const auto read = simulation.BorrowTickReadView();
        const auto enemies = read.View().enemies;
        const auto hits = std::ranges::count_if(enemies, [](const auto &enemy) { return enemy.health < 10000; });
        if (hits == 0) continue;
        Check(hits < 80, "zero-time chains leave remaining contacts for a later tick");
        progressed = true;
    }
    Check(progressed, "zero-time fixture reaches its first contacts");
    for (int i = 0; i < 4; ++i) (void)Tick(simulation, held);
    {
        const auto read = simulation.BorrowTickReadView();
        Check(std::ranges::all_of(read.View().enemies, [](const auto &enemy) { return enemy.health < 10000; }),
              "a bounded zero-time chain resumes and eventually visits every target");
    }
    Check(simulation.Shutdown().Succeeded(), "zero-time ricochet shutdown");
}

void TestChargeBufferAndRecovery()
{
    const auto player = [](hs::GameSimulation &simulation) {
        const auto read = simulation.BorrowTickReadView();
        return read.View().player;
    };
    {
        hs::GameSimulation simulation;
        auto data = QuietGameData(); data.arena_obstacle_count = 0;
        Check(simulation.Initialize({0xC401u}, data).Succeeded(), "charge cancel initialize");
        Debug(simulation, hs::DebugCommandKind::GrantSkill, static_cast<std::uint64_t>(hs::SkillKind::ChargedShot));
        hs::HeldInputState held; held.aim_world = {20, 0, 0}; held.basic_attack_held = true;
        (void)Tick(simulation, held); held.basic_attack_held = false;
        hs::Sequence sequence{};
        (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Pressed, sequence, held);
        Check(player(simulation).charging, "charge starts during basic windup");
        bool basic_emitted{};
        for (int i = 0; i < 30; ++i)
        {
            (void)Tick(simulation, held);
            const auto read = simulation.BorrowTickReadView();
            for (const auto &shot : read.View().projectiles)
                basic_emitted |= shot.skill == hs::SkillKind::BasicAttack;
        }
        Check(!basic_emitted, "charge cancels pending basic emission");
        (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Released, sequence, held);
        const auto recovery_end = player(simulation).active_cast_tick;
        Check(!player(simulation).charging && recovery_end > simulation.GetObservation().tick,
              "charge release retains recovery");
        held.basic_attack_held = true;
        const auto uses = simulation.GetObservation().balance.skill_uses[0];
        while (simulation.GetObservation().tick + 1 < recovery_end)
        {
            (void)Tick(simulation, held);
            Check(simulation.GetObservation().balance.skill_uses[0] == uses,
                  "held basic cannot bypass charged shot recovery");
        }
        Check(simulation.Shutdown().Succeeded(), "charge cancel shutdown");
    }
    for (const auto skill : {hs::SkillKind::PiercingShot, hs::SkillKind::ChargedShot})
    {
        hs::GameSimulation simulation;
        auto data = QuietGameData(); data.arena_obstacle_count = 0;
        Check(simulation.Initialize({0xC403u}, data).Succeeded(), "basic recovery initialize");
        Debug(simulation, hs::DebugCommandKind::GrantSkill, static_cast<std::uint64_t>(skill));
        hs::HeldInputState held; held.aim_world = {20, 0, 0}; held.basic_attack_held = true;
        (void)Tick(simulation, held); held.basic_attack_held = false;
        bool emitted{};
        for (int i = 0; i < 60 && !emitted; ++i)
        {
            (void)Tick(simulation, held);
            emitted = simulation.GetObservation().player_projectile_count != 0;
        }
        const auto recovery_end = player(simulation).basic_attack_animation_until;
        Check(emitted && simulation.GetObservation().tick + 1 < recovery_end,
              "basic emission precedes recovery boundary");
        hs::Sequence sequence{};
        (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Pressed, sequence, held);
        if (skill == hs::SkillKind::ChargedShot)
            Check(player(simulation).charging, "charge cancels basic recovery immediately");
        else
            Check(simulation.GetObservation().balance.skill_uses[static_cast<std::size_t>(skill)] == 1,
                  "instant skill cancels basic recovery immediately");
        Check(player(simulation).basic_attack_animation_until <= simulation.GetObservation().tick,
              "successful skill ends the basic animation");
        bool basic_survives{};
        {
            const auto read = simulation.BorrowTickReadView();
            for (const auto &shot : read.View().projectiles)
                basic_survives |= shot.skill == hs::SkillKind::BasicAttack;
        }
        Check(basic_survives, "recovery cancel preserves the released basic arrow");
        (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Released, sequence, held);
        held.basic_attack_held = true;
        const auto uses = simulation.GetObservation().balance.skill_uses[0];
        while (simulation.GetObservation().tick + 1 < recovery_end)
        {
            (void)Tick(simulation, held);
            Check(simulation.GetObservation().balance.skill_uses[0] == uses,
                  "skill cancel does not reset the basic attack rate limiter");
        }
        Check(simulation.Shutdown().Succeeded(), "basic recovery shutdown");
    }
    for (const bool release_before_ready : {true, false})
    {
        hs::GameSimulation simulation;
        auto data = QuietGameData(); data.arena_obstacle_count = 0;
        Check(simulation.Initialize({0xC402u}, data).Succeeded(), "queued charge initialize");
        Debug(simulation, hs::DebugCommandKind::GrantSkill, static_cast<std::uint64_t>(hs::SkillKind::ChargedShot));
        hs::HeldInputState held; held.aim_world = {20, 0, 0}; hs::Sequence sequence{};
        (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Pressed, sequence, held);
        (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Released, sequence, held);
        const auto cooldown_index = static_cast<std::size_t>(hs::SkillKind::ChargedShot) - 1;
        for (int i = 0; i < 2000 && simulation.GetObservation().cooldown_ticks[cooldown_index] > 5; ++i)
            (void)Tick(simulation, held);
        Check(simulation.GetObservation().cooldown_ticks[cooldown_index] == 5, "charge reaches bounded buffer window");
        (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Pressed, sequence, held);
        Check(!player(simulation).charging, "queued charge does not bypass cooldown");
        if (release_before_ready)
            (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Released, sequence, held);
        for (int i = 0; i < 8; ++i) (void)Tick(simulation, held);
        Check(player(simulation).charging == !release_before_ready,
              "released queued charge cancels while held queued charge starts");
        if (!release_before_ready)
        {
            (void)TickEdge(simulation, hs::GameAction::SkillW, hs::EdgeKind::Released, sequence, held);
            Check(player(simulation).charging, "unrelated slot release cannot end queued charge");
            (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Released, sequence, held);
            Check(!player(simulation).charging && simulation.GetObservation().cooldown_ticks[cooldown_index] > 5,
                  "original slot release fires queued charge and applies cooldown");
        }
        Check(simulation.Shutdown().Succeeded(), "queued charge shutdown");
    }
}

void TestExplosiveAreaDamageAndPickupSeparation()
{
    hs::GameSimulation explosion_simulation;
    Check(explosion_simulation.Initialize({21}, QuietGameData()).Succeeded(),
          "explosive area initialize");
    Debug(explosion_simulation, hs::DebugCommandKind::GrantSkill,
          static_cast<std::uint64_t>(hs::SkillKind::ExplosiveArrow));
    Debug(explosion_simulation, hs::DebugCommandKind::GrantUpgrade,
          static_cast<std::uint64_t>(hs::SkillKind::ExplosiveArrow), 3);
    Debug(explosion_simulation, hs::DebugCommandKind::SpawnEnemy, 0, 0, {5.0f, 0.0f});
    Debug(explosion_simulation, hs::DebugCommandKind::SpawnEnemy, 0, 0, {5.0f, 1.5f});
    hs::HeldInputState held;
    held.aim_world = {20.0f, 0.0f, 0.0f};
    hs::Sequence sequence{};
    (void)TickEdge(explosion_simulation, hs::GameAction::SkillQ,
                   hs::EdgeKind::Pressed, sequence, held);
    for (std::uint32_t tick = 0; tick < 30 && explosion_simulation.GetObservation().kills < 2; ++tick)
        (void)Tick(explosion_simulation, held);
    Check(explosion_simulation.GetObservation().kills == 2,
          "explosive arrow impact damages every enemy in its radius");
    const auto combat_stats = explosion_simulation.GetObservation();
    Check(combat_stats.damage_by_skill[
              static_cast<std::size_t>(hs::SkillKind::ExplosiveArrow)] ==
              combat_stats.damage_dealt && combat_stats.damage_dealt > 0,
          "damage statistics attribute applied damage to the source skill");
    for (std::uint32_t tick = 0; tick < 60; ++tick) (void)Tick(explosion_simulation);
    Check(explosion_simulation.GetObservation().pickup_count == 2,
          "experience pickups remain separate in the same spatial cell");
    Check(explosion_simulation.Shutdown().Succeeded(), "explosive area shutdown");
}

void TestHighFanoutChainsTerminate()
{
    const auto run = [](hs::SkillKind skill, std::array<std::uint8_t, 4> upgrades,
                        std::uint64_t seed) {
        auto data = QuietGameData();
        data.enemies[0].health = 1;
        data.enemies[0].move_speed = 0.0f;
        data.enemies[0].damage = 0;
        hs::GameSimulation simulation;
        Check(simulation.Initialize({seed}, data).Succeeded(), "chain initialize");
        Debug(simulation, hs::DebugCommandKind::GrantSkill, static_cast<std::uint64_t>(skill));
        for (const auto upgrade : upgrades)
            Debug(simulation, hs::DebugCommandKind::GrantUpgrade, static_cast<std::uint64_t>(skill), upgrade);
        for (std::uint32_t enemy = 0; enemy < 48; ++enemy)
        {
            const auto column = static_cast<float>(enemy % 8);
            const auto row = static_cast<float>(enemy / 8);
            Debug(simulation, hs::DebugCommandKind::SpawnEnemy, 0, 0,
                  {3.0f + column * 2.0f, (row - 2.5f) * 2.0f});
        }
        hs::HeldInputState held;
        held.aim_world = {15.0f, 0.0f, 0.0f};
        hs::Sequence sequence{};
        (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Pressed, sequence, held);
        for (std::uint32_t tick = 0; tick < 1'200; ++tick) (void)Tick(simulation, held);
        const auto settled = simulation.GetObservation();
        for (std::uint32_t tick = 0; tick < 180; ++tick) (void)Tick(simulation, held);
        const auto after = simulation.GetObservation();
        Check(settled.player_projectile_count == 0 && after.player_projectile_count == 0 &&
                  settled.damage_dealt == after.damage_dealt,
              "one cast settles without an infinite damage or projectile chain");
        Check(simulation.Shutdown().Succeeded(), "chain shutdown");
        return settled;
    };

    const auto upgrades = QuietGameData().upgrades;
    const auto ricochet = run(hs::SkillKind::RicochetArrow, {0, 1, 2, 4}, 201);
    Check(ricochet.balance.upgrade_effects[5][4][static_cast<std::size_t>(
              hs::UpgradeEffectMetric::ProjectilesCreated)] <= upgrades.ricochet_arrow.kill_small_arrows.maximum_arrows_per_cast,
          "ricochet kill arrows share one cast cap");
    const auto trap = run(hs::SkillKind::Trap, {0, 2, 3, 7}, 202);
    Check(trap.balance.upgrade_effects[7][7][static_cast<std::size_t>(
              hs::UpgradeEffectMetric::AreasCreated)] <= upgrades.trap.trap_kill_small_trap.maximum_small_traps_per_cast,
          "kill traps share one cast cap");
    const auto rain = run(hs::SkillKind::ArrowRain, {0, 3, 6, 7}, 203);
    Check(rain.balance.upgrade_effects[6][6][static_cast<std::size_t>(
              hs::UpgradeEffectMetric::ProjectilesCreated)] <= upgrades.arrow_rain.area_kill_arrow_outside.maximum_triggers_per_cast,
          "arrow rain kill arrows share one cast cap");
    (void)run(hs::SkillKind::ExplosiveArrow, {0, 1, 2, 4}, 204);
}

void RunGameplayCombatTests()
{
    TestAttacksPassTerrain();
    TestRedirectedArrowUsesRemainingTick();
    TestProjectilesHitMovingTargets();
    TestSelfDestructFuse();
    TestMovingPlayerHitsStationaryEnemyProjectile();
    TestRicochetClipsMovingTargetTime();
    TestZeroTimeRicochetsAreBounded();
    TestChargeBufferAndRecovery();
    TestSkillMovementPauseAndResume();
    TestEnemyLookupAcrossCleanupAndSpawn();
    TestBasicAttackSkillCancellationAndBufferRules();
    TestChargedShotCancelsForLevelSelection();
    TestExplosiveAreaDamageAndPickupSeparation();
    TestHighFanoutChainsTerminate();
}

}
