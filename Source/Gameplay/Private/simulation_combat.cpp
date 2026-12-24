#include "simulation_combat_helpers.hpp"

#include <algorithm>
#include <cassert>
#include <limits>

namespace hs
{

using namespace gameplay_detail;

namespace
{

constexpr std::optional<UpgradeRef> CooldownUpgrade(SkillKind skill) noexcept
{
    switch (skill)
    {
    case SkillKind::PiercingShot: return PiercingShotUpgrade::CooldownMultiplier;
    case SkillKind::ExplosiveArrow: return ExplosiveArrowUpgrade::CooldownMultiplier;
    case SkillKind::RicochetArrow: return RicochetArrowUpgrade::CooldownMultiplier;
    default: return std::nullopt;
    }
}

float CooldownUpgradeMultiplier(const UpgradeRules &upgrades, SkillKind skill) noexcept
{
    switch (skill)
    {
    case SkillKind::PiercingShot: return upgrades.piercing_shot.cooldown_multiplier.cooldown_multiplier;
    case SkillKind::ExplosiveArrow: return upgrades.explosive_arrow.cooldown_multiplier.cooldown_multiplier;
    case SkillKind::RicochetArrow: return upgrades.ricochet_arrow.cooldown_multiplier.cooldown_multiplier;
    default: return 1.0f;
    }
}

constexpr DomainSignalKind SkillCastSignal(SkillKind skill) noexcept
{
    constexpr std::array<DomainSignalKind, kCombatSkillCount> signals{
        DomainSignalKind::BasicAttackImpact, DomainSignalKind::PiercingShotCast,
        DomainSignalKind::MultiShotCast, DomainSignalKind::ChargedShotCast,
        DomainSignalKind::ExplosiveArrowCast, DomainSignalKind::RicochetArrowCast,
        DomainSignalKind::ArrowRainCast, DomainSignalKind::TrapCast,
        DomainSignalKind::RetreatShotCast};
    return signals[static_cast<std::size_t>(skill)];
}

}

void GameSimulation::SimulationWorld::EmitUpgradeVisual(
    UpgradeRef upgrade, UpgradeVisualStage stage,
    Float2 position, Float2 direction, std::uint64_t cast_id,
    std::uint64_t owner_id, DomainSignalGeometry geometry)
{
    assert(upgrade.Valid());
    DomainSignal signal;
    signal.sequence = NextSimulationSequence(event_sequence);
    signal.tick = tick;
    signal.session_id = session_id;
    signal.kind = DomainSignalKind::UpgradeVisual;
    signal.position = {position.x, 1.05f, position.y};
    signal.direction = {direction.x, 0.0f, direction.y};
    signal.geometry = geometry;
    BindUpgradeVisual(signal, upgrade, stage, cast_id, owner_id);
    combat_state.domain_signals.push_back(signal);
}

void GameSimulation::SimulationWorld::EmitUpgradeSpawnVisual(UpgradeRef upgrade,
                                                             ConstProjectileRow projectile)
{
    EmitUpgradeVisual(upgrade, UpgradeVisualStage::Spawn, projectile.motion.position,
                      Normalize(projectile.motion.velocity),
                      projectile.combat.source.cast_id, projectile.id.value);
}

float GameSimulation::SimulationWorld::EffectiveAttack() const noexcept
{
    const auto index = static_cast<std::size_t>(StatKind::AttackPower);
    return rules.stats.base_attack_power *
           (1.0f + rules.stats.allocations[index].amount_per_point * actors.player.stats[index]) *
           (1.0f + PickupRewardBonus());
}

float GameSimulation::SimulationWorld::EffectiveAttackSpeed() const noexcept
{
    const auto index = static_cast<std::size_t>(StatKind::AttackSpeed);
    return rules.stats.base_basic_attack_rate_per_second *
           (1.0f + rules.stats.allocations[index].amount_per_point * actors.player.stats[index]);
}

void GameSimulation::SimulationWorld::RecordUpgradeEffect(UpgradeRef upgrade,
                         UpgradeEffectMetric metric,
                         std::uint64_t amount) noexcept
{
    if (!Metrics().detailed_balance_captured || !upgrade.Valid() || amount == 0) return;
    Metrics().upgrade_effects[static_cast<std::size_t>(upgrade.skill)][upgrade.index]
                           [static_cast<std::size_t>(metric)] += amount;
}

void GameSimulation::SimulationWorld::RecordRelicEffect(RelicKind relic, UpgradeEffectMetric metric,
                       std::uint64_t amount) noexcept
{
    if (relic >= RelicKind::Count || amount == 0) return;
    Metrics().relic_effects[static_cast<std::size_t>(relic)]
                         [static_cast<std::size_t>(metric)] += amount;
}

void GameSimulation::SimulationWorld::RecordUpgradeRelicSynergy(UpgradeRef upgrade,
                               RelicKind relic,
                               UpgradeRelicSynergyMetric metric,
                               std::uint64_t amount) noexcept
{
    if (!Metrics().detailed_balance_captured) return;
    if (!upgrade.Valid() || relic >= RelicKind::Count || amount == 0) return;
    auto entries = std::span(Metrics().upgrade_relic_synergies.data(),
                             Metrics().upgrade_relic_synergy_count);
    auto found = std::ranges::find_if(entries, [&](const auto &entry) {
        return entry.skill == upgrade.skill && entry.upgrade == upgrade.index &&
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
        entry->skill = upgrade.skill;
        entry->upgrade = upgrade.index;
        entry->relic = relic;
    }
    else
    {
        entry = &*found;
    }
    entry->metrics[static_cast<std::size_t>(metric)] += amount;
}

void GameSimulation::SimulationWorld::RecordBleedRelicSynergy(
    ConstEnemyRow enemy, RelicKind relic, UpgradeRelicSynergyMetric metric,
    std::uint64_t amount) noexcept
{
    std::array<std::array<bool, kUpgradeCount>, kCombatSkillCount> recorded{};
    for (const auto &bleed : std::span(enemy.status.bleeds).first(enemy.status.bleed_count))
    {
        const auto upgrade = bleed.source.Upgrade();
        if (!upgrade.Valid() ||
            std::exchange(recorded[static_cast<std::size_t>(upgrade.skill)][upgrade.index], true))
            continue;
        RecordUpgradeRelicSynergy(upgrade, relic, metric, amount);
    }
}

void GameSimulation::SimulationWorld::RecordUpgradeDamage(UpgradeRef upgrade,
                                                          std::uint64_t amount) noexcept
{
    if (!upgrade.Valid() || amount == 0) return;
    const auto skill = static_cast<std::size_t>(upgrade.skill);
    Metrics().upgrade_damage[skill][upgrade.index] += amount;
    ++Metrics().upgrade_triggers[skill][upgrade.index];
    RecordUpgradeEffect(upgrade, UpgradeEffectMetric::DamageAmplified, amount);
}

void GameSimulation::SimulationWorld::RecordUpgradeDisplacement(UpgradeRef upgrade,
                               Float2 before, Float2 after) noexcept
{
    if (!Metrics().detailed_balance_captured) return;
    RecordUpgradeEffect(upgrade, UpgradeEffectMetric::DisplacementMillimetres,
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
    const auto mask = actors.player.upgrades[static_cast<std::size_t>(skill)];
    auto ticks = static_cast<float>(Skill(skill).cooldown_ticks) * (1.0f - reduction);
    if (const auto upgrade = CooldownUpgrade(skill); upgrade && HasUpgrade(mask, *upgrade))
        ticks *= CooldownUpgradeMultiplier(rules.upgrades, skill);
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
    if (!Metrics().detailed_balance_captured) return;
    if (reduction > 0.0f)
    {
        const auto without_stat = static_cast<Tick>(std::llround(static_cast<double>(cooldown) / (1.0 - reduction)));
        Metrics().stat_utility[static_cast<std::size_t>(StatKind::CooldownReduction)] +=
            without_stat - std::min(without_stat, cooldown);
    }
    if (const auto upgrade = CooldownUpgrade(skill);
        upgrade && HasUpgrade(actors.player.upgrades[index], *upgrade))
    {
        const auto without_upgrade = std::max<Tick>(rules.stats.combat.minimum_cooldown_ticks,
            static_cast<Tick>(std::llround(Skill(skill).cooldown_ticks * (1.0f - reduction))));
        RecordUpgradeEffect(*upgrade, UpgradeEffectMetric::CooldownTicksSaved,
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

ProjectileRow GameSimulation::SimulationWorld::FireProjectile(const ProjectileSpec &spec)
{
    const auto &source = spec.source;
    const auto skill = source.skill;
    assert((spec.upgrade_mask & ~actors.player.upgrades[static_cast<std::size_t>(skill)]) == 0);
    const auto &definition = Skill(skill);
    const auto &ranged = rules.enemies[static_cast<std::size_t>(EnemyKind::Ranged)];
    const auto direction = Normalize(spec.direction);
    PreparedProjectile projectile;
    projectile.id = AllocateEntityId();
    auto &motion = projectile.motion;
    motion.position = motion.previous_position = motion.launch_position = spec.position;
    if (spec.player_owned)
    {
        motion.speed = definition.projectile_speed > 0.0f
                           ? definition.projectile_speed
                           : Skill(SkillKind::BasicAttack).projectile_speed;
        motion.remaining_range = definition.range;
        motion.radius = definition.collision_radius;
    }
    else
    {
        motion.speed = ranged.projectile_speed;
        motion.remaining_range = ranged.projectile_range;
        motion.radius = ranged.projectile_collision_radius;
    }
    motion.velocity = Multiply(direction, motion.speed);
    auto &combat = projectile.combat;
    combat.player_owned = spec.player_owned;
    combat.spawned_tick = tick;
    combat.damage = std::max(rules.stats.combat.minimum_final_damage, spec.damage);
    combat.source = source;
    combat.upgrade_mask = spec.upgrade_mask;
    combat.homing = spec.homing_target != 0;
    combat.homing_target = spec.homing_target;
    if (source.IsOriginal() || spec.upgrade_mask != 0)
    {
        combat.pierce_remaining = definition.pierce_count;
        if (skill == SkillKind::RicochetArrow) combat.bounce_remaining = definition.pierce_count;
        if (skill == SkillKind::ExplosiveArrow)
        {
            combat.explosion_radius = definition.area_radius;
            combat.explosion_damage = combat.damage;
        }
    }
    if (skill == SkillKind::BasicAttack && HasUpgrade(spec.upgrade_mask, BasicAttackUpgrade::AdditionalPierce))
        combat.pierce_remaining = static_cast<std::uint16_t>(
            combat.pierce_remaining + rules.upgrades.basic_attack.additional_pierce.additional_targets);
    if (skill == SkillKind::MultiShot && HasUpgrade(spec.upgrade_mask, MultiShotUpgrade::AdditionalPiercePerArrow))
        combat.pierce_remaining = static_cast<std::uint16_t>(
            combat.pierce_remaining + rules.upgrades.multishot.additional_pierce_per_arrow.additional_pierce);
    if (spec.player_owned && combat.explosion_radius <= 0.0f && combat.pierce_remaining != kUnlimitedPierce)
        combat.pierce_remaining = static_cast<std::uint16_t>(combat.pierce_remaining + HitStreakPierce());
    const auto defer_spawn = pipeline_phase == SimulationPhaseId::CastAttack ||
                             pipeline_phase == SimulationPhaseId::CollisionHit ||
                             pipeline_phase == SimulationPhaseId::DeathDrop;
    auto &storage = defer_spawn ? actors.pending_projectile_spawns : actors.projectiles;
    storage.push_back(std::move(projectile));
    if (spec.player_owned && source.IsOriginal() && skill != SkillKind::MultiShot)
    {
        const auto release_position = Add(spec.position, Multiply(direction, 0.65f));
        EmitVfx(DomainSignalKind::ArrowReleased, release_position, direction,
                1.0f, 1.05f, static_cast<std::uint8_t>(skill));
        if (skill != SkillKind::BasicAttack)
            EmitVfx(SkillCastSignal(skill), release_position, spec.direction, 1.0f, 1.1f);
    }
    else if (!spec.player_owned && source.enemy == static_cast<std::uint8_t>(EnemyKind::Ranged))
        EmitVfx(DomainSignalKind::RangedEnemyReleased,
                Add(spec.position, Multiply(direction, 0.5f)), spec.direction, 1.0f, 0.8f,
                source.enemy, spec.source_entity_id);
    RecordUpgradeEffect(source.Upgrade(), UpgradeEffectMetric::ProjectilesCreated);
    return storage.back();
}

std::optional<ProjectileRow> GameSimulation::SimulationWorld::FireTrackingArrow(
    const EffectSource &source, Float2 position, ConstEnemyRow target,
    float damage_coefficient, std::uint8_t upgrade_mask)
{
    if (ProjectileBudgetSpent())
    {
        QueueDamage(target.id.value, {.amount = EffectDamage(source, damage_coefficient), .source = source});
        return std::nullopt;
    }
    constexpr float kTrackingRangeMargin = 1.25f;
    const auto to_target = Subtract(target.motion.position, position);
    auto arrow = FireProjectile({.source = source,
                           .upgrade_mask = upgrade_mask,
                           .position = position,
                           .direction = Normalize(to_target),
                           .damage = EffectDamage(source, damage_coefficient),
                           .homing_target = target.id.value});
    arrow.motion.remaining_range = std::max(arrow.motion.remaining_range, Length(to_target) * kTrackingRangeMargin);
    return arrow;
}

AreaActor &GameSimulation::SimulationWorld::SpawnArea(const AreaSpec &spec)
{
    assert(!spec.source.IsPlayerSkill() ||
           (spec.upgrade_mask &
            ~actors.player.upgrades[static_cast<std::size_t>(spec.source.skill)]) == 0);
    AreaActor area;
    area.id = AllocateEntityId();
    area.kind = spec.kind;
    area.source = spec.source;
    area.upgrade_mask = spec.upgrade_mask;
    area.position = spec.position;
    area.direction = spec.direction;
    area.radius = spec.radius;
    area.half_length = spec.half_length;
    area.effect_radius = spec.effect_radius > 0.0f ? spec.effect_radius : spec.radius;
    area.damage = std::max(rules.stats.combat.minimum_final_damage, spec.damage);
    area.on_hit = spec.on_hit;
    area.pending_start_tick = tick;
    area.active_tick = area.next_tick = tick + spec.activation_delay;
    area.expires = area.active_tick + spec.duration;
    area.interval = spec.interval;
    auto &storage = pipeline_phase == SimulationPhaseId::CastAttack
                        ? actors.pending_area_spawns
                        : actors.areas;
    storage.push_back(area);
    RecordUpgradeEffect(spec.source.Upgrade(), UpgradeEffectMetric::AreasCreated);
    return storage.back();
}

void GameSimulation::SimulationWorld::ScheduleAction(const ScheduledAction &action)
{
    auto scheduled = action;
    if (combat_state.next_scheduled_sequence == std::numeric_limits<std::uint64_t>::max())
        throw std::overflow_error("Scheduled action ordering sequence exhausted.");
    scheduled.schedule_sequence = combat_state.next_scheduled_sequence++;
    const auto cast_id = action.source.cast_id;
    if (action.kind == ScheduledKind::Area)
    {
        scheduled.visual.started = tick;
        std::uint64_t identity = 14695981039346656037ull;
        for (const auto value : {cast_id, static_cast<std::uint64_t>(action.due),
                                std::uint64_t{0x4152524f57524149}})
            for (unsigned byte = 0; byte < 8; ++byte)
            {
                identity ^= (value >> (byte * 8)) & 255u;
                identity *= 1099511628211ull;
            }
        scheduled.visual.owner_id = identity ? identity : 1;
    }
    if (action.source.Is(ExplosiveArrowUpgrade::ThreeDelayedSatelliteBombs))
    {
        scheduled.visual.started = tick;
        scheduled.visual.owner_id = PendingSimulationSequence(event_sequence);
        for (const auto stage : {UpgradeVisualStage::Spawn, UpgradeVisualStage::Telegraph})
        {
            auto geometry = ExplosionGeometry(action.radius);
            geometry.source_id = scheduled.visual.owner_id;
            geometry.start_tick = tick;
            geometry.end_tick = action.due;
            EmitUpgradeVisual(action.source.Upgrade(), stage, action.position, {0.0f, 1.0f},
                              cast_id, scheduled.visual.owner_id, geometry);
            combat_state.domain_signals.back().position.y = 0.15f;
        }
    }
    combat_state.scheduled_actions.push_back(scheduled);
    combat_state.scheduled_actions_dirty = true;
}

void GameSimulation::SimulationWorld::QueueDamage(std::uint64_t target, const DamageSpec &spec)
{
    assert(target != 0);
    combat_state.combat.Enqueue({.sequence = ++damage_sequence,
                                 .target = target,
                                 .amount = std::max(rules.stats.combat.minimum_final_damage, spec.amount),
                                 .source = spec.source,
                                 .status = spec.status,
                                 .amplification = spec.amplification,
                                 .area = spec.area,
                                 .area_resonance = spec.area_resonance});
}

void GameSimulation::SimulationWorld::QueueAreaDamage(Float2 position, float radius, const DamageSpec &spec)
{
    if (spec.source.generation > 0)
    {
        if (combat_state.derived_explosions >= rules.stats.combat.explosions_per_tick)
        {
            combat_state.deferred_explosions.push_back({position, radius, spec});
            return;
        }
        ++combat_state.derived_explosions;
    }
    auto &rows = combat_state.area_query.rows;
    CollectEnemies(position, radius, combat_state.area_query);
    const auto inside = [&](std::size_t row) {
        const auto enemy = actors.enemies[row];
        return !enemy.life.dead && DistanceSquared(position, enemy.motion.position) <= radius * radius;
    };
    auto damage = spec;
    if (OwnsRelic(RelicKind::AreaResonance))
        damage.area_resonance = AreaResonanceBonus(
            static_cast<std::size_t>(std::ranges::count_if(rows, inside)));
    for (const auto row : rows)
        if (inside(row)) QueueDamage(actors.enemies[row].id.value, damage);
}

void GameSimulation::SimulationWorld::ReleaseDeferredExplosions()
{
    combat_state.derived_explosions = 0;
    auto &deferred = combat_state.deferred_explosions;
    const auto released = std::min<std::size_t>(deferred.size(), rules.stats.combat.explosions_per_tick);
    for (std::size_t index = 0; index < released; ++index)
    {
        const auto explosion = deferred[index];
        QueueAreaDamage(explosion.position, explosion.radius, explosion.damage);
    }
    deferred.erase(deferred.begin(), deferred.begin() + static_cast<std::ptrdiff_t>(released));
}

void GameSimulation::SimulationWorld::QueuePlayerDamage(const PlayerDamageSpec &spec)
{
    if (tick < actors.player.revive_invulnerable_until)
    {
        RecordRelicEffect(RelicKind::OnceRevive, UpgradeEffectMetric::DamagePrevented,
                          static_cast<std::uint64_t>(std::max(0, spec.amount)));
        return;
    }
    combat_state.combat.Enqueue({.sequence = ++damage_sequence,
                                 .target = kPlayerDamageTarget,
                                 .amount = std::max(rules.stats.combat.minimum_final_damage, spec.amount),
                                 .source = spec.source,
                                 .incoming_direction = spec.incoming_direction,
                                 .impact_position = spec.impact_position,
                                 .shockwave_contact = spec.shockwave_contact});
}

}
