#include "simulation_combat_helpers.hpp"

#include <algorithm>

namespace hs
{

using namespace gameplay_detail;

namespace
{
constexpr float kCrowdContactScale = 0.635f;
constexpr float kCrowdSteeringRange = 2.5f;
constexpr float kCrowdSteeringStrength = 0.6f;
constexpr int kCrowdCollisionIterations = 4;
}

void GameSimulation::SimulationWorld::MovementPhase()
{
    actors.player.previous_position = actors.player.position;
    actors.player.tick_motion.Reset(actors.player.position);
    const auto stationary_attack = current_input.held.basic_attack_held ||
                                   tick < actors.player.active_cast_tick;
    if (actors.player.retreat_landing_pending && tick >= actors.player.retreat_until)
    {
        actors.player.position = ProjectOutsideObstacles(
            actors.player.position, rules.stats.player_collision_radius, ArenaObstacles());
        if (actors.player.forced_move_skill == SkillKind::RetreatShot)
            EmitVfx(DomainSignalKind::RetreatLanded, actors.player.position,
                    actors.player.facing,
                    HasUpgrade(actors.player.retreat_upgrade_mask, RetreatShotUpgrade::LandingDamageAndPush) ? 5.0f : 1.0f,
                    0.025f);
        if (actors.player.forced_move_skill == SkillKind::Trap &&
            HasUpgrade(actors.player.retreat_upgrade_mask, TrapUpgrade::LandingSlowArea))
        {
            const auto &landing = rules.upgrades.trap.landing_slow_area;
            SpawnArea({.kind = AreaKind::Slow,
                       .source = EffectSource::Derived(TrapUpgrade::LandingSlowArea,
                                                       actors.player.retreat_followup_cast),
                       .position = actors.player.position,
                       .radius = landing.radius,
                       .on_hit = {.slow_reduction = landing.slow_fraction,
                                  .slow_duration = landing.duration_ticks},
                       .duration = landing.duration_ticks});
        }
        else if (actors.player.forced_move_skill == SkillKind::RetreatShot &&
                 HasUpgrade(actors.player.retreat_upgrade_mask, RetreatShotUpgrade::LandingDamageAndPush))
        {
            const auto &landing = rules.upgrades.retreat_shot.landing_damage_and_push;
            EmitVfx(DomainSignalKind::Push, actors.player.position, {}, 5.0f, 0.12f);
            DomainSignalGeometry geometry{};
            geometry.kind = DomainSignalGeometryKind::Circle;
            geometry.radius = landing.radius;
            geometry.source_id = kPlayerRenderId;
            EmitUpgradeVisual(RetreatShotUpgrade::LandingDamageAndPush,
                              UpgradeVisualStage::Resolve,
                              actors.player.position, actors.player.facing,
                              actors.player.retreat_followup_cast,
                              kPlayerRenderId, geometry);
            QueueAreaDamage(actors.player.position, landing.radius,
                            {.amount = AttackDamage(landing.damage_multiplier * actors.player.retreat_power),
                             .source = EffectSource::Derived(RetreatShotUpgrade::LandingDamageAndPush,
                                                             actors.player.retreat_followup_cast)});
            for (auto enemy : actors.enemies)
            {
                if (!enemy.life.dead && !enemy.life.boss &&
                    DistanceSquared(actors.player.position, enemy.motion.position) <=
                        landing.radius * landing.radius)
                {
                    const auto before = enemy.motion.position;
                    const auto displacement = Multiply(
                        Normalize(Subtract(enemy.motion.position, actors.player.position)),
                        landing.push_distance);
                    QueueEnemyDisplacement(enemy, displacement);
                    RecordUpgradeDisplacement(RetreatShotUpgrade::LandingDamageAndPush, before,
                                              Add(before, displacement));
                }
            }
        }
        actors.player.retreat_landing_pending = false;
        actors.player.forced_move_skill = SkillKind::Count;
    }
    const auto second_retreat = actors.player.retreat_followup_tick != 0 &&
                                tick >= actors.player.retreat_followup_tick;
    if (second_retreat)
    {
        EmitVfx(DomainSignalKind::RetreatMoved, actors.player.position,
                Multiply(actors.player.retreat_followup_direction, -1.0f), 1.0f, 0.1f);
        const auto before = actors.player.position;
        if (!config.scenario.player_stationary)
        {
            actors.player.position = MoveDisc2D(actors.player.position,
                                  Multiply(actors.player.retreat_followup_direction,
                                           -rules.upgrades.retreat_shot
                                                .delayed_second_retreat_and_arrow
                                                .additional_move_distance),
                                  rules.stats.player_collision_radius,
                                  navigation.arena, {}, &actors.player.tick_motion);
            actors.player.position = ProjectOutsideObstacles(
                navigation.arena.Clamp(actors.player.position,
                                       rules.stats.player_collision_radius),
                rules.stats.player_collision_radius, navigation.arena, ArenaObstacles());
        }
        RecordUpgradeDisplacement(RetreatShotUpgrade::DelayedSecondRetreatAndArrow, before,
                                  actors.player.position);
        const auto actual_second_move = Subtract(actors.player.position, before);
        if (LengthSquared(actual_second_move) > 0.0f)
        {
            DomainSignalGeometry geometry{};
            geometry.kind = DomainSignalGeometryKind::Line;
            geometry.width = rules.stats.player_collision_radius * 2.0f;
            geometry.source_id = kPlayerRenderId;
            geometry.start_tick = geometry.end_tick = tick;
            geometry.end_position = {actors.player.position.x, 1.05f,
                                     actors.player.position.y};
            EmitUpgradeVisual(RetreatShotUpgrade::DelayedSecondRetreatAndArrow,
                              UpgradeVisualStage::Spawn, before,
                              Normalize(actual_second_move),
                              actors.player.retreat_followup_cast,
                              kPlayerRenderId, geometry);
        }
        auto direction = actors.player.retreat_followup_direction;
        const auto target = NearestEnemy(actors.player.position, Skill(SkillKind::RetreatShot).range);
        if (target)
            direction = Normalize(Subtract(target->motion.position, actors.player.position));
        FireProjectile({.source = EffectSource::Derived(RetreatShotUpgrade::DelayedSecondRetreatAndArrow,
                                                        actors.player.retreat_followup_cast),
                        .position = actors.player.position,
                        .direction = direction,
                        .damage = AttackDamage(rules.upgrades.retreat_shot
                                                   .delayed_second_retreat_and_arrow.damage_multiplier *
                                               actors.player.retreat_power),
                        .homing_target = target ? target->id.value : 0});
        actors.player.retreat_followup_tick = 0;
    }
    if (!second_retreat && tick < actors.player.retreat_until && !config.scenario.player_stationary)
    {
        actors.player.position = MoveDisc2D(actors.player.position,
                                     Multiply(actors.player.retreat_velocity, kTickSeconds),
                                     rules.stats.player_collision_radius,
                                     navigation.arena, {}, &actors.player.tick_motion);
    }
    else if (!second_retreat && !config.scenario.player_stationary && actors.player.has_move_target && !stationary_attack)
    {
        const auto target_delta = Subtract(actors.player.move_target, actors.player.position);
        const auto charge_multiplier = actors.player.charging
                                           ? Skill(SkillKind::ChargedShot)
                                                 .movement_speed_multiplier_while_charging
                                           : 1.0f;
        const auto step = EffectiveMoveSpeed() * charge_multiplier * kTickSeconds;
        if (LengthSquared(target_delta) > step * step)
        {
            const auto obstacles = ArenaObstacles();
            const auto radius = rules.stats.player_collision_radius;
            const auto before = actors.player.position;
            const auto route_waypoint = [&] {
                const auto target_cell = navigation.player_navigation.Cell(actors.player.move_target);
                if (target_cell != navigation.player_navigation_target)
                {
                    navigation.player_navigation.RebuildFlow(actors.player.move_target);
                    navigation.player_navigation_target = target_cell;
                }
                return navigation.player_navigation.NextWaypoint(before, actors.player.move_target);
            };
            const auto direct = SegmentClear2D(before, actors.player.move_target, radius,
                                               navigation.arena, obstacles);
            auto heading = Normalize(target_delta);
            if (!direct && !actors.player.move_steering)
                heading = Normalize(Subtract(route_waypoint(), before), heading);
            actors.player.position = MoveDisc2D(before, Multiply(heading, step), radius,
                                         navigation.arena, obstacles, &actors.player.tick_motion);
            auto moved = Subtract(actors.player.position, before);
            const auto progress = moved.x * heading.x + moved.y * heading.y;
            if (!direct && actors.player.move_steering && progress < step * 0.5f)
            {
                heading = Normalize(Subtract(route_waypoint(), before), heading);
                actors.player.position = MoveDisc2D(before, Multiply(heading, step), radius,
                                             navigation.arena, obstacles, &actors.player.tick_motion);
                moved = Subtract(actors.player.position, before);
            }
            if (LengthSquared(moved) < step * step * 0.01f)
                actors.player.has_move_target = false;
            actors.player.facing = Normalize(moved, Normalize(target_delta, actors.player.facing));
        }
        else
        {
            actors.player.position = MoveDisc2D(actors.player.position, target_delta,
                                         rules.stats.player_collision_radius,
                                         navigation.arena, ArenaObstacles(), &actors.player.tick_motion);
            if (LengthSquared(Subtract(actors.player.move_target, actors.player.position)) <= step * step)
                actors.player.has_move_target = false;
        }
    }
    if (stationary_attack)
    {
        actors.player.facing = actors.player.aim;
    }
    actors.player.position = navigation.arena.Clamp(actors.player.position,
                                                    rules.stats.player_collision_radius);
    actors.player.tick_motion.final_position = actors.player.position;
    const auto displacement_squared = LengthSquared(Subtract(actors.player.position, actors.player.previous_position));
    const auto moved = std::sqrt(displacement_squared);
    actors.player.movement_since_echo += moved;
    const auto move_points = actors.player.stats[static_cast<std::size_t>(StatKind::MoveSpeed)];
    if (move_points != 0 && moved > 0.0f && tick >= actors.player.retreat_until &&
        Metrics().detailed_balance_captured)
    {
        const auto extra = moved *
                           (1.0f - 1.0f /
                                         (1.0f + rules.stats.allocations[
                                             static_cast<std::size_t>(StatKind::MoveSpeed)]
                                             .amount_per_point * move_points));
        Metrics().stat_utility[static_cast<std::size_t>(StatKind::MoveSpeed)] +=
            static_cast<std::uint64_t>(std::llround(extra * 1000.0f));
    }
    const bool forced_motion = tick < actors.player.retreat_until;
    const bool locomotion_moving = !forced_motion && moved > 0.0f;
    if (locomotion_moving)
        CancelPendingBasicAttack();
    if (forced_motion || locomotion_moving)
        actors.player.movement_stopped_tick = 0;
    else if (actors.player.locomotion_moving)
        actors.player.movement_stopped_tick = tick;
    actors.player.locomotion_moving = locomotion_moving;
    const auto locomotion_target = displacement_squared > 0.000001f ? 1.0f : 0.0f;
    const auto locomotion_step = 1.0f / (Seconds(0.12f));
    actors.player.locomotion_blend += std::clamp(locomotion_target - actors.player.locomotion_blend,
                                           -locomotion_step, locomotion_step);
    actors.player_position_history[tick % actors.player_position_history.size()] =
        actors.player.position;

    for (auto enemy : actors.enemies)
    {
        if (enemy.life.dead) continue;
        std::erase_if(enemy.status.slows,
                      [this](const SlowEffect &slow) {
                          return slow.expires <= tick;
                      });
        for (const auto &slow : enemy.status.slows)
        {
            RecordUpgradeEffect(slow.source.Upgrade(), UpgradeEffectMetric::SlowActiveTicks);
            if (slow.source.FromRelic())
                RecordRelicEffect(slow.source.Relic(), UpgradeEffectMetric::EffectActiveTicks);
        }
        enemy.motion.previous_position = enemy.motion.position;
        const auto enemy_radius = EnemyCollisionRadius(rules, enemy.life);
        const auto obstacles = EnemyObstacles(enemy);
        if (enemy.motion.displacement_ticks > 0 && HoldsSelfDestructWindup(enemy))
        {
            enemy.motion.displacement_ticks = 0;
            enemy.motion.displacement_per_tick = {};
        }
        if (enemy.motion.displacement_ticks > 0)
        {
            enemy.motion.velocity = Multiply(enemy.motion.displacement_per_tick, 1.0f / kTickSeconds);
            enemy.motion.position = MoveDisc2D(enemy.motion.position, enemy.motion.displacement_per_tick,
                                        enemy_radius, navigation.arena, obstacles, &enemy.motion.tick_motion);
            if (--enemy.motion.displacement_ticks == 0) enemy.motion.displacement_per_tick = {};
        }
        else
        {
            enemy.motion.position = MoveDisc2D(enemy.motion.position,
                                        Multiply(enemy.motion.velocity, kTickSeconds), enemy_radius,
                                        navigation.arena, obstacles, &enemy.motion.tick_motion);
        }
        enemy.motion.position = navigation.arena.Clamp(enemy.motion.position, enemy_radius);
        enemy.motion.tick_motion.final_position = enemy.motion.position;
        if (enemy.life.boss && tick < enemy.action.dash_until && !enemy.action.dash_hit &&
            SegmentCircle(enemy.motion.previous_position, enemy.motion.position,
                          actors.player.position,
                          rules.boss_common.collision_radius +
                              rules.stats.player_collision_radius))
        {
            QueuePlayerDamage({.amount = enemy.action.dash_damage,
                               .source = EnemyAttackSource(enemy),
                               .incoming_direction =
                                   Normalize(Subtract(actors.player.position, enemy.motion.position))});
            enemy.action.dash_hit = true;
        }
    }
    for (auto projectile : actors.projectiles)
    {
        if (projectile.combat.dead) continue;
        projectile.motion.previous_position = projectile.motion.position;
        if (projectile.combat.homing && projectile.combat.homing_target != 0)
        {
            if (const auto target = FindEnemy(projectile.combat.homing_target))
            {
                projectile.motion.velocity = Multiply(
                    Normalize(Subtract(target->motion.position, projectile.motion.position)),
                    projectile.motion.speed);
            }
        }
        const auto step = Multiply(projectile.motion.velocity, kTickSeconds);
        projectile.motion.position = Add(projectile.motion.position, step);
        projectile.motion.remaining_range -= Length(step);
    }
}

void GameSimulation::SimulationWorld::SpatialGridPhase()
{
    auto &positions = combat_state.crowd_positions;
    positions.resize(actors.enemies.size());
    for (std::size_t index = 0; index < actors.enemies.size(); ++index)
        positions[index] = actors.enemies[index].motion.position;
    const auto rebuild = [&](bool swept) {
        combat_state.enemy_grid.BeginBuild();
        for (std::size_t index = 0; index < actors.enemies.size(); ++index)
        {
            if (actors.enemies[index].life.dead || (!swept && actors.enemies[index].life.boss)) continue;
            const auto enemy = actors.enemies[index];
            auto minimum = enemy.motion.position, maximum = enemy.motion.position;
            if (swept)
                for (std::uint8_t segment = 0; segment < enemy.motion.tick_motion.count; ++segment)
                    for (const auto point : {enemy.motion.tick_motion.segments[segment].from,
                                             enemy.motion.tick_motion.segments[segment].to})
                    {
                        minimum.x = std::min(minimum.x, point.x); minimum.y = std::min(minimum.y, point.y);
                        maximum.x = std::max(maximum.x, point.x); maximum.y = std::max(maximum.y, point.y);
                    }
            const auto minimum_x = SpatialGridCoordinate(minimum.x, rules.arena_half_extent);
            const auto minimum_y = SpatialGridCoordinate(minimum.y, rules.arena_half_extent);
            const auto maximum_x = SpatialGridCoordinate(maximum.x, rules.arena_half_extent);
            const auto maximum_y = SpatialGridCoordinate(maximum.y, rules.arena_half_extent);
            combat_state.enemy_grid.AddRange(index, minimum_x, maximum_x, minimum_y, maximum_y);
        }
        combat_state.enemy_grid.FinishBuild();
    };
    const auto anchored = [this](std::size_t index) {
        return HoldsSelfDestructWindup(actors.enemies[index]);
    };
    const auto separation_direction = [this](std::size_t left, std::size_t right, Float2 delta, float distance) {
        if (distance > 0.00001f) return Float2{delta.x / distance, delta.y / distance};
        return Float2{actors.enemies[left].id.value < actors.enemies[right].id.value ? -1.0f : 1.0f, 0.0f};
    };
    auto &pairs = combat_state.crowd_pairs;
    pairs.clear();
    const auto collect = [this, &pairs, &positions](std::size_t left, std::size_t right) {
        const auto contact_distance = kCrowdContactScale *
            (EnemyCollisionRadius(rules, actors.enemies[left].life) +
             EnemyCollisionRadius(rules, actors.enemies[right].life));
        const auto range = contact_distance * kCrowdSteeringRange;
        if (DistanceSquared(positions[left], positions[right]) < range * range)
            pairs.push_back({left, right, contact_distance});
    };

    rebuild(false);
    constexpr std::array<std::pair<int, int>, 4> kForwardNeighbors{{
        {1, 0}, {-1, 1}, {0, 1}, {1, 1},
    }};
    for (int y = 0; y < kGridDimension; ++y)
    {
        for (int x = 0; x < kGridDimension; ++x)
        {
            const auto &cell = combat_state.enemy_grid[static_cast<std::size_t>(y * kGridDimension + x)];
            for (std::size_t left = 0; left < cell.size(); ++left)
            {
                for (std::size_t right = left + 1; right < cell.size(); ++right)
                {
                    collect(cell[left], cell[right]);
                }
            }
            for (const auto [offset_x, offset_y] : kForwardNeighbors)
            {
                const auto neighbor_x = x + offset_x;
                const auto neighbor_y = y + offset_y;
                if (neighbor_x < 0 || neighbor_x >= kGridDimension ||
                    neighbor_y >= kGridDimension)
                {
                    continue;
                }
                const auto &neighbor = combat_state.enemy_grid[static_cast<std::size_t>(
                    neighbor_y * kGridDimension + neighbor_x)];
                for (const auto left : cell)
                {
                    for (const auto right : neighbor) collect(left, right);
                }
            }
        }
    }
    auto &corrections = combat_state.crowd_corrections;
    for (int iteration = 0; iteration < kCrowdCollisionIterations; ++iteration)
    {
        corrections.assign(actors.enemies.size(), {});
        for (const auto &[left, right, contact_distance] : pairs)
        {
            const auto delta = Subtract(positions[left], positions[right]);
            const auto distance = Length(delta);
            if (distance >= contact_distance) continue;
            const auto left_anchored = anchored(left);
            const auto right_anchored = anchored(right);
            if (left_anchored && right_anchored) continue;
            const auto share = left_anchored || right_anchored ? 1.0f : 0.5f;
            const auto push = Multiply(separation_direction(left, right, delta, distance),
                                       (contact_distance - distance) * share);
            if (!left_anchored)
            {
                corrections[left].sum = Add(corrections[left].sum, push);
                ++corrections[left].count;
            }
            if (!right_anchored)
            {
                corrections[right].sum = Subtract(corrections[right].sum, push);
                ++corrections[right].count;
            }
        }
        for (std::size_t index = 0; index < corrections.size(); ++index)
            if (corrections[index].count != 0)
                positions[index] = Add(positions[index], Multiply(corrections[index].sum,
                    1.0f / static_cast<float>(corrections[index].count)));
    }
    corrections.assign(actors.enemies.size(), {});
    for (const auto &[left, right, contact_distance] : pairs)
    {
        const auto delta = Subtract(positions[left], positions[right]);
        const auto distance = Length(delta);
        const auto closeness = distance / (contact_distance * kCrowdSteeringRange);
        if (closeness >= 1.0f) continue;
        const auto push = Multiply(separation_direction(left, right, delta, distance),
                                   kCrowdSteeringStrength * (1.0f - closeness * closeness));
        corrections[left].sum = Add(corrections[left].sum, push);
        ++corrections[left].count;
        corrections[right].sum = Subtract(corrections[right].sum, push);
        ++corrections[right].count;
    }
    for (std::size_t index = 0; index < actors.enemies.size(); ++index)
    {
        auto enemy = actors.enemies[index];
        enemy.motion.position = positions[index];
        enemy.motion.crowd_steering = corrections[index].count == 0 ? Float2{} :
            Multiply(corrections[index].sum, 1.0f / static_cast<float>(corrections[index].count));
        const auto radius = EnemyCollisionRadius(rules, enemy.life);
        enemy.motion.position = ProjectOutsideObstacles(
            navigation.arena.Clamp(enemy.motion.position, radius),
            radius, navigation.arena, EnemyObstacles(enemy));
        enemy.motion.tick_motion.final_position = enemy.motion.position;
    }
    rebuild(true);
    combat_state.enemy_grid.MarkBuilt(tick,actors.enemies.StructuralGeneration());
}

}
