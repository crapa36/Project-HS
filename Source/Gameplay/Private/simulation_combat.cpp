#include "simulation_combat_helpers.hpp"

#include <algorithm>
#include <cassert>
#include <limits>

namespace hs
{

using namespace gameplay_detail;

void GameSimulation::SimulationWorld::EmitUpgradeVisual(
    SkillKind skill, std::uint8_t ordinal, UpgradeVisualStage stage,
    Float2 position, Float2 direction, std::uint64_t cast_id,
    std::uint64_t owner_id, DomainSignalGeometry geometry)
{
    assert(ordinal >= 1 && ordinal <= kUpgradeCount);
    DomainSignal signal;
    signal.sequence = NextSimulationSequence(event_sequence);
    signal.tick = tick;
    signal.session_id = session_id;
    signal.kind = DomainSignalKind::UpgradeVisual;
    signal.position = {position.x, 1.05f, position.y};
    signal.direction = {direction.x, 0.0f, direction.y};
    signal.upgrade_skill = static_cast<std::uint8_t>(skill);
    signal.upgrade_index = static_cast<std::uint8_t>(ordinal - 1u);
    signal.upgrade_stage = stage;
    signal.upgrade_cast_id = cast_id;
    signal.upgrade_owner_id = owner_id;
    signal.geometry = geometry;
    combat_state.domain_signals.push_back(signal);
}

float GameSimulation::SimulationWorld::EffectiveAttack() const noexcept
{
    const auto index = static_cast<std::size_t>(StatKind::AttackPower);
    const auto pickup_bonus = tick < actors.player.pickup_reward_until
                                  ? rules.relics.pickup_reward.attack_power_fraction
                                  : 0.0f;
    return rules.stats.base_attack_power *
           (1.0f + rules.stats.allocations[index].amount_per_point * actors.player.stats[index]) *
           (1.0f + pickup_bonus);
}

float GameSimulation::SimulationWorld::EffectiveAttackSpeed() const noexcept
{
    const auto index = static_cast<std::size_t>(StatKind::AttackSpeed);
    return rules.stats.base_basic_attack_rate_per_second *
           (1.0f + rules.stats.allocations[index].amount_per_point * actors.player.stats[index]);
}

void GameSimulation::SimulationWorld::RecordUpgradeEffect(SkillKind skill, std::uint8_t upgrade,
                         UpgradeEffectMetric metric,
                         std::uint64_t amount) noexcept
{
    if (!Metrics().detailed_balance_captured ||
        skill >= SkillKind::Count || upgrade >= kUpgradeCount || amount == 0) return;
    Metrics().upgrade_effects[static_cast<std::size_t>(skill)][upgrade]
                           [static_cast<std::size_t>(metric)] += amount;
}

void GameSimulation::SimulationWorld::RecordRelicEffect(RelicKind relic, UpgradeEffectMetric metric,
                       std::uint64_t amount) noexcept
{
    if (relic >= RelicKind::Count || amount == 0) return;
    Metrics().relic_effects[static_cast<std::size_t>(relic)]
                         [static_cast<std::size_t>(metric)] += amount;
}

void GameSimulation::SimulationWorld::RecordUpgradeRelicSynergy(SkillKind skill, std::uint8_t upgrade,
                               RelicKind relic,
                               UpgradeRelicSynergyMetric metric,
                               std::uint64_t amount) noexcept
{
    if (!Metrics().detailed_balance_captured) return;
    if (skill >= SkillKind::Count || upgrade >= kUpgradeCount ||
        relic >= RelicKind::Count || amount == 0)
        return;
    auto entries = std::span(Metrics().upgrade_relic_synergies.data(),
                             Metrics().upgrade_relic_synergy_count);
    auto found = std::ranges::find_if(entries, [&](const auto &entry) {
        return entry.skill == skill && entry.upgrade == upgrade &&
               entry.relic == relic;
    });
    UpgradeRelicSynergyTelemetry *entry{};
    if (found == entries.end())
    {
        if (Metrics().upgrade_relic_synergy_count ==
            Metrics().upgrade_relic_synergies.size())
            return;
        entry = &Metrics().upgrade_relic_synergies[
            Metrics().upgrade_relic_synergy_count++];
        entry->skill = skill;
        entry->upgrade = upgrade;
        entry->relic = relic;
    }
    else
    {
        entry = &*found;
    }
    entry->metrics[static_cast<std::size_t>(metric)] += amount;
}

void GameSimulation::SimulationWorld::RecordUpgradeDamage(SkillKind skill, std::uint8_t upgrade,
                         std::uint64_t amount) noexcept
{
    if (skill >= SkillKind::Count || upgrade >= kUpgradeCount || amount == 0)
        return;
    Metrics().upgrade_damage[static_cast<std::size_t>(skill)][upgrade] += amount;
    ++Metrics().upgrade_triggers[static_cast<std::size_t>(skill)][upgrade];
    RecordUpgradeEffect(skill, upgrade, UpgradeEffectMetric::DamageAmplified,
                        amount);
}

void GameSimulation::SimulationWorld::RecordUpgradeDisplacement(SkillKind skill, std::uint8_t upgrade,
                               Float2 before, Float2 after) noexcept
{
    if (!Metrics().detailed_balance_captured) return;
    RecordUpgradeEffect(
        skill, upgrade, UpgradeEffectMetric::DisplacementMillimetres,
        static_cast<std::uint64_t>(std::llround(
            Length(Subtract(after, before)) * 1000.0f)));
}

void GameSimulation::SimulationWorld::QueueEnemyDisplacement(
    EnemyRow enemy, Float2 displacement) noexcept
{
    constexpr Tick kDisplacementTicks = 8;
    const auto remaining = Multiply(enemy.motion.displacement_per_tick,
                                    static_cast<float>(enemy.motion.displacement_ticks));
    enemy.motion.displacement_per_tick = Multiply(Add(remaining, displacement),
                                           1.0f / kDisplacementTicks);
    enemy.motion.displacement_ticks = kDisplacementTicks;
}

bool GameSimulation::SimulationWorld::HoldsSelfDestructWindup(ConstEnemyRow enemy) noexcept
{
    return enemy.life.kind == EnemyKind::Suicide && enemy.action.attacking;
}

float GameSimulation::SimulationWorld::EffectiveMagnetRadius() const noexcept
{
    const auto index = static_cast<std::size_t>(StatKind::MagnetRadius);
    return rules.stats.base_magnet_radius_m +
           rules.stats.allocations[index].amount_per_point * actors.player.stats[index];
}

std::size_t GameSimulation::SimulationWorld::EnemyTelemetryIndex(ConstEnemyRow enemy) noexcept
{
    return enemy.life.boss ? 3u + static_cast<std::size_t>(*enemy.life.boss)
                      : static_cast<std::size_t>(enemy.life.kind);
}

float GameSimulation::SimulationWorld::CooldownReduction() const noexcept
{
    constexpr auto index = static_cast<std::size_t>(StatKind::CooldownReduction);
    return rules.stats.allocations[index].amount_per_point * actors.player.stats[index];
}

Tick GameSimulation::SimulationWorld::EffectiveCooldownTicks(SkillKind skill, float reduction) const noexcept
{
    const auto index = static_cast<std::size_t>(skill);
    auto ticks = static_cast<float>(rules.skills[index].cooldown_ticks);
    ticks *= 1.0f - reduction;
    if (HasUpgrade(actors.player.upgrades[index], 8))
    {
        const auto multiplier =
            skill == SkillKind::PiercingShot
                ? rules.upgrades.piercing_shot.cooldown_multiplier.cooldown_multiplier
                : skill == SkillKind::ExplosiveArrow
                      ? rules.upgrades.explosive_arrow.cooldown_multiplier.cooldown_multiplier
                      : skill == SkillKind::RicochetArrow
                            ? rules.upgrades.ricochet_arrow.cooldown_multiplier.cooldown_multiplier
                            : 1.0f;
        ticks *= multiplier;
    }
    return std::max<Tick>(rules.stats.combat.minimum_cooldown_ticks,
                          static_cast<Tick>(std::llround(ticks)));
}

void GameSimulation::SimulationWorld::StartSkillCooldown(SkillKind skill) noexcept
{
    const auto index = static_cast<std::size_t>(skill);
    const float reduction = CooldownReduction();
    const Tick cooldown = EffectiveCooldownTicks(skill, reduction);
    actors.player.cooldowns[index - 1] = cooldown + 1;
    if (Metrics().CapturesAttackCounts()) ++Metrics().skill_uses[index];
    if (reduction > 0.0f && Metrics().detailed_balance_captured)
    {
        const auto without_stat = static_cast<Tick>(std::llround(static_cast<double>(cooldown) / (1.0 - reduction)));
        Metrics().stat_utility[static_cast<std::size_t>(StatKind::CooldownReduction)] +=
            without_stat - std::min(without_stat, cooldown);
    }
    if (Metrics().detailed_balance_captured &&
        (skill == SkillKind::PiercingShot || skill == SkillKind::ExplosiveArrow || skill == SkillKind::RicochetArrow) &&
        HasUpgrade(actors.player.upgrades[index], 8))
    {
        const auto without_upgrade = std::max<Tick>(rules.stats.combat.minimum_cooldown_ticks,
            static_cast<Tick>(std::llround(rules.skills[index].cooldown_ticks * (1.0f - reduction))));
        RecordUpgradeEffect(skill, 7, UpgradeEffectMetric::CooldownTicksSaved,
                            without_upgrade - std::min(without_upgrade, cooldown));
    }
}

std::optional<EnemyRow> GameSimulation::SimulationWorld::FindEnemy(std::uint64_t id) noexcept
{
    const auto &ids = actors.enemies.ids;
    const auto found = std::ranges::lower_bound(ids, id, {}, &EntityId::value);
    if (found == ids.end() || found->value != id) return std::nullopt;
    return actors.enemies[static_cast<std::size_t>(found - ids.begin())];
}

std::optional<ConstEnemyRow> GameSimulation::SimulationWorld::FindEnemy(std::uint64_t id) const noexcept
{
    const auto &store = std::as_const(actors.enemies);
    const auto found = std::ranges::lower_bound(store.ids, id, {}, &EntityId::value);
    if (found == store.ids.end() || found->value != id) return std::nullopt;
    return store[static_cast<std::size_t>(found - store.ids.begin())];
}

ProjectileRow GameSimulation::SimulationWorld::FireProjectile(SkillKind skill, Float2 position, Float2 direction,
                                float coefficient, EffectOrigin origin,
                                std::uint64_t cast_id,
                                std::uint8_t applied_upgrade_mask,
                                bool player_owned,
                                std::uint8_t source_upgrade,
                                std::uint8_t source_relic,
                                std::uint8_t source_enemy,
                                std::uint64_t source_entity_id)
{
    assert(skill >= SkillKind::Count ||
           (applied_upgrade_mask &
            ~actors.player.upgrades[static_cast<std::size_t>(skill)]) == 0);
    const auto &definition = rules.skills[static_cast<std::size_t>(skill)];
    const auto &ranged = rules.enemies[static_cast<std::size_t>(EnemyKind::Ranged)];
    const auto projectile_speed =
        definition.projectile_speed > 0.0f
            ? definition.projectile_speed
            : rules.skills[static_cast<std::size_t>(SkillKind::BasicAttack)]
                  .projectile_speed;
    PreparedProjectile projectile;
    projectile.id = AllocateEntityId();
    projectile.combat.player_owned = player_owned;
    projectile.motion.position = projectile.motion.previous_position =
        projectile.motion.launch_position = position;
    projectile.combat.spawned_tick = tick;
    const auto normalized = Normalize(direction);
    projectile.motion.speed = player_owned ? projectile_speed : ranged.projectile_speed;
    projectile.motion.velocity = Multiply(normalized, projectile.motion.speed);
    projectile.motion.remaining_range = player_owned ? definition.range : ranged.projectile_range;
    projectile.motion.radius =
        player_owned ? definition.collision_radius : ranged.projectile_collision_radius;
    projectile.combat.damage = player_owned ? RoundFinalDamage(EffectiveAttack() * coefficient, rules)
                                     : RoundFinalDamage(coefficient, rules);
    projectile.combat.skill = skill;
    projectile.combat.upgrade_mask = applied_upgrade_mask;
    projectile.combat.origin = origin;
    projectile.combat.cast_id = cast_id;
    projectile.combat.source_upgrade = source_upgrade;
    projectile.combat.source_relic = source_relic;
    projectile.combat.source_enemy = source_enemy;
    const auto full_skill_effect = origin == EffectOrigin::Original ||
                                   applied_upgrade_mask != 0;
    projectile.combat.pierce_remaining = full_skill_effect ? definition.pierce_count : 0;
    if (skill == SkillKind::BasicAttack && HasUpgrade(projectile.combat.upgrade_mask, 2))
    {
        ++projectile.combat.pierce_remaining;
    }
    if (skill == SkillKind::MultiShot && HasUpgrade(projectile.combat.upgrade_mask, 3))
    {
        ++projectile.combat.pierce_remaining;
    }
    if (skill == SkillKind::RicochetArrow && full_skill_effect)
    {
        projectile.combat.bounce_remaining = definition.pierce_count;
    }
    if (skill == SkillKind::ExplosiveArrow && full_skill_effect)
    {
        projectile.combat.explosion_radius = definition.area_radius;
        projectile.combat.explosion_damage = projectile.combat.damage;
    }
    const auto defer_spawn = pipeline_phase == SimulationPhaseId::CastAttack ||
                             pipeline_phase == SimulationPhaseId::CollisionHit ||
                             pipeline_phase == SimulationPhaseId::DeathDrop;
    auto &storage = defer_spawn
                        ? actors.pending_projectile_spawns
                        : actors.projectiles;
    storage.push_back(std::move(projectile));
    if (player_owned && origin == EffectOrigin::Original &&
        skill < SkillKind::Count && skill != SkillKind::MultiShot)
    {
        EmitVfx(DomainSignalKind::ArrowReleased,
                Add(position, Multiply(normalized, 0.65f)), normalized,
                1.0f, 1.05f, static_cast<std::uint8_t>(skill));
    }
    if (player_owned && skill < SkillKind::Count &&
        skill != SkillKind::BasicAttack && skill != SkillKind::MultiShot &&
        origin == EffectOrigin::Original)
    {
        constexpr std::array<DomainSignalKind, kCombatSkillCount> effects{
            DomainSignalKind::BasicAttackImpact, DomainSignalKind::PiercingShotCast,
            DomainSignalKind::MultiShotCast, DomainSignalKind::ChargedShotCast,
            DomainSignalKind::ExplosiveArrowCast, DomainSignalKind::RicochetArrowCast,
            DomainSignalKind::ArrowRainCast, DomainSignalKind::TrapCast,
            DomainSignalKind::RetreatShotCast};
        const auto release_position = Add(position, Multiply(normalized, 0.65f));
        EmitVfx(effects[static_cast<std::size_t>(skill)], release_position, direction,
                1.0f, 1.1f);
    }
    else if (!player_owned && source_enemy ==
                                  static_cast<std::uint8_t>(EnemyKind::Ranged))
        EmitVfx(DomainSignalKind::RangedEnemyReleased,
                Add(position, Multiply(normalized, 0.5f)), direction, 1.0f, 0.8f,
                source_enemy, source_entity_id);
    RecordUpgradeEffect(skill, source_upgrade,
                        UpgradeEffectMetric::ProjectilesCreated);
    return storage.back();
}

AreaActor &GameSimulation::SimulationWorld::SpawnArea(AreaKind kind, SkillKind skill, Float2 position, float radius,
                     float coefficient, float duration, float activation_delay,
                     EffectOrigin origin, std::uint64_t cast_id,
                     std::uint8_t applied_upgrade_mask,
                     float slow_reduction, float slow_duration,
                     float effect_radius, bool applies_burn,
                     std::uint8_t source_upgrade,
                     std::uint8_t source_relic,
                     std::uint8_t source_enemy)
{
    assert(skill >= SkillKind::Count ||
           (applied_upgrade_mask &
            ~actors.player.upgrades[static_cast<std::size_t>(skill)]) == 0);
    AreaActor area;
    area.id = AllocateEntityId();
    area.kind = kind;
    area.position = position;
    area.radius = radius;
    area.effect_radius = effect_radius > 0.0f ? effect_radius : radius;
    area.damage = RoundFinalDamage(EffectiveAttack() * coefficient, rules);
    area.active_tick = tick + Seconds(activation_delay);
    area.pending_start_tick = tick;
    area.next_tick = area.active_tick;
    area.expires = area.active_tick + Seconds(duration);
    area.skill = skill;
    area.upgrade_mask = applied_upgrade_mask;
    area.origin = origin;
    area.cast_id = cast_id;
    area.source_upgrade = source_upgrade;
    area.source_relic = source_relic;
    area.source_enemy = source_enemy;
    area.slow_reduction = slow_reduction;
    area.slow_duration = Seconds(slow_duration);
    area.applies_burn = applies_burn;
    auto &storage = pipeline_phase == SimulationPhaseId::CastAttack
                        ? actors.pending_area_spawns
                        : actors.areas;
    storage.push_back(area);
    RecordUpgradeEffect(skill, source_upgrade,
                        UpgradeEffectMetric::AreasCreated);
    return storage.back();
}

void GameSimulation::SimulationWorld::ScheduleAction(const ScheduledAction &action)
{
    auto scheduled = action;
    if(combat_state.next_scheduled_sequence==std::numeric_limits<std::uint64_t>::max())
        throw std::overflow_error("Scheduled action ordering sequence exhausted.");
    scheduled.schedule_sequence=combat_state.next_scheduled_sequence++;
    if (action.kind == ScheduledKind::Area && action.skill == SkillKind::ArrowRain &&
        action.origin == EffectOrigin::Derived && action.source_upgrade == 0)
    {
        // Keep the actual schedule's identity/clock without allocating an
        // entity, emitting a success event, or changing damage/RNG state.
        scheduled.visual_started = tick;
        std::uint64_t identity = 14695981039346656037ull;
        for (const auto value : {action.cast_id, static_cast<std::uint64_t>(action.due),
                                std::uint64_t{0x4152524f57524149}})
            for (unsigned byte = 0; byte < 8; ++byte)
            {
                identity ^= (value >> (byte * 8)) & 255u;
                identity *= 1099511628211ull;
            }
        scheduled.visual_owner_id = identity ? identity : 1;
    }
    if (action.kind == ScheduledKind::Explosion && action.skill == SkillKind::ExplosiveArrow &&
        action.source_upgrade == 1)
    {
        scheduled.visual_started = tick;
        scheduled.visual_owner_id = PendingSimulationSequence(event_sequence);
        for (const auto stage : {UpgradeVisualStage::Spawn, UpgradeVisualStage::Telegraph})
        {
            DomainSignal signal;
            signal.sequence = NextSimulationSequence(event_sequence); signal.tick = tick; signal.session_id = session_id;
            signal.kind = DomainSignalKind::UpgradeVisual;
            signal.position = {action.position.x, .15f, action.position.y};
            signal.upgrade_skill = static_cast<std::uint8_t>(action.skill);
            signal.upgrade_index = action.source_upgrade; signal.upgrade_stage = stage;
            signal.upgrade_cast_id = action.cast_id; signal.upgrade_owner_id = scheduled.visual_owner_id;
            signal.geometry = ExplosionGeometry(action.radius);
            signal.geometry.source_id = scheduled.visual_owner_id;
            signal.geometry.start_tick = tick; signal.geometry.end_tick = action.due;
            combat_state.domain_signals.push_back(signal);
        }
    }
    combat_state.scheduled_actions.push_back(scheduled);
    combat_state.scheduled_actions_dirty=true;
}

void GameSimulation::SimulationWorld::QueueDamage(std::uint64_t target, std::int32_t amount, SkillKind skill,
                EffectOrigin origin, std::uint64_t cast_id,
                std::uint8_t bleed, bool burn,
                float slow, Tick slow_duration,
                std::uint8_t source_upgrade,
                std::uint8_t source_relic,
                std::uint8_t source_enemy,
                std::uint64_t originating_area_id, Float2 incoming_direction,
                bool shockwave_contact, Float2 impact_position)
{
    if (target == 0 && tick < actors.player.revive_invulnerable_until)
    {
        RecordRelicEffect(RelicKind::OnceRevive,
                          UpgradeEffectMetric::DamagePrevented,
                          static_cast<std::uint64_t>(std::max(0, amount)));
        return;
    }
    if (origin == EffectOrigin::DamageOverTime)
    {
        bleed = 0;
        burn = false;
        slow = 0.0f;
        slow_duration = 0;
    }
    combat_state.combat.Enqueue({++damage_sequence, target,
                  std::max(rules.stats.combat.minimum_final_damage, amount), skill,
                 origin, cast_id, source_upgrade, source_relic, source_enemy,
                 bleed, burn, slow, slow_duration, {}, {}, 0,
                 originating_area_id, incoming_direction, impact_position,
                 shockwave_contact});
}

void GameSimulation::SimulationWorld::QueueAreaDamage(Float2 position, float radius, std::int32_t damage, SkillKind skill,
                EffectOrigin origin, std::uint64_t cast_id,
                std::uint8_t bleed, bool burn,
                float slow, Tick slow_duration,
                std::uint8_t source_upgrade,
                std::uint8_t source_relic,
                std::uint64_t originating_area_id)
{
    CollectEnemies(position, radius, combat_state.area_query);
    for (const auto row : combat_state.area_query.rows)
    {
        const auto enemy = actors.enemies[row];
        if (!enemy.life.dead && DistanceSquared(position, enemy.motion.position) <= radius * radius)
        {
            QueueDamage(enemy.id.value, damage, skill, origin, cast_id, bleed, burn,
                       slow, slow_duration, source_upgrade, source_relic,
                       kNoSource, originating_area_id);
        }
    }
}

} // namespace hs
