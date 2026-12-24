#pragma once

#include "simulation_world.hpp"

#include <algorithm>
#include <ranges>
#include <span>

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

inline Tick RefundCooldownFraction(Tick &cooldown, float fraction) noexcept
{
    const auto refund = static_cast<Tick>(cooldown * fraction);
    cooldown -= refund;
    return refund;
}

enum class StatusEpisode : std::size_t
{
    Bleed,
    Burn,
    Slow,
    Mark,
};

inline bool StatusActive(ConstEnemyRow enemy, StatusEpisode episode, Tick tick) noexcept
{
    switch (episode)
    {
    case StatusEpisode::Bleed:
        return std::ranges::any_of(std::span(enemy.status.bleeds).first(enemy.status.bleed_count),
                                   [tick](const BleedEffect &bleed) { return bleed.expires > tick; });
    case StatusEpisode::Burn:
        return enemy.status.burn && enemy.status.burn->expires > tick;
    case StatusEpisode::Slow:
        return std::ranges::any_of(enemy.status.slows,
                                   [tick](const SlowEffect &slow) { return slow.expires > tick; });
    case StatusEpisode::Mark:
        return enemy.cold.marked_by_skill != SkillKind::Count && enemy.cold.mark_expires >= tick;
    }
    return false;
}

inline void BeginStatusEpisode(EnemyRow enemy, StatusEpisode kind, Tick tick) noexcept
{
    auto &episode = enemy.cold.status_visual_episodes[static_cast<std::size_t>(kind)];
    if (StatusActive(enemy, kind, tick) && episode.generation != 0) return;
    episode.started = tick;
    ++episode.generation;
}

inline float StatusVisualHeight(ConstEnemyRow enemy) noexcept
{
    return enemy.life.boss ? 1.4f : 0.75f;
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
    if (projectile.combat.player_owned && projectile.combat.source.skill == SkillKind::ChargedShot)
        return DomainSignalKind::ChargedShotProjectileImpact;
    if (!projectile.combat.player_owned && projectile.combat.source.enemy != kNoSource)
    {
        if (projectile.combat.source.enemy >= kBossTelemetryBase)
            return DomainSignalKind::BossVolleyProjectileImpact;
        if (projectile.combat.source.enemy == static_cast<std::uint8_t>(EnemyKind::Ranged))
            return DomainSignalKind::EnemyRangedProjectileImpact;
    }
    return DomainSignalKind::Count;
}

inline void BindUpgradeLink(DomainSignal &signal, UpgradeRef upgrade, std::uint64_t cast_id) noexcept
{
    signal.upgrade_skill = static_cast<std::uint8_t>(upgrade.skill);
    signal.upgrade_index = upgrade.index;
    signal.upgrade_cast_id = cast_id;
}

inline void BindUpgradeVisual(DomainSignal &signal, UpgradeRef upgrade, UpgradeVisualStage stage,
                              std::uint64_t cast_id, std::uint64_t owner_id) noexcept
{
    BindUpgradeLink(signal, upgrade, cast_id);
    signal.upgrade_stage = stage;
    signal.upgrade_owner_id = owner_id;
}

inline void BindStatusVisual(DomainSignal &signal, ConstEnemyRow enemy,
                             UpgradeRef upgrade, StatusEpisode episode) noexcept
{
    signal.source_entity_id = enemy.id.value;
    signal.status_episode_generation =
        enemy.cold.status_visual_episodes[static_cast<std::size_t>(episode)].generation;
    if (!upgrade.Valid()) return;
    BindUpgradeVisual(signal, upgrade, UpgradeVisualStage::Resolve, signal.upgrade_cast_id, enemy.id.value);
}

}
