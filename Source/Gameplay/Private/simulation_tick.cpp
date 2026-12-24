#include "simulation_combat_helpers.hpp"

#include <cassert>

namespace hs
{

using namespace gameplay_detail;

GameSimulation::SimulationWorld::SimulationWorld()
{
    actors.enemies.reserve(1'024);
    actors.projectiles.reserve(3'072);
    actors.areas.reserve(256);
    actors.pending_enemy_spawns.reserve(256);
    actors.pending_projectile_spawns.reserve(512);
    actors.pending_area_spawns.reserve(128);
    progression.pending_boss_spawns.reserve(3);
    progression.pending_enemy_spawns_delayed.reserve(256);
    actors.pickups.reserve(1'536);
    progression.pickup_work.Reserve(1'536);
    combat_state.combat.Reserve(4'096);
    combat_state.scheduled_actions.reserve(512);
    combat_state.boss_actions.reserve(32);
    combat_state.cast_hits.reserve(1'024);
    combat_state.area_hits.reserve(1'024);
    combat_state.cast_hit_index.reserve(1'024);
    combat_state.area_hit_index.reserve(1'024);
    combat_state.cast_runtimes.reserve(512);
    combat_state.cast_runtime_index.reserve(512);
    combat_state.domain_signals.reserve(512);
    combat_state.collision_query.rows.reserve(1'024);
    combat_state.collision_query.visited.reserve(1'024);
    combat_state.collision_hits.reserve(128);
    combat_state.live_area_ids.reserve(256);
}

void GameSimulation::SimulationWorld::InitializePlayerState()
{
    actors.player = {};
    actors.player_position_history.assign(
        static_cast<std::size_t>(rules.relics.movement_echo.position_history_age_ticks) + 1,
        actors.player.position);
    const auto &stats = rules.stats;
    actors.player.max_health = RoundDamage(stats.base_maximum_hp);
    actors.player.health = std::min(actors.player.max_health, RoundDamage(stats.base_current_hp));

    const auto &initial = rules.character_initial;
    actors.player.level = initial.starting_level;
    actors.player.pending_stat_points = initial.starting_unspent_stat_points;
    actors.player.level_rerolls = rules.progression.level_initial_rerolls;
    actors.player.relic_rerolls = rules.progression.relic_initial_rerolls;
    actors.player.skill_levels[static_cast<std::size_t>(SkillKind::BasicAttack)] =
        initial.starting_basic_attack_level;

    const auto active_count = std::min<std::size_t>(
        {initial.starting_active_skill_count, rules.progression.active_slot_count,
         actors.player.loadout.size()});
    for (std::size_t slot = 0; slot < active_count; ++slot)
    {
        const auto skill = initial.starting_active_skill_ids[slot];
        if (skill <= SkillKind::BasicAttack || skill >= SkillKind::Count) continue;
        actors.player.loadout[slot] = skill;
        const auto skill_index = static_cast<std::size_t>(skill);
        actors.player.skill_levels[skill_index] = rules.skills[skill_index].starting_level;
    }

    const auto relic_count = std::min<std::size_t>(
        initial.starting_relic_count, initial.starting_relic_ids.size());
    for (std::size_t index = 0; index < relic_count; ++index)
    {
        const auto relic = initial.starting_relic_ids[index];
        if (relic < RelicKind::Count)
            actors.player.relic_mask |=
                RelicMask{1} << static_cast<unsigned>(relic);
    }
}

std::uint64_t GameSimulation::SimulationWorld::Random(std::uint64_t entity, std::uint64_t purpose) const noexcept
{
    return Mix(config.seed ^ Mix(tick) ^ Mix(entity) ^ Mix(purpose));
}

float GameSimulation::SimulationWorld::RandomUnit(std::uint64_t entity, std::uint64_t purpose) const noexcept
{
    return static_cast<float>((Random(entity, purpose) >> 40) & 0xFFFFFFu) /
           static_cast<float>(0x1000000u);
}

EntityId GameSimulation::SimulationWorld::AllocateEntityId()
{
    return {TakeSimulationIdentity(next_entity_id)};
}

float GameSimulation::SimulationWorld::EffectiveMoveSpeed() const noexcept
{
    const auto index = static_cast<std::size_t>(StatKind::MoveSpeed);
    return rules.stats.base_movement_speed_mps *
           (1.0f + rules.stats.allocations[index].amount_per_point * actors.player.stats[index]);
}

void GameSimulation::SimulationWorld::EmitSignal(DomainSignalKind kind, Float2 position,
                                                 std::uint8_t context)
{
    DomainSignal event;
    event.sequence = NextSimulationSequence(event_sequence);
    event.tick = tick;
    event.session_id = session_id;
    event.kind = kind;
    event.position = {position.x, 0.2f, position.y};
    event.context = context;
    combat_state.domain_signals.push_back(event);
}

void GameSimulation::SimulationWorld::EmitVfx(DomainSignalKind effect, Float2 position,
             Float2 direction, float scale,
             float height, std::uint8_t context, std::uint64_t source_entity_id,
             DomainSignalGeometry geometry)
{
    const auto length = std::hypot(direction.x, direction.y);
    if (length <= 0.0001f) direction = {0.0f, 1.0f};
    else direction = {direction.x / length, direction.y / length};
    DomainSignal event;
    event.sequence = NextSimulationSequence(event_sequence);
    event.tick = tick;
    event.session_id = session_id;
    event.kind = effect;
    event.position = {position.x, height, position.y};
    event.direction = {direction.x, 0.0f, direction.y};
    event.scale = scale;
    event.context = context;
    event.source_entity_id = source_entity_id;
    event.geometry = geometry;
    combat_state.domain_signals.push_back(event);
}

void GameSimulation::SimulationWorld::EmitVfxLine(DomainSignalKind effect, Float2 start, Float2 end,
                 float height)
{
    DomainSignal event;
    event.sequence = NextSimulationSequence(event_sequence);
    event.tick = tick;
    event.session_id = session_id;
    event.kind = effect;
    event.position = {start.x, height, start.y};
    event.target = {end.x, height, end.y};
    event.flags = static_cast<std::uint8_t>(DomainSignalFlag::HasTarget);
    combat_state.domain_signals.push_back(event);
}

void GameSimulation::SimulationWorld::StartSession()
{
    NextSimulationSequence(session_id);
    session_phase = SessionPhase::Playing;
    InitializePlayerState();
    growth_ticks = boss_fight_ticks = tick = 0;
    final_boss_spawned = false;
    spawn_accumulator = 0;
    telemetry.kills = 0;
    progression.magnet_pickup_misses = 0;
    progression.pack = {};
    progression.next_relic_box_growth_tick = rules.relic_drop.normal_enemy_box_interval_ticks;
    progression.next_heal_pickup_tick = progression.next_magnet_pickup_tick = 0;
    progression.level_reroll_sequence = 0;
    progression.relic_reroll_sequence = 0;
    selection_input_guard_frames = 0;
    selection_waiting_for_release = false;
    next_enemy_attack_id = 1;
    next_enemy_random_key = 1;
    telemetry.damage_dealt = telemetry.damage_taken = telemetry.healing = 0;
    telemetry.damage_by_skill = {};
    telemetry.balance_observer.Reset(config.capture_detailed_balance, config.capture_hit_rates);
    actors.enemies.clear();
    actors.projectiles.clear();
    actors.pending_enemy_spawns.clear();
    actors.pending_projectile_spawns.clear();
    actors.pending_area_spawns.clear();
    progression.pending_boss_spawns.clear();
    progression.pending_enemy_spawns_delayed.clear();
    actors.areas.clear();
    actors.pickups.clear();
    progression.pickup_work.Reset();
    combat_state.combat.Clear();
    combat_state.scheduled_actions.clear();
    combat_state.next_scheduled_sequence=0;
    combat_state.scheduled_actions_dirty=false;
    combat_state.boss_actions.clear();
    combat_state.next_boss_schedule_sequence=0;
    combat_state.boss_actions_dirty=false;
    combat_state.cast_hits.clear();
    combat_state.area_hits.clear();
    combat_state.cast_hit_index.clear();
    combat_state.area_hit_index.clear();
    combat_state.cast_runtimes.clear();
    combat_state.cast_runtime_index.clear();
    combat_state.domain_signals.clear();
    combat_state.cast_echoes.clear();
    combat_state.deferred_explosions.clear();
    combat_state.derived_explosions = 0;
    combat_state.relic_cue_ready = {};
    combat_state.boss_death_visual_count = 0;
    progression.waves.clear();
    progression.cards = {};
    progression.card_count = 0;
}

bool GameSimulation::SimulationWorld::ProcessInput()
{
    bool changed{};
    if (selection_input_guard_frames > 0) --selection_input_guard_frames;
    if (!current_input.held.basic_attack_held) selection_waiting_for_release = false;
    const auto aim_delta = Float2{current_input.held.aim_world.x - actors.player.position.x,
                                  current_input.held.aim_world.z - actors.player.position.y};
    const auto aim_distance_squared = LengthSquared(aim_delta);
    if (std::isfinite(aim_distance_squared) && aim_distance_squared > 0.0001f)
    {
        const auto aim_distance = std::sqrt(aim_distance_squared);
        const Float2 aim{aim_delta.x / aim_distance, aim_delta.y / aim_distance};
        changed |= aim.x != actors.player.aim.x || aim.y != actors.player.aim.y;
        actors.player.aim = aim;
    }
    if (current_input.held.move_held && session_phase == SessionPhase::Playing)
    {
        actors.player.move_target = ClampToArena(
            rules.arena_boundary,
            ProjectOutsideObstacles({current_input.held.move_target_world.x,
                                     current_input.held.move_target_world.z},
                                    rules.stats.player_collision_radius,
                                    ArenaObstacles()),
            rules.stats.player_collision_radius);
        actors.player.has_move_target = true;
    }
    actors.player.move_steering = current_input.held.move_held && session_phase == SessionPhase::Playing;
    for (const auto &edge : current_input.ordered_edges)
    {
        if (edge.action == GameAction::CharacterPage &&
            edge.kind == EdgeKind::Pressed)
        {
            if (session_phase == SessionPhase::Playing)
            {
                CancelChargedShot();
                session_phase = SessionPhase::Paused;
                changed = true;
            }
            else if (session_phase == SessionPhase::Paused)
            {
                session_phase = SessionPhase::Playing;
                changed = true;
            }
            continue;
        }
        if (edge.action == GameAction::Pause && edge.kind == EdgeKind::Pressed)
        {
            if (session_phase == SessionPhase::Playing)
            {
                CancelChargedShot();
                session_phase = SessionPhase::Paused;
                changed = true;
            }
            else if (session_phase == SessionPhase::Paused)
            {
                session_phase = SessionPhase::Playing;
                changed = true;
            }
            continue;
        }
        if (session_phase != SessionPhase::Playing)
        {
            continue;
        }
        if (edge.action == GameAction::BasicAttack && edge.kind == EdgeKind::Pressed)
        {
            actors.player.has_move_target = false;
            continue;
        }
        const auto skill_slot = [](GameAction action) -> std::optional<std::size_t> {
            switch (action)
            {
            case GameAction::SkillQ: return 0;
            case GameAction::SkillW: return 1;
            case GameAction::SkillE: return 2;
            case GameAction::SkillR: return 3;
            default: return std::nullopt;
            }
        }(edge.action);
        if (!skill_slot)
        {
            continue;
        }
        const auto skill = actors.player.loadout[*skill_slot];
        if (edge.kind == EdgeKind::Released)
        {
            if (actors.player.buffered_skill == SkillKind::ChargedShot &&
                actors.player.buffered_skill_slot == *skill_slot)
            {
                actors.player.ClearBufferedSkill();
            }
            if (actors.player.charging && actors.player.charging_slot == *skill_slot)
            {
                ReleaseChargedShot();
            }
            continue;
        }
        if (skill == SkillKind::Count)
        {
            continue;
        }

        actors.player.ClearBufferedSkill();
        if (TryBeginSkill(skill))
        {
            if (skill == SkillKind::ChargedShot)
                actors.player.charging_slot = static_cast<std::uint8_t>(*skill_slot);
        }
        else
        {
            actors.player.buffered_skill = skill;
            actors.player.buffered_skill_slot = static_cast<std::uint8_t>(*skill_slot);
            actors.player.buffered_skill_expires = tick + kInputBufferTicks;
        }
    }

    ConsumeBufferedSkill();
    return changed;
}

void GameSimulation::SimulationWorld::CollectEnemies(Float2 position, float radius,
                                                       EnemyQuery &query) const
{
    if(!std::isfinite(position.x)||!std::isfinite(position.y)||!std::isfinite(radius))
    { CollectEnemies({}, {}, query); return; }
    const auto extent=std::abs(radius),low=-rules.arena_half_extent;
    const auto high=low+kGridDimension*kGridCellSize;
    CollectEnemies({std::clamp(position.x-extent,low,high),std::clamp(position.y-extent,low,high)},
        {std::clamp(position.x+extent,low,high),std::clamp(position.y+extent,low,high)},query);
}

void GameSimulation::SimulationWorld::CollectEnemiesWithin(Float2 position, float radius,
                                                             EnemyQuery &query) const
{
    const auto extent = std::abs(radius) * 1.001f + 1.0e-3f +
                        1.0e-4f * std::max(std::abs(position.x), std::abs(position.y));
    if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(extent))
    {
        for (const auto row : query.rows) query.visited[row] = 0;
        query.visited.resize(actors.enemies.size(), 0);
        query.rows.resize(actors.enemies.size());
        for (std::size_t row = 0; row < query.rows.size(); ++row) query.rows[row] = row;
        return;
    }
    CollectEnemies(position, extent, query);
}

void GameSimulation::SimulationWorld::CollectEnemies(Float2 minimum,Float2 maximum,EnemyQuery &query,bool canonical_order) const
{
    if(pipeline_phase>=SimulationPhaseId::CollisionHit&&pipeline_phase<=SimulationPhaseId::DeathDrop&&
        std::isfinite(minimum.x)&&std::isfinite(minimum.y)&&std::isfinite(maximum.x)&&std::isfinite(maximum.y)&&
        combat_state.enemy_grid.IsCurrent(tick,actors.enemies.StructuralGeneration()))
    {
        query.Collect(combat_state.enemy_grid,minimum,maximum,rules.arena_half_extent,actors.enemies.size(),canonical_order);
        return;
    }
    for (const auto row : query.rows) query.visited[row] = 0;
    query.visited.resize(actors.enemies.size(), 0);
    query.rows.resize(actors.enemies.size());
    for (std::size_t row = 0; row < query.rows.size(); ++row) query.rows[row] = row;
}

std::optional<EnemyRow> GameSimulation::SimulationWorld::NearestEnemy(Float2 position, float radius,
                         std::span<const std::uint64_t> excluded)
{
    std::optional<EnemyRow> best{};
    auto best_distance = radius * radius;
    CollectEnemies(position, radius, combat_state.nearest_query);
    for (const auto row : combat_state.nearest_query.rows)
    {
        auto enemy = actors.enemies[row];
        if (enemy.life.dead || enemy.life.health <= 0 ||
            std::ranges::find(excluded, enemy.id.value) != excluded.end())
        {
            continue;
        }
        const auto distance = DistanceSquared(position, enemy.motion.position);
        if (distance < best_distance ||
            (distance == best_distance && best && enemy.id.value < best->id.value))
        {
            best.emplace(enemy);
            best_distance = distance;
        }
    }
    return best;
}

std::optional<ConstEnemyRow> GameSimulation::SimulationWorld::NearestEnemy(Float2 position, float radius) const
{
    std::optional<ConstEnemyRow> best{};
    auto best_distance = radius * radius;
    CollectEnemies(position, radius, combat_state.nearest_query);
    for (const auto row : combat_state.nearest_query.rows)
    {
        const auto enemy = actors.enemies[row];
        if (enemy.life.dead)
        {
            continue;
        }
        const auto distance = DistanceSquared(position, enemy.motion.position);
        if (distance < best_distance ||
            (distance == best_distance && best && enemy.id.value < best->id.value))
        {
            best.emplace(enemy);
            best_distance = distance;
        }
    }
    return best;
}

void GameSimulation::SimulationWorld::RunPipeline()
{
#define HS_RUN_SIMULATION_PHASE(name, method) \
    { pipeline_phase = SimulationPhaseId::name; method(); }
    HS_SIMULATION_PHASES(HS_RUN_SIMULATION_PHASE)
#undef HS_RUN_SIMULATION_PHASE
#undef HS_SIMULATION_PHASES
}

void GameSimulation::SimulationWorld::CommitSpawnBarrier()
{
#ifndef NDEBUG
    const auto first_new = actors.enemies.size();
#endif
    actors.enemies.AppendFrom(actors.pending_enemy_spawns);
#ifndef NDEBUG
    for (auto row = first_new; row < actors.enemies.size(); ++row)
        assert(std::as_const(actors.enemies)[row].id.value != 0);
#endif
}

void GameSimulation::SimulationWorld::CommitAbilitySpawnBarrier()
{
#ifndef NDEBUG
    const auto first_new = actors.projectiles.size();
#endif
    actors.projectiles.AppendFrom(actors.pending_projectile_spawns);
    actors.areas.insert(actors.areas.end(), std::make_move_iterator(actors.pending_area_spawns.begin()),
                 std::make_move_iterator(actors.pending_area_spawns.end()));
    actors.pending_area_spawns.clear();
#ifndef NDEBUG
    for (auto row = first_new; row < actors.projectiles.size(); ++row)
        assert(std::as_const(actors.projectiles)[row].id.value != 0);
#endif
}

void GameSimulation::SimulationWorld::CommitCleanupBarrier()
{
    actors.enemies.EraseIf([](ConstEnemyRow enemy) { return enemy.life.dead; });
    actors.projectiles.EraseIf([](ConstProjectileRow projectile) { return projectile.combat.dead; });
#ifndef NDEBUG
    const auto first_new_projectile = actors.projectiles.size();
#endif
    actors.projectiles.AppendFrom(actors.pending_projectile_spawns);
#ifndef NDEBUG
    for (auto row = first_new_projectile; row < actors.projectiles.size(); ++row)
        assert(std::as_const(actors.projectiles)[row].id.value != 0);
#endif
    std::erase_if(actors.areas, [](const AreaActor &area) { return area.dead; });
    if (progression.pickup_work.NeedsCompaction())
    {
        std::erase_if(actors.pickups, [](const PickupActor &pickup) { return pickup.dead; });
        progression.pickup_work.AfterCompaction();
    }
    if (std::erase_if(combat_state.cast_hits, [this](const CastHitRecord &record) {
        return IsOldCast(record.cast_id, next_cast_id);
    }))
    {
        combat_state.cast_hit_index.clear();
        for (std::size_t i = 0; i < combat_state.cast_hits.size(); ++i)
        {
            const auto &record = combat_state.cast_hits[i];
            combat_state.cast_hit_index.emplace(std::pair{record.cast_id, record.target}, i);
        }
    }
    auto &live_casts = combat_state.cast_cleanup;
    live_casts.Prepare(combat_state.cast_runtimes, next_cast_id);
    if (!live_casts.entries.empty())
        for (const auto &projectile : actors.projectiles) live_casts.Observe(projectile.combat.source.cast_id);
    const auto removed_casts = std::erase_if(
        combat_state.cast_runtimes, [this, &live_casts](const CastRuntime &runtime) {
            if (!IsOldCast(runtime.cast_id, next_cast_id)) return false;
            if (runtime.cooldown_ticks_saved == 0) return true;
            return !live_casts.Contains(runtime.cast_id);
        });
    if (removed_casts != 0)
    {
        combat_state.cast_runtime_index.clear();
        for (std::size_t i = 0; i < combat_state.cast_runtimes.size(); ++i)
            combat_state.cast_runtime_index.emplace(combat_state.cast_runtimes[i].cast_id, i);
        assert(combat_state.cast_runtime_index.size() == combat_state.cast_runtimes.size());
    }
    auto &live_areas = combat_state.live_area_ids;
    live_areas.clear();
    if (!combat_state.area_hits.empty())
    {
        for (const auto &area : actors.areas) live_areas.push_back(area.id.value);
        std::ranges::sort(live_areas);
    }
    if (std::erase_if(combat_state.area_hits, [&](const AreaHitRecord &record) {
        return !std::ranges::binary_search(live_areas, record.area_id);
    }))
    {
        combat_state.area_hit_index.clear();
        for (std::size_t i = 0; i < combat_state.area_hits.size(); ++i)
        {
            const auto &record = combat_state.area_hits[i];
            combat_state.area_hit_index.emplace(std::pair{record.area_id, record.target}, i);
        }
    }
    RetireBalanceHitCauses();
}

void GameSimulation::SimulationWorld::RetireBalanceHitCauses()
{
    auto &observer = telemetry.balance_observer;
    if (!observer.metrics.hit_rates_captured ||
        (observer.player_hit_casts.empty() &&
         std::ranges::all_of(observer.enemy_hit_casts,
                             [](const auto &casts) { return casts.empty(); })))
        return;
    observer.active_player_casts.clear();
    for (auto &casts : observer.active_enemy_casts) casts.clear();

    const auto add_player = [&](std::uint64_t cast) {
        BalanceObserver::AddCause(observer.active_player_casts, cast);
    };
    const auto add_enemy = [&](std::uint8_t source, std::uint64_t cast) {
        if (source < kEnemyArchetypeCount)
            BalanceObserver::AddCause(observer.active_enemy_casts[source],
                                      cast & 0x00FFFFFFFFFFFFFFull);
    };
    const auto collect_projectile = [&](ConstProjectileRow projectile) {
        if (projectile.combat.player_owned)
            add_player(projectile.combat.source.cast_id);
        else
            add_enemy(projectile.combat.source.enemy, projectile.combat.source.cast_id);
    };
    const auto collect_area = [&](const AreaActor &area) {
        if (area.source.enemy < kEnemyArchetypeCount)
            add_enemy(area.source.enemy, area.source.cast_id);
        else
            add_player(area.source.cast_id);
    };

    for (const auto &projectile : actors.projectiles) collect_projectile(projectile);
    for (const auto &projectile : actors.pending_projectile_spawns)
        collect_projectile(projectile);
    for (const auto &area : actors.areas) collect_area(area);
    for (const auto &area : actors.pending_area_spawns) collect_area(area);

    for (const auto &action : combat_state.scheduled_actions) add_player(action.source.cast_id);
    for (const auto &action : combat_state.boss_actions)
    {
        if (const auto boss = FindEnemy(action.boss_id))
            add_enemy(static_cast<std::uint8_t>(EnemyTelemetryIndex(*boss)),
                      action.cast_id);
    }

    const auto collect_enemy = [&](ConstEnemyRow enemy) {
        add_enemy(static_cast<std::uint8_t>(EnemyTelemetryIndex(enemy)),
                  enemy.action.attack_cast_id);
        add_player(enemy.cold.last_damage.cast_id);
    };
    for (const auto &enemy : actors.enemies) collect_enemy(enemy);
    for (const auto &enemy : actors.pending_enemy_spawns) collect_enemy(enemy);

    add_player(actors.player.basic_attack_cast_id);
    add_player(actors.player.charge_cast_id);
    if (actors.player.retreat_landing_pending || actors.player.retreat_followup_tick != 0)
        add_player(actors.player.retreat_followup_cast);
    for (const auto &command : combat_state.combat.commands)
    {
        if (command.target == kPlayerDamageTarget)
            add_enemy(command.source.enemy, command.source.cast_id);
        else if (command.source.skill < SkillKind::Count)
            add_player(command.source.cast_id);
    }
    observer.RetireInactiveCauses();
}

void GameSimulation::SimulationWorld::SessionTimerPhase()
{
    if (session_phase != SessionPhase::Playing)
    {
        return;
    }
    if (!final_boss_spawned || !rules.progression.stop_normal_spawns_at_final_boss)
    {
        ++growth_ticks;
    }
    else
    {
        ++boss_fight_ticks;
    }
    for (auto &cooldown : actors.player.cooldowns)
    {
        cooldown -= cooldown != 0;
    }
    if (actors.player.charging)
    {
        const auto &upgrades = rules.upgrades.charged_shot;
        const auto mask = actors.player.upgrades[
            static_cast<std::size_t>(SkillKind::ChargedShot)];
        const auto charge = ChargeTicks();
        if ((tick + kPlayerRenderId) % 6 == 0)
        {
            const bool faster_charge = HasUpgrade(mask, ChargedShotUpgrade::FasterCharge);
            if (faster_charge && actors.player.charge_cast_id == 0)
                actors.player.charge_cast_id = TakeSimulationIdentity(next_cast_id);
            const float ratio = static_cast<float>(charge.elapsed) /
                static_cast<float>(charge.maximum);
            EmitVfx(DomainSignalKind::ChargedShotPulse,
                    faster_charge ? actors.player.position :
                        Add(actors.player.position,
                            Multiply(actors.player.aim, 0.65f)),
                    actors.player.aim, 1.0f, 1.1f);
            if (faster_charge)
            {
                auto &pulse = combat_state.domain_signals.back();
                pulse.vfx_ratio01 = ratio;
                BindUpgradeVisual(pulse, ChargedShotUpgrade::FasterCharge, UpgradeVisualStage::Spawn,
                                  actors.player.charge_cast_id, kPlayerRenderId);
            }
        }
        const auto ready_ticks = HasUpgrade(mask, ChargedShotUpgrade::FasterCharge)
                                     ? static_cast<Tick>(std::ceil(
                                           charge.maximum * upgrades.faster_charge
                                                               .charge_time_multiplier))
                                     : charge.maximum;
        if (tick - actors.player.charge_start == ready_ticks)
            EmitVfx(DomainSignalKind::ChargedShotReady,
                    Add(actors.player.position, Multiply(actors.player.aim, 0.65f)),
                    actors.player.aim, 1.0f, 1.1f);
    }
}

}
