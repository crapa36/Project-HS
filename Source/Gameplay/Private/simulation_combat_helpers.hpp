#pragma once

#include "simulation_world.hpp"

#include <algorithm>

namespace hs::gameplay_detail
{

inline float MaximumEnemyCollisionRadius(const SimulationRules &rules) noexcept
{
    auto maximum=rules.boss_common.collision_radius;
    for(const auto &enemy:rules.enemies) maximum=std::max(maximum,enemy.collision_radius);
    return maximum;
}

inline float EnemyCollisionRadius(const SimulationRules &rules, const EnemyLife &life) noexcept
{
    return life.boss ? rules.boss_common.collision_radius
                     : rules.enemies[static_cast<std::size_t>(life.kind)].collision_radius;
}

inline void BeginStatusEpisode(EnemyRow enemy, std::size_t index, Tick tick) noexcept
{
    bool active=false;
    if(index==0) for(std::size_t i=0;i<enemy.status.bleed_count;++i) active|=enemy.status.bleeds[i].expires>tick;
    else if(index==1) active=enemy.status.burn&&enemy.status.burn->expires>tick;
    else if(index==2) for(const auto&slow:enemy.status.slows) active|=slow.expires>tick;
    else active=enemy.cold.marked_by_skill!=SkillKind::Count&&enemy.cold.mark_expires>=tick;
    auto &episode=enemy.cold.status_visual_episodes[index];
    if(!active||episode.generation==0){episode.started=tick;++episode.generation;}
}

inline DomainSignalGeometry ExplosionGeometry(float radius) noexcept
{
    DomainSignalGeometry geometry{};
    geometry.kind = DomainSignalGeometryKind::Circle;
    geometry.radius = radius;
    return geometry;
}

inline DomainSignalGeometry ProjectileImpactGeometry(ConstProjectileRow projectile) noexcept
{
    DomainSignalGeometry geometry{};
    geometry.kind = DomainSignalGeometryKind::Projectile;
    geometry.velocity = {projectile.motion.velocity.x, 0.0f, projectile.motion.velocity.y};
    geometry.radius = projectile.motion.radius;
    geometry.source_id = projectile.id.value;
    return geometry;
}

inline DomainSignalKind ProjectileImpactKind(ConstProjectileRow projectile) noexcept
{
    if (projectile.combat.player_owned && projectile.combat.skill == SkillKind::ChargedShot)
        return DomainSignalKind::ChargedShotProjectileImpact;
    if (!projectile.combat.player_owned && projectile.combat.source_enemy != kNoSource)
    {
        if (projectile.combat.source_enemy >= kBossTelemetryBase)
            return DomainSignalKind::BossVolleyProjectileImpact;
        if (projectile.combat.source_enemy == static_cast<std::uint8_t>(EnemyKind::Ranged))
            return DomainSignalKind::EnemyRangedProjectileImpact;
    }
    return DomainSignalKind::Count;
}

inline void BindStatusVisual(DomainSignal &signal, ConstEnemyRow enemy,
                             SkillKind skill, std::uint8_t source_upgrade,
                             std::size_t episode_index) noexcept
{
    // A status application is owned by the enemy's actual status episode. It
    // can be applied by a transferred burn or an area before damage flush, so
    // do not borrow the enemy's last damage cast as its activation identity.
    signal.source_entity_id = enemy.id.value;
    signal.status_episode_generation = enemy.cold.status_visual_episodes[episode_index].generation;
    if (skill >= SkillKind::Count || source_upgrade >= kUpgradeCount) return;
    signal.upgrade_skill = static_cast<std::uint8_t>(skill);
    signal.upgrade_index = source_upgrade;
    signal.upgrade_stage = UpgradeVisualStage::Resolve;
    signal.upgrade_owner_id = enemy.id.value;
}

inline void BindUpgradeLink(DomainSignal &signal, SkillKind skill,
                            std::uint8_t source_upgrade, std::uint64_t cast_id) noexcept
{
    signal.upgrade_skill = static_cast<std::uint8_t>(skill);
    signal.upgrade_index = source_upgrade;
    signal.upgrade_cast_id = cast_id;
}

} // namespace hs::gameplay_detail
