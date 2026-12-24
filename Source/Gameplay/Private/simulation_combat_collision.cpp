#include "simulation_combat_helpers.hpp"

#include <algorithm>
#include <cassert>

namespace hs
{

using namespace gameplay_detail;

bool GameSimulation::SimulationWorld::AlreadyHit(ConstProjectileRow projectile, std::uint64_t target) const noexcept
{
    const auto hits = std::span(projectile.combat.hit_ids);
    return std::ranges::find(hits, target) != hits.end();
}

void GameSimulation::SimulationWorld::RecordHit(ProjectileRow projectile, std::uint64_t target)
{
    projectile.combat.hit_ids.push_back(target);
    ++projectile.combat.hit_count;
}

std::uint8_t GameSimulation::SimulationWorld::IncrementCastHit(std::uint64_t cast, std::uint64_t target)
{
    const auto key = std::pair{cast, target};
    const auto [found, inserted] = combat_state.cast_hit_index.try_emplace(
        key, combat_state.cast_hits.size());
    if (!inserted)
        return ++combat_state.cast_hits[found->second].count;
    combat_state.cast_hits.push_back({cast, target, 1});
    return 1;
}

std::uint8_t GameSimulation::SimulationWorld::IncrementAreaHit(std::uint64_t area, std::uint64_t target)
{
    const auto key = std::pair{area, target};
    const auto [found, inserted] = combat_state.area_hit_index.try_emplace(
        key, combat_state.area_hits.size());
    if (!inserted)
        return ++combat_state.area_hits[found->second].count;
    combat_state.area_hits.push_back({area, target, 1});
    return 1;
}

CastRuntime &GameSimulation::SimulationWorld::FindOrCreateCastRuntime(std::uint64_t cast, SkillKind skill)
{
    const auto [found, inserted] = combat_state.cast_runtime_index.try_emplace(
        cast, combat_state.cast_runtimes.size());
    if (!inserted) return combat_state.cast_runtimes[found->second];
    combat_state.cast_runtimes.push_back({cast, skill});
    return combat_state.cast_runtimes.back();
}

CastRuntime *GameSimulation::SimulationWorld::FindCastRuntime(std::uint64_t cast) noexcept
{
    const auto found = combat_state.cast_runtime_index.find(cast);
    if (found == combat_state.cast_runtime_index.end()) return nullptr;
    assert(combat_state.cast_runtimes[found->second].cast_id == cast);
    return &combat_state.cast_runtimes[found->second];
}

void GameSimulation::SimulationWorld::CollisionHitPhase()
{
    const auto initial_projectile_count = actors.projectiles.size();
    const auto largest_enemy_radius = MaximumEnemyCollisionRadius(rules);
    for (std::size_t index = 0; index < initial_projectile_count; ++index)
    {
        auto projectile = actors.projectiles[index];
        if (projectile.combat.dead) continue;
        SweepProjectile(projectile, largest_enemy_radius);
        if (!projectile.combat.dead && projectile.motion.remaining_range <= 0.0f)
            OnProjectileRangeEnd(projectile);
    }
    AreaTickPhase();
}

void GameSimulation::SimulationWorld::SweepProjectile(ProjectileRow projectile, float largest_enemy_radius)
{
    auto segment_start = projectile.motion.previous_position;
    auto segment_end = projectile.motion.position;
    auto remaining_seconds = kTickSeconds;
    auto elapsed_fraction = 0.0f;
    std::uint64_t redirect_target{};
    std::uint32_t redirects{};
    for (;;)
    {
        bool redirected{};
        if (projectile.combat.player_owned)
        {
            const auto margin = projectile.motion.radius + largest_enemy_radius;
            CollectEnemies(
                {std::min(segment_start.x, segment_end.x) - margin,
                 std::min(segment_start.y, segment_end.y) - margin},
                {std::max(segment_start.x, segment_end.x) + margin,
                 std::max(segment_start.y, segment_end.y) + margin},
                combat_state.collision_query,false);
            const auto &candidates = combat_state.collision_query.rows;
            auto &hits = combat_state.collision_hits;
            hits.clear();
            for (const auto index : candidates)
            {
                const auto enemy = actors.enemies[index];
                if(enemy.life.dead||AlreadyHit(projectile,enemy.id.value)) continue;
                const auto radius = EnemyCollisionRadius(rules, enemy.life);
                const auto hit_radius = projectile.motion.radius + radius;
                if (MovingDiscCannotHit(segment_start, segment_end,
                                        enemy.motion.tick_motion, hit_radius)) continue;
                const auto hit_time=MovingDiscHitTime(segment_start,segment_end,
                    enemy.motion.tick_motion,hit_radius,elapsed_fraction);
                if(hit_time<=1.0f) hits.push_back({index,hit_time,enemy.id.value});
            }
            std::ranges::sort(hits, [](const auto &left, const auto &right) {
                if (left.time != right.time) return left.time < right.time;
                return left.id < right.id;
            });
            for (const auto hit : hits)
            {
                auto enemy = actors.enemies[hit.enemy];
                if (enemy.life.dead || AlreadyHit(projectile, enemy.id.value)) continue;
                const auto actor_time = hit.time;
                if (actor_time == 0.0f && enemy.id.value == redirect_target) continue;
                if (actor_time <= 1.0f)
                {
                    const auto contact_position = Add(
                        segment_start,
                        Multiply(Subtract(segment_end, segment_start),
                                 actor_time));
                    projectile.motion.position = contact_position;
                    if (OnProjectileHit(projectile, enemy, contact_position))
                    {
                        elapsed_fraction += (1.0f - elapsed_fraction) * actor_time;
                        remaining_seconds *= 1.0f - actor_time;
                        redirect_target = enemy.id.value;
                        redirected = true;
                        break;
                    }
                    if (projectile.combat.dead)
                    {
                        ExplodeProjectile(projectile);
                        break;
                    }
                }
            }
        }
        else if (const auto actor_time = MovingDiscHitTime(segment_start,
                 segment_end, actors.player.tick_motion,
                 projectile.motion.radius + rules.stats.player_collision_radius);
             actor_time <= 1.0f)
        {
            HitPlayer(projectile, Add(segment_start,
                                      Multiply(Subtract(segment_end, segment_start), actor_time)));
        }
        if (projectile.combat.dead) break;
        if (redirected)
        {
            if (++redirects >= 64 || remaining_seconds <= 0.0f) break;
            segment_start = projectile.motion.position;
            const auto step = Multiply(projectile.motion.velocity, remaining_seconds);
            segment_end = Add(segment_start, step);
            projectile.motion.remaining_range -= Length(step);
            continue;
        }
        projectile.motion.position = segment_end;
        break;
    }
}

void GameSimulation::SimulationWorld::HitPlayer(ProjectileRow projectile, Float2 contact_position)
{
    const auto &source = projectile.combat.source;
    if (const auto impact = ProjectileImpactKind(projectile); impact != DomainSignalKind::Count)
        EmitVfx(impact, contact_position, projectile.motion.velocity, 1.0f, 0.45f, 0, 0,
                ProjectileImpactGeometry(projectile));
    QueuePlayerDamage({.amount = projectile.combat.damage,
                       .source = EffectSource::Enemy(source.enemy, source.cast_id),
                       .incoming_direction = Normalize(projectile.motion.velocity)});
    projectile.combat.dead = true;
}

}
