#include "simulation_combat_helpers.hpp"

namespace hs
{

using namespace gameplay_detail;

void GameSimulation::SimulationWorld::SpawnEnemy(EnemyKind kind, Float2 position,
                std::uint64_t random_key)
{
    const auto completed_minutes = static_cast<std::uint32_t>(growth_ticks / Seconds(60.0f));
    const auto &definition = rules.enemies[static_cast<std::size_t>(kind)];
    const auto &scaling = rules.enemy_scaling;
    PreparedEnemy enemy;
    enemy.id = AllocateEntityId();
    enemy.cold.random_key = random_key != 0 ? random_key : TakeSimulationIdentity(next_enemy_random_key);
    enemy.life.kind = kind;
    enemy.motion.position = enemy.motion.previous_position = position;
    enemy.life.max_health = enemy.life.health = RoundDamage(
        static_cast<float>(definition.health) *
        (1.0f + scaling.hp_fraction_per_completed_minute * completed_minutes));
    enemy.cold.damage = RoundDamage(
        static_cast<float>(definition.damage) *
        (1.0f + scaling.damage_fraction_per_completed_minute * completed_minutes));
    enemy.cold.move_speed = definition.move_speed;
    enemy.cold.attack_range = definition.attack_range;
    enemy.action.warning_extent = kind == EnemyKind::Ranged
                               ? definition.projectile_range
                               : kind == EnemyKind::Suicide ? definition.suicide_explosion_radius : 0.0f;
    if (kind == EnemyKind::Suicide)
        enemy.cold.attack_range = definition.suicide_stop_distance;
    enemy.action.warning_ticks = definition.warning_ticks;
    enemy.cold.attack_cooldown_ticks = definition.attack_cooldown_ticks;
    enemy.life.spawned_tick = tick;
    enemy.status.slows.reserve(8);
    if (pipeline_phase == SimulationPhaseId::Spawn)
        actors.pending_enemy_spawns.push_back(std::move(enemy));
    else
        actors.enemies.push_back(std::move(enemy));
    if (Metrics().detailed_balance_captured)
        ++Metrics().enemy_spawned[static_cast<std::size_t>(kind)];
}

void GameSimulation::SimulationWorld::QueueEnemySpawn(EnemyKind kind, std::uint64_t random_key)
{
    bool used_fallback{};
    const auto position = SpawnPosition(
        random_key, rules.enemies[static_cast<std::size_t>(kind)].collision_radius, used_fallback);
    if (!used_fallback)
    {
        SpawnEnemy(kind, position, random_key);
        return;
    }
    progression.pending_enemy_spawns_delayed.push_back({kind, position, random_key,
                                            tick + rules.spawn_placement.fallback_warning_ticks, PendingSimulationSequence(event_sequence), tick});
    DomainSignalGeometry geometry{};
    geometry.kind = DomainSignalGeometryKind::Circle;
    geometry.radius = rules.enemies[static_cast<std::size_t>(kind)].collision_radius;
    geometry.start_tick = tick;
    geometry.end_tick = progression.pending_enemy_spawns_delayed.back().due;
    geometry.source_id = progression.pending_enemy_spawns_delayed.back().warning_sequence;
    EmitVfx(DomainSignalKind::EnemySpawnWarning, position, {0.0f, 1.0f}, 1.0f, 0.025f,
            static_cast<std::uint8_t>(kind), 0, geometry);
}

void GameSimulation::SimulationWorld::SpawnBoss(BossKind kind, Tick warning_ticks)
{
    const auto edge = rules.arena_half_extent - 1.0f;
    const auto position = ClampToArena(rules.arena_boundary,
                                       actors.player.position.x >= 0.0f ? Float2{-edge, -edge}
                                                                 : Float2{edge, edge}, 1.0f);
    progression.pending_boss_spawns.push_back({kind, position, tick + warning_ticks, PendingSimulationSequence(event_sequence), tick});
    DomainSignalGeometry geometry{};
    geometry.kind = DomainSignalGeometryKind::Circle;
    geometry.radius = rules.boss_common.collision_radius;
    geometry.start_tick = tick;
    geometry.end_tick = tick + warning_ticks;
    geometry.source_id = progression.pending_boss_spawns.back().warning_sequence;
    EmitVfx(DomainSignalKind::BossSpawnWarning, position, {0.0f, 1.0f}, 1.0f, 0.025f,
            static_cast<std::uint8_t>(kind), 0, geometry);
}

void GameSimulation::SimulationWorld::CommitBossSpawns()
{
    auto &spawns = progression.pending_boss_spawns;
    std::size_t kept{};
    for (std::size_t index = 0; index < spawns.size(); ++index)
    {
        const auto &pending = spawns[index];
        if (pending.due > tick)
        {
            if (kept != index) spawns[kept] = pending;
            ++kept;
            continue;
        }
        const auto kind = pending.kind;
        const auto &definition = rules.bosses[static_cast<std::size_t>(kind)];
        PreparedEnemy boss;
        boss.id = AllocateEntityId();
        boss.cold.random_key = TakeSimulationIdentity(next_enemy_random_key);
        boss.life.boss = kind;
        boss.motion.position = boss.motion.previous_position = pending.position;
        boss.life.max_health = boss.life.health = definition.health;
        boss.cold.damage = 0;
        boss.cold.move_speed = definition.movement_speed;
        boss.cold.attack_range = definition.projectile_range;
        boss.life.spawned_tick = tick;
        boss.action.pattern_ready = tick + rules.boss_common.initial_pattern_delay_ticks;
        boss.status.slows.reserve(8);
        if (pipeline_phase == SimulationPhaseId::Spawn)
            actors.pending_enemy_spawns.push_back(std::move(boss));
        else
            actors.enemies.push_back(std::move(boss));
        if (Metrics().detailed_balance_captured)
            ++Metrics().enemy_spawned[3u + static_cast<std::size_t>(kind)];
        EmitVfx(DomainSignalKind::BossSpawned, pending.position, {}, 1.0f, 0.3f,
                static_cast<std::uint8_t>(kind));
    }
    spawns.resize(kept);
}

void GameSimulation::SimulationWorld::CommitDelayedEnemySpawns()
{
    auto &spawns = progression.pending_enemy_spawns_delayed;
    std::size_t kept{};
    for (std::size_t index = 0; index < spawns.size(); ++index)
    {
        const auto &pending = spawns[index];
        if (pending.due > tick)
        {
            if (kept != index) spawns[kept] = pending;
            ++kept;
        }
        else SpawnEnemy(pending.kind, pending.position, pending.random_key);
    }
    spawns.resize(kept);
}

void GameSimulation::SimulationWorld::SpawnPickup(PickupKind kind, Float2 position, std::uint32_t value)
{
    if (kind == PickupKind::Experience)
    {
        std::uint32_t count{};
        PickupActor *nearest{};
        for (auto &existing : actors.pickups)
        {
            if (existing.dead || existing.kind != PickupKind::Experience) continue;
            ++count;
            if (!nearest || DistanceSquared(existing.position, position) <
                                DistanceSquared(nearest->position, position))
                nearest = &existing;
        }
        if (nearest && count >= rules.growth.experience_pickup_limit)
        {
            nearest->value += value;
            return;
        }
    }
    PickupActor pickup;
    pickup.id = AllocateEntityId();
    pickup.kind = kind;
    pickup.dropped_from = position;
    pickup.position = FindPickupSpot(actors.pickups, kind, position, pickup.id.value, [&](Float2 spot) {
        return ProjectOutsideObstacles(navigation.arena.Clamp(spot, PickupFootprint(kind)), PickupFootprint(kind),
            navigation.arena, ArenaObstacles());
    });
    pickup.value = value;
    pickup.spawned_tick = tick;
    assert(actors.pickups.empty() || actors.pickups.back().id.value < pickup.id.value);
    actors.pickups.push_back(pickup);
    progression.pickup_work.OnSpawn(pickup);
    if (Metrics().detailed_balance_captured)
        ++Metrics().pickup_drops[static_cast<std::size_t>(kind)];
    if (kind != PickupKind::Experience)
        EmitVfx(DomainSignalKind::PickupSpawned, pickup.position, {}, 1.0f,
                0.2f, static_cast<std::uint8_t>(kind), pickup.id.value);
}

const SpawnStage &GameSimulation::SimulationWorld::CurrentSpawnStage() const noexcept
{
    const SpawnStage *selected = &rules.spawn_stages.front();
    for (const auto &stage : rules.spawn_stages)
    {
        if (stage.start_tick <= growth_ticks)
        {
            selected = &stage;
        }
    }
    return *selected;
}

bool GameSimulation::SimulationWorld::SpawnPointAllowed(Float2 position, float spawn_radius) const noexcept
{
    const auto &placement = rules.spawn_placement;
    if (placement.require_inside_arena && !ContainsArenaPoint(rules.arena_boundary, position, 1.0f))
        return false;
    if (std::ranges::any_of(ArenaObstacles(), [&](const ArenaObstacle2D &obstacle) {
            const auto radius = obstacle.radius + spawn_radius;
            return DistanceSquared(position, obstacle.center) < radius * radius;
        }))
        return false;
    if (!placement.require_outside_max_zoom_view) return true;
    const auto offset = Subtract(position, actors.player.position);
    const auto forward = offset.x * placement.max_zoom_view_forward_x +
                         offset.y * placement.max_zoom_view_forward_z;
    const auto right = offset.x * placement.max_zoom_view_forward_z -
                       offset.y * placement.max_zoom_view_forward_x;
    return forward < placement.max_zoom_view_min_forward_m || forward > placement.max_zoom_view_max_forward_m ||
           std::abs(right) > placement.max_zoom_view_half_right_m;
}

Float2 GameSimulation::SimulationWorld::SpawnPosition(std::uint64_t salt, float spawn_radius,
                                                    bool &used_fallback) const noexcept
{
    const auto &placement = rules.spawn_placement;
    constexpr std::uint32_t attempts = 32;
    for (std::uint32_t attempt = 0; attempt < attempts; ++attempt)
    {
        const auto key = salt + attempt;
        const auto angle = RandomUnit(key, 0x535041574Eull) * 2.0f * kPi;
        const auto distance = placement.minimum_player_distance_m +
                              RandomUnit(key, 0x44495354ull) *
                                  (placement.maximum_player_distance_m -
                                   placement.minimum_player_distance_m);
        const auto position = Add(actors.player.position,
                                  {std::cos(angle) * distance, std::sin(angle) * distance});
        if (!SpawnPointAllowed(position, spawn_radius)) continue;
        used_fallback = false;
        return position;
    }

    const auto points = std::span(rules.arena_boundary.points.data(),
                                  rules.arena_boundary.count);
    const auto farthest = std::ranges::max_element(
        points, {}, [this](const Float2 &candidate) {
            return LengthSquared(Subtract(candidate, actors.player.position));
        });
    used_fallback = true;
    return farthest != points.end()
               ? ClampToArena(rules.arena_boundary, *farthest, 1.0f)
               : Float2{};
}

EnemyCensus GameSimulation::SimulationWorld::CountNormalEnemies() const noexcept
{
    EnemyCensus census;
    for (const auto *store : {&actors.enemies, &actors.pending_enemy_spawns})
        for (const auto &enemy : store->life)
            if (!enemy.dead && !enemy.boss) census.Add(enemy.kind);
    for (const auto &pending : progression.pending_enemy_spawns_delayed) census.Add(pending.kind);
    return census;
}

EnemyKind GameSimulation::SimulationWorld::ChooseEnemyKind(
    std::uint64_t salt, const SpawnStage &stage, EnemyCensus &census) const noexcept
{
    const auto roll = Random(salt, 0x4B494E44ull) % 100;
    auto kind = EnemyKind::Melee;
    if (roll >= static_cast<unsigned>(stage.weights[0] + stage.weights[1]))
    {
        if (census.suicide < rules.supply.suicide_limit) kind = EnemyKind::Suicide;
    }
    else if (roll >= stage.weights[0] && census.ranged < rules.supply.ranged_limit)
    {
        kind = EnemyKind::Ranged;
    }
    census.Add(kind);
    return kind;
}

void GameSimulation::SimulationWorld::ReplenishEnemies(const SpawnStage &stage, EnemyCensus &census)
{
    const SupplyStage *supply = &rules.supply.stages.front();
    for (const auto &candidate : rules.supply.stages)
        if (candidate.start_tick <= growth_ticks) supply = &candidate;
    for (std::uint32_t spawned = 0;
         spawned < supply->refill_per_tick && census.total < supply->minimum_alive; ++spawned)
        SpawnPackMember(stage, census);
}

void GameSimulation::SimulationWorld::SpawnPackMember(const SpawnStage &stage, EnemyCensus &census)
{
    constexpr std::uint32_t kPlacementAttempts = 4;
    const auto &supply = rules.supply;
    const auto &placement = rules.spawn_placement;
    auto &pack = progression.pack;
    const auto salt = TakeSimulationIdentity(next_enemy_random_key);
    const auto kind = ChooseEnemyKind(salt, stage, census);
    const auto radius = rules.enemies[static_cast<std::size_t>(kind)].collision_radius;
    const auto anchor_distance = DistanceSquared(pack.anchor, actors.player.position);
    const auto farthest = placement.maximum_player_distance_m + supply.pack_radius;
    if (pack.remaining == 0 || anchor_distance > farthest * farthest ||
        anchor_distance < placement.minimum_player_distance_m * placement.minimum_player_distance_m ||
        !SpawnPointAllowed(pack.anchor, radius))
    {
        bool used_fallback{};
        pack.anchor = SpawnPosition(salt, radius, used_fallback);
        if (used_fallback)
        {
            pack.remaining = 0;
            QueueEnemySpawn(kind, salt);
            return;
        }
        pack.remaining = supply.pack_minimum +
                         static_cast<std::uint32_t>(Random(salt, 0x5041434Bull) %
                                                    (supply.pack_maximum - supply.pack_minimum + 1u));
    }
    --pack.remaining;
    auto position = pack.anchor;
    for (std::uint32_t attempt = 0; attempt < kPlacementAttempts; ++attempt)
    {
        const auto angle = RandomUnit(salt + attempt, 0x5041434B414Eull) * 2.0f * kPi;
        const auto distance = std::sqrt(RandomUnit(salt + attempt, 0x5041434B4453ull)) * supply.pack_radius;
        const auto candidate = Add(pack.anchor, {std::cos(angle) * distance, std::sin(angle) * distance});
        if (!SpawnPointAllowed(candidate, radius)) continue;
        position = candidate;
        break;
    }
    SpawnEnemy(kind, position, salt);
}

void GameSimulation::SimulationWorld::SpawnPhase()
{
    if (session_phase != SessionPhase::Playing)
    {
        return;
    }
    if (!config.scenario.automatic_spawning) return;
    const auto &stage = CurrentSpawnStage();
    const auto final_boss_tick = !final_boss_spawned &&
        growth_ticks == rules.progression.boss_spawn_ticks[static_cast<std::size_t>(BossKind::Final)];
    if (!final_boss_tick)
        CommitDelayedEnemySpawns();
    CommitBossSpawns();
    auto census = CountNormalEnemies();
    if ((!final_boss_spawned || !rules.progression.stop_normal_spawns_at_final_boss) && !final_boss_tick)
    {
        spawn_accumulator += stage.per_second;
        while (spawn_accumulator >= 60.0f)
        {
            spawn_accumulator -= 60.0f;
            const auto salt = TakeSimulationIdentity(next_enemy_random_key);
            QueueEnemySpawn(ChooseEnemyKind(salt, stage, census), salt);
        }
    }
    for (const auto &wave : rules.waves)
    {
        if (growth_ticks == wave.start_tick)
        {
            progression.waves.push_back({growth_ticks, wave.duration_ticks, wave.count, 0});
            DomainSignalGeometry geometry{};
            geometry.source_id = wave.start_tick;
            geometry.start_tick = geometry.end_tick = tick;
            EmitVfx(DomainSignalKind::WaveStarted, {}, {}, rules.arena_half_extent,
                    0.025f, 0, 0, geometry);
        }
    }
    for (auto &wave : progression.waves)
    {
        const auto elapsed = growth_ticks - wave.start;
        const auto desired = static_cast<std::uint16_t>(
            std::min<std::uint64_t>(wave.total,
                (static_cast<std::uint64_t>(elapsed + 1) * wave.total +
                 wave.duration - 1) / wave.duration));
        while (!final_boss_tick && wave.emitted < desired &&
               (!final_boss_spawned || !rules.progression.stop_normal_spawns_at_final_boss))
        {
            const auto salt = TakeSimulationIdentity(next_enemy_random_key);
            QueueEnemySpawn(ChooseEnemyKind(salt, stage, census), salt);
            ++wave.emitted;
        }
    }
    if (!final_boss_tick &&
        (!final_boss_spawned || !rules.progression.stop_normal_spawns_at_final_boss))
        ReplenishEnemies(stage, census);
    if (growth_ticks == rules.progression.boss_spawn_ticks[static_cast<std::size_t>(BossKind::FiveMinute)])
    {
        SpawnBoss(BossKind::FiveMinute, rules.boss_common.spawn_warning_ticks);
    }
    if (growth_ticks == rules.progression.boss_spawn_ticks[static_cast<std::size_t>(BossKind::TenMinute)])
    {
        SpawnBoss(BossKind::TenMinute, rules.boss_common.spawn_warning_ticks);
    }
    if (!final_boss_spawned &&
        growth_ticks == rules.progression.boss_spawn_ticks[static_cast<std::size_t>(BossKind::Final)])
    {
        final_boss_spawned = true;
        spawn_accumulator = 0;
        progression.waves.clear();
        progression.pending_enemy_spawns_delayed.clear();
        SpawnBoss(BossKind::Final, rules.boss_common.spawn_warning_ticks);
    }
}

}
