#include "simulation_combat_helpers.hpp"

namespace hs
{

using namespace gameplay_detail;

float GameSimulation::SimulationWorld::SlowMultiplier(ConstEnemyRow enemy) const
{
    float multiplier = 1.0f;
    for (const auto &slow : enemy.status.slows)
    {
        if(slow.expires>tick) multiplier *= 1.0f-slow.reduction;
    }
    return multiplier;
}

void GameSimulation::SimulationWorld::BossAi(EnemyRow boss)
{
    if (boss.action.boss_action_until != 0 && tick > boss.action.boss_action_until)
    {
        boss.action.boss_action_started = 0;
        boss.action.boss_action_until = 0;
        boss.action.boss_action_recoil = false;
    }
    if (tick < boss.action.invulnerable_until)
    {
        boss.motion.velocity = {};
        return;
    }
    if (tick < boss.action.dash_until) return;
    if (boss.action.dash_until != 0)
    {
        DomainSignalGeometry geometry{};
        geometry.kind = DomainSignalGeometryKind::Circle;
        geometry.radius = rules.boss_common.collision_radius + rules.stats.player_collision_radius;
        geometry.start_tick = geometry.end_tick = tick;
        geometry.source_id = boss.id.value;
        EmitVfx(DomainSignalKind::BossDashImpact, boss.motion.position,
                Normalize(boss.motion.velocity), 1.0f, 0.15f, 0, 0, geometry);
        boss.motion.velocity = {};
        boss.action.dash_until = 0;
        boss.action.dash_started = 0;
    }
    const auto kind = *boss.life.boss;
    const auto &definition = rules.bosses[static_cast<std::size_t>(kind)];
    const auto to_player = Subtract(actors.player.position, boss.motion.position);
    const auto distance = Length(to_player);
    const auto direction = Normalize(to_player);
    if (tick < boss.action.pattern_ready)
    {
        boss.motion.velocity = {};
        return;
    }
    const auto phase = boss.action.final_phase;
    const auto preferred_near = phase == 2
                                    ? definition.phase_two_preferred_distance_near
                                    : definition.preferred_distance_near;
    const auto preferred_far = phase == 2
                                   ? definition.phase_two_preferred_distance_far
                                   : definition.preferred_distance_far;
    if (kind == BossKind::TenMinute && distance > preferred_far)
    {
        const auto navigation_target = SegmentClear2D(
                                           boss.motion.position, actors.player.position,
                                           rules.boss_common.collision_radius,
                                           navigation.arena, ArenaObstacles())
                                           ? actors.player.position
                                           : navigation.boss_navigation.NextWaypoint(boss.motion.position,
                                                                           actors.player.position);
        boss.motion.velocity = Multiply(Normalize(Subtract(navigation_target, boss.motion.position)),
                                 boss.cold.move_speed * SlowMultiplier(boss));
        return;
    }

    std::array<const BossPatternDefinition *, 3> phase_patterns{};
    std::size_t phase_pattern_count{};
    for (std::size_t index = 0;
         index < std::min<std::size_t>(definition.pattern_count, definition.patterns.size());
         ++index)
    {
        if (definition.patterns[index].phase == phase &&
            phase_pattern_count < phase_patterns.size())
            phase_patterns[phase_pattern_count++] = &definition.patterns[index];
    }
    if (phase_pattern_count == 0)
    {
        boss.motion.velocity = {};
        return;
    }

    const auto preferred = kind == BossKind::TenMinute
                               ? static_cast<std::uint8_t>(distance <= preferred_near ? 1 : 0)
                               : static_cast<std::uint8_t>(
                                     distance <= preferred_near ? 2
                                     : distance <= preferred_far ? 1 : 0);
    const auto preferred_pattern = static_cast<std::uint8_t>(
        std::min<std::size_t>(preferred, phase_pattern_count - 1));
    const auto total_pattern_weight = rules.boss_common.preferred_pattern_weight +
                                      rules.boss_common.other_pattern_weight;
    const auto preferred_roll = total_pattern_weight != 0 &&
        Random(boss.cold.random_key, 0x424F5353504154ull) % total_pattern_weight <
            rules.boss_common.preferred_pattern_weight;
    auto pattern = preferred_roll
                       ? preferred_pattern
                       : static_cast<std::uint8_t>((preferred_pattern + 1) % phase_pattern_count);
    if (pattern == boss.action.last_pattern &&
        boss.action.repeat_count >= rules.boss_common.maximum_same_pattern_repeats)
        pattern = static_cast<std::uint8_t>((pattern + 1) % phase_pattern_count);
    boss.action.repeat_count = pattern == boss.action.last_pattern ? boss.action.repeat_count + 1 : 1;
    boss.action.last_pattern = pattern;
    boss.motion.velocity = {};

    const auto player_velocity = Multiply(
        Subtract(actors.player.position, actors.player.previous_position), 60.0f);
    const auto cast_id = TakeSimulationIdentity(next_cast_id);
    if (Metrics().CapturesAttackCounts())
        ++Metrics().enemy_attack_attempts[EnemyTelemetryIndex(boss)];
    const auto add = [&](BossAction action) {
        if(combat_state.next_boss_schedule_sequence==std::numeric_limits<std::uint64_t>::max())
            throw std::overflow_error("Boss action ordering sequence exhausted.");
        action.schedule_sequence=combat_state.next_boss_schedule_sequence++;
        const auto previous = std::ranges::find_if(
            combat_state.boss_actions.rbegin(), combat_state.boss_actions.rend(), [&](const BossAction &candidate) {
                return candidate.cast_id == action.cast_id;
            });
        action.animation_started = previous == combat_state.boss_actions.rend() ? tick
                                   : previous->due == action.due
                                       ? previous->animation_started
                                       : previous->due;
        action.warning_sequence = PendingSimulationSequence(event_sequence);
        action.warning_started = tick;
        combat_state.boss_actions.push_back(action);
        combat_state.boss_actions_dirty=true;
        const auto context = static_cast<std::uint8_t>(kind);
        const auto position = action.kind == BossActionKind::Dash ||
                                      action.kind == BossActionKind::Volley
                                  ? boss.motion.position : action.position;
        const auto signal = action.kind == BossActionKind::Dash
                                ? DomainSignalKind::BossDashTelegraphed
                            : action.kind == BossActionKind::Volley
                                ? DomainSignalKind::BossVolleyTelegraphed
                            : action.kind == BossActionKind::Area
                                ? DomainSignalKind::BossAreaTelegraphed
                                : DomainSignalKind::BossShockwaveTelegraphed;
        if (action.kind == BossActionKind::Dash)
        {
            const auto dash_direction = LengthSquared(action.direction) > 0.0001f
                ? Normalize(action.direction) : Normalize(Subtract(actors.player.position, boss.motion.position));
            DomainSignalGeometry geometry{};
            geometry.kind = DomainSignalGeometryKind::Line;
            geometry.width = 2.0f * (rules.boss_common.collision_radius +
                                     rules.stats.player_collision_radius);
            geometry.range = action.distance;
            geometry.start_tick = tick;
            geometry.end_tick = action.due;
            geometry.source_id = action.warning_sequence;
            const auto end = Add(boss.motion.position, Multiply(dash_direction, action.distance));
            geometry.end_position = {end.x, 0.025f, end.y};
            EmitVfx(signal, boss.motion.position, dash_direction, 1.0f, 0.025f,
                    context, 0, geometry);
        }
        else if (action.kind == BossActionKind::Volley)
        {
            const auto aim_direction = LengthSquared(action.direction) > 0.0001f
                ? Normalize(action.direction) : Normalize(Subtract(actors.player.position, boss.motion.position));
            const auto volley_direction = Rotate(aim_direction, action.angle_offset);
            DomainSignalGeometry geometry{};
            geometry.kind = DomainSignalGeometryKind::Cone;
            geometry.range = BossProjectileRange();
            geometry.half_angle_degrees = action.arc_degrees * 0.5f;
            geometry.start_tick = tick;
            geometry.end_tick = action.due;
            geometry.source_id = action.warning_sequence;
            EmitVfx(signal, boss.motion.position, volley_direction, 1.0f, 0.025f,
                    context, 0, geometry);
            if (action.angle_offset != 0.0f)
                EmitVfx(DomainSignalKind::BossVolleyOffsetTelegraphed,
                        boss.motion.position, volley_direction, 1.0f, 0.025f,
                        context, 0, geometry);
        }
        else if (action.kind == BossActionKind::Shockwave)
        {
            DomainSignalGeometry geometry{};
            geometry.kind = DomainSignalGeometryKind::RingGaps;
            geometry.inner_radius = action.distance;
            geometry.outer_radius = action.radius;
            geometry.start_tick = tick;
            geometry.end_tick = action.due;
            geometry.source_id = action.warning_sequence;
            geometry.gap_count = action.safe_gap_count;
            geometry.gap_half_width_degrees = action.safe_gap_degrees * 0.5f;
            geometry.gap_offset_degrees = static_cast<float>(action.cast_id % 360);
            EmitVfx(signal, action.position, {}, 1.0f, 0.025f, context, 0, geometry);
        }
        else
        {
            DomainSignalGeometry geometry{};
            geometry.kind = DomainSignalGeometryKind::Circle;
            geometry.radius = action.radius;
            geometry.start_tick = action.warning_started;
            geometry.end_tick = action.due;
            geometry.source_id = action.warning_sequence;
            EmitVfx(signal, position, {}, 1.0f, 0.025f, context, 0, geometry);
        }
    };
    Tick last_due{};
    const auto &selected = *phase_patterns[pattern];
    const auto add_dash = [&](Tick due, Float2 dash_direction,
                              const BossPatternDefinition &source) {
        BossAction action{};
        action.due = due;
        action.kind = BossActionKind::Dash;
        action.boss_id = boss.id.value;
        action.direction = dash_direction;
        action.speed = source.speed;
        action.distance = source.distance;
        action.damage = source.damage;
        action.cast_id = cast_id;
        add(action);
    };
    const auto add_volley = [&](Tick due, Float2 volley_direction, float angle_offset,
                                const BossPatternDefinition &source) {
        BossAction action{};
        action.due = due;
        action.kind = BossActionKind::Volley;
        action.boss_id = boss.id.value;
        action.direction = volley_direction;
        action.speed = source.projectile_speed;
        action.damage = source.damage;
        action.projectile_count = source.projectile_count != 0
                                      ? source.projectile_count
                                      : source.projectiles_per_volley;
        action.arc_degrees = source.fan_angle_degrees;
        action.angle_offset = angle_offset;
        action.cast_id = cast_id;
        add(action);
    };
    const auto add_area = [&](Tick due, Float2 position,
                              const BossPatternDefinition &source) {
        BossAction action{};
        action.due = due;
        action.kind = BossActionKind::Area;
        action.boss_id = boss.id.value;
        action.position = position;
        action.damage = source.damage_per_tick != 0 ? source.damage_per_tick : source.damage;
        action.radius = source.radius;
        action.duration = static_cast<float>(source.duration_ticks) * kTickSeconds;
        action.interval = source.tick_interval_ticks;
        action.cast_id = cast_id;
        add(action);
    };
    const auto add_shockwave = [&](Tick due, const BossPatternDefinition &source) {
        BossAction action{};
        action.due = due;
        action.kind = BossActionKind::Shockwave;
        action.boss_id = boss.id.value;
        action.position = boss.motion.position;
        action.distance = source.start_radius;
        action.radius = source.end_radius;
        action.damage = source.damage;
        action.duration = static_cast<float>(source.shockwave_duration_ticks) * kTickSeconds;
        action.interval = source.tick_interval_ticks;
        action.half_width = std::max(0.0f, source.shockwave_half_width);
        action.safe_gap_count = source.safe_gap_count;
        action.safe_gap_degrees = source.safe_gap_angle_degrees;
        action.cast_id = cast_id;
        add(action);
    };

    last_due = tick + selected.telegraph_duration_ticks;
    switch (selected.logic)
    {
    case BossPatternLogic::LineCharge:
        add_dash(last_due, direction, selected);
        break;
    case BossPatternLogic::ExpandingShockwaveWithSafeGaps:
        add_shockwave(last_due, selected);
        break;
    case BossPatternLogic::FanProjectiles:
        add_volley(last_due, direction, 0.0f, selected);
        break;
    case BossPatternLogic::PredictedPositionGroundAreas:
    {
        const auto center = Add(
            actors.player.position,
            Multiply(player_velocity,
                     static_cast<float>(selected.prediction_lead_ticks) * kTickSeconds));
        const Float2 clamped_center = ClampToArena(rules.arena_boundary, center,
                                                   selected.radius * 2.0f);
        const auto area_count = std::max<std::uint8_t>(1, selected.area_count);
        const auto angle_offset = RandomUnit(
            boss.cold.random_key, cast_id ^ 0x47524F554E44ull) * 360.0f;
        for (std::uint32_t index = 0; index < area_count; ++index)
        {
            const auto position = Add(
                clamped_center,
                Multiply(Rotate({0.0f, 1.0f}, angle_offset +
                                 360.0f * index / static_cast<float>(area_count)),
                         selected.ground_placement_radius));
            add_area(last_due, position, selected);
        }
        break;
    }
    case BossPatternLogic::DoubleRetargetedCharge:
        for (std::uint32_t index = 0;
             index < std::max<std::uint8_t>(1, selected.charge_count); ++index)
        {
            if (index != 0)
            {
                const auto travel_ticks = selected.speed > 0.0f
                                               ? Seconds(selected.distance / selected.speed)
                                               : Tick{};
                last_due += travel_ticks + selected.interval_ticks;
            }
            add_dash(last_due, index == 0 ? direction : Float2{}, selected);
        }
        break;
    case BossPatternLogic::DoubleOffsetFanProjectiles:
        for (std::uint32_t index = 0;
             index < std::max<std::uint8_t>(1, selected.volley_count); ++index)
        {
            if (index != 0) last_due += selected.interval_ticks;
            add_volley(last_due, direction,
                       index == 0 ? 0.0f : selected.second_volley_angle_offset_degrees,
                       selected);
        }
        break;
    }
    if (selected.logic == BossPatternLogic::DoubleRetargetedCharge ||
        selected.logic == BossPatternLogic::DoubleOffsetFanProjectiles)
    {
        ++boss.action.phase_pattern_count;
    }

    const auto recovery = kind == BossKind::Final && boss.action.final_phase == 2
                              ? (boss.action.phase_pattern_count % 3 == 0
                                     ? definition.phase2_cycle_recovery_ticks
                                     : definition.phase2_pattern_interval_ticks)
                              : definition.recovery_ticks;
    boss.action.pattern_ready = last_due + recovery;
}

void GameSimulation::SimulationWorld::EmitSelfDestructFuse(DomainSignalKind kind, ConstEnemyRow enemy)
{
    DomainSignalGeometry geometry{};
    geometry.kind = DomainSignalGeometryKind::Circle;
    geometry.radius = rules.enemies[static_cast<std::size_t>(enemy.life.kind)].suicide_explosion_radius;
    geometry.start_tick = tick;
    geometry.end_tick = enemy.action.attack_resolve;
    geometry.source_id = enemy.action.warning_sequence;
    EmitVfx(kind, enemy.motion.position, enemy.action.locked_aim, 1.0f, 0.15f, 0, enemy.id.value, geometry);
}

// Until the fuse is committed, a player who leaves the blast makes it burn back at half speed.
// Moving the detonation tick is the whole state: burnt = warning - (resolve - tick).
bool GameSimulation::SimulationWorld::AdvanceSelfDestructFuse(EnemyRow enemy, float player_distance)
{
    const auto &definition = rules.enemies[static_cast<std::size_t>(enemy.life.kind)];
    const auto burnt = tick + enemy.action.warning_ticks - enemy.action.attack_resolve;
    if (burnt >= definition.suicide_commit_ticks) return true;
    if (player_distance <= definition.suicide_explosion_radius)
    {
        if (burnt + 1 == definition.suicide_commit_ticks)
            EmitSelfDestructFuse(DomainSignalKind::SuicideEnemyCommitted, enemy);
        return true;
    }
    const Tick burnt_back = tick % 2;
    if (burnt <= burnt_back) enemy.action.attacking = false;
    else enemy.action.attack_resolve += 1 + burnt_back;
    return false;
}

void GameSimulation::SimulationWorld::AiIntentPhase()
{
    const auto target_cell = navigation.enemy_navigation.Cell(actors.player.position);
    if (target_cell != navigation.enemy_navigation_target)
    {
        navigation.enemy_navigation.RequestFlow(actors.player.position);
        navigation.boss_navigation.RequestFlow(actors.player.position);
        navigation.enemy_navigation_target = target_cell;
    }
    for (auto enemy : actors.enemies)
    {
        if (enemy.life.dead)
        {
            continue;
        }
        if (enemy.life.boss)
        {
            BossAi(enemy);
            continue;
        }
        const auto distance = Length(Subtract(actors.player.position, enemy.motion.position));
        enemy.motion.velocity = {};
        if (enemy.action.attacking)
        {
            if (enemy.life.kind == EnemyKind::Suicide && !AdvanceSelfDestructFuse(enemy, distance)) continue;
            if (tick >= enemy.action.attack_resolve)
            {
                const auto &definition = rules.enemies[static_cast<std::size_t>(enemy.life.kind)];
                if (enemy.life.kind == EnemyKind::Melee)
                {
                    if (distance <= definition.attack_range)
                    {
                        EmitVfx(DomainSignalKind::MeleeEnemyHit, actors.player.position,
                                enemy.action.locked_aim, 1.0f, 0.1f);
                        QueuePlayerDamage({.amount = enemy.cold.damage,
                                           .source = EnemyAttackSource(enemy),
                                           .incoming_direction = enemy.action.locked_aim});
                    }
                }
                else if (enemy.life.kind == EnemyKind::Ranged)
                {
                    auto shot = FireProjectile({.source = EffectSource::EnemyProjectile(
                                                    static_cast<std::uint8_t>(EnemyTelemetryIndex(enemy)),
                                                    enemy.action.attack_cast_id),
                                                .position = enemy.motion.position,
                                                .direction = enemy.action.locked_aim,
                                                .damage = enemy.cold.damage,
                                                .player_owned = false,
                                                .source_entity_id = enemy.id.value});
                    shot.motion.velocity = Multiply(enemy.action.locked_aim, shot.motion.speed);
                }
                else
                {
                    DomainSignalGeometry explosion_geometry;
                    explosion_geometry.kind = DomainSignalGeometryKind::Circle;
                    explosion_geometry.radius = definition.suicide_explosion_radius;
                    EmitVfx(DomainSignalKind::SuicideEnemyExploded,
                            enemy.motion.position, {}, 1.0f, 0.15f, 0, enemy.id.value,
                            explosion_geometry);
                    if (distance <= definition.suicide_explosion_radius)
                        QueuePlayerDamage({.amount = enemy.cold.damage,
                                           .source = EnemyAttackSource(enemy),
                                           .incoming_direction = Normalize(Subtract(actors.player.position, enemy.motion.position))});
                    enemy.life.dead = true;
                }
                enemy.action.attacking = false;
                enemy.action.next_attack = tick + enemy.cold.attack_cooldown_ticks;
            }
            continue;
        }
        if (tick >= enemy.action.next_attack && distance <= enemy.cold.attack_range)
        {
            const auto attack_direction = Normalize(
                Subtract(actors.player.position, enemy.motion.position),
                LengthSquared(enemy.action.facing) > 0.0f ? enemy.action.facing : Float2{0.0f, 1.0f});
            enemy.action.facing = attack_direction;
            if (Metrics().CapturesAttackCounts())
                ++Metrics().enemy_attack_attempts[EnemyTelemetryIndex(enemy)];
            enemy.action.attack_cast_id = TakeSimulationIdentity(next_enemy_attack_id);
            enemy.action.attacking = true;
            enemy.action.attack_resolve = tick + enemy.action.warning_ticks;
            enemy.action.locked_aim = attack_direction;
            if (enemy.life.kind == EnemyKind::Melee)
            {
                DomainSignalGeometry geometry{};
                geometry.kind = DomainSignalGeometryKind::Circle;
                geometry.radius = rules.enemies[static_cast<std::size_t>(enemy.life.kind)].attack_range;
                geometry.start_tick = tick;
                geometry.end_tick = enemy.action.attack_resolve;
                geometry.source_id = enemy.action.attack_cast_id;
                EmitVfx(DomainSignalKind::MeleeEnemyWindup, enemy.motion.position,
                        attack_direction, 1.0f, 0.1f, 0, enemy.id.value, geometry);
            }
            else if (enemy.life.kind == EnemyKind::Ranged)
            {
                const auto &definition = rules.enemies[static_cast<std::size_t>(enemy.life.kind)];
                enemy.action.warning_sequence = PendingSimulationSequence(event_sequence);
                DomainSignalGeometry geometry{};
                geometry.kind = DomainSignalGeometryKind::Line;
                geometry.width = 2.0f * definition.projectile_collision_radius;
                geometry.range = definition.projectile_range;
                geometry.start_tick = tick;
                geometry.end_tick = enemy.action.attack_resolve;
                geometry.source_id = enemy.action.warning_sequence;
                const auto end = Add(enemy.motion.position, Multiply(enemy.action.locked_aim, geometry.range));
                geometry.end_position = {end.x, 0.025f, end.y};
                EmitVfx(DomainSignalKind::RangedEnemyTelegraphed, enemy.motion.position,
                        enemy.action.locked_aim, 1.0f, 0.025f, 0, enemy.id.value, geometry);
            }
            else if (enemy.life.kind == EnemyKind::Suicide)
            {
                enemy.action.warning_sequence = PendingSimulationSequence(event_sequence);
                EmitSelfDestructFuse(DomainSignalKind::SuicideEnemyCharging, enemy);
            }
            continue;
        }
        if (enemy.life.kind != EnemyKind::Ranged || distance > enemy.cold.attack_range)
        {
            const auto radius = rules.enemies[static_cast<std::size_t>(enemy.life.kind)].collision_radius;
            const auto navigation_target = SegmentClear2D(enemy.motion.position, actors.player.position,
                                                          radius, navigation.arena,
                                                          ArenaObstacles())
                                               ? actors.player.position
                                               : navigation.enemy_navigation.NextWaypoint(enemy.motion.position,
                                                                                actors.player.position);
            const auto direction = Normalize(
                Subtract(navigation_target, enemy.motion.position),
                LengthSquared(enemy.action.facing) > 0.0f ? enemy.action.facing : Float2{0.0f, 1.0f});
            const auto steered = Add(direction, enemy.motion.crowd_steering);
            enemy.motion.velocity = Multiply(steered, 1.0f / std::max(1.0f, Length(steered)));
            enemy.action.facing = direction;
        }
        enemy.motion.velocity = Multiply(enemy.motion.velocity, enemy.cold.move_speed * SlowMultiplier(enemy));
    }
}

}
