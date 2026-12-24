#include "simulation_combat_helpers.hpp"

#include <algorithm>

namespace hs
{

using namespace gameplay_detail;

namespace
{

DomainSignalGeometry AreaGeometry(const AreaActor &area, float radius, Tick start, Tick end) noexcept
{
    auto geometry = ExplosionGeometry(radius);
    geometry.start_tick = start;
    geometry.end_tick = end;
    geometry.source_id = area.id.value;
    return geometry;
}

bool InSafeGap(const AreaActor &ring, Float2 delta) noexcept
{
    if (ring.safe_gap_count == 0) return false;
    auto angle = std::atan2(delta.y, delta.x) * 180.0f / kPi;
    if (angle < 0.0f) angle += 360.0f;
    const auto spacing = 360.0f / ring.safe_gap_count;
    const auto offset = static_cast<float>(ring.source.cast_id % 360);
    const auto nearest_gap = std::fmod(angle - offset + spacing * 0.5f + 360.0f, spacing) - spacing * 0.5f;
    return std::abs(nearest_gap) <= ring.safe_gap_degrees * 0.5f;
}

}

template <typename Visitor>
void GameSimulation::SimulationWorld::ForEachEnemyInArea(const AreaActor &area, Visitor &&visitor)
{
    auto &query = combat_state.area_query;
    if (area.half_length <= 0.0f)
    {
        CollectEnemies(area.position, area.radius, query);
        for (const auto row : query.rows)
        {
            auto enemy = actors.enemies[row];
            if (!enemy.life.dead &&
                DistanceSquared(area.position, enemy.motion.position) <= area.radius * area.radius)
                visitor(enemy);
        }
        return;
    }
    const auto from = Subtract(area.position, Multiply(area.direction, area.half_length));
    const auto to = Add(area.position, Multiply(area.direction, area.half_length));
    const auto margin = area.radius + MaximumEnemyCollisionRadius(rules);
    CollectEnemies({std::min(from.x, to.x) - margin, std::min(from.y, to.y) - margin},
                   {std::max(from.x, to.x) + margin, std::max(from.y, to.y) + margin}, query);
    for (const auto row : query.rows)
    {
        auto enemy = actors.enemies[row];
        if (!enemy.life.dead && SegmentCircle(from, to, enemy.motion.position,
                                              area.radius + EnemyCollisionRadius(rules, enemy.life)))
            visitor(enemy);
    }
}

std::size_t GameSimulation::SimulationWorld::CountEnemiesInArea(const AreaActor &area)
{
    std::size_t count{};
    ForEachEnemyInArea(area, [&](EnemyRow) { ++count; });
    return count;
}

Float2 GameSimulation::SimulationWorld::PullEnemy(EnemyRow enemy, Float2 center, float maximum_distance,
                                                  UpgradeRef upgrade)
{
    const auto before = enemy.motion.position;
    const auto delta = Subtract(center, before);
    const auto displacement = Multiply(Normalize(delta), std::min(maximum_distance, Length(delta)));
    QueueEnemyDisplacement(enemy, displacement);
    RecordUpgradeDisplacement(upgrade, before, Add(before, displacement));
    return displacement;
}

void GameSimulation::SimulationWorld::AreaTickPhase()
{
    combat_state.pending_fire_areas.clear();
    const auto initial_area_count = actors.areas.size();
    for (std::size_t index = 0; index < initial_area_count; ++index)
    {
        auto &area = actors.areas[index];
        if (area.dead || tick < area.active_tick || tick < area.next_tick) continue;
        if (area.kind == AreaKind::Trap)
        {
            TickTrap(area);
            continue;
        }
        const auto arrow_rain = area.source.skill == SkillKind::ArrowRain && area.source.IsOriginal();
        if (area.kind == AreaKind::EnemyDamage) TickEnemyArea(area);
        else if (area.kind == AreaKind::Slow) TickSlowArea(area);
        else if (arrow_rain) TickArrowRain(area);
        else TickDamageArea(area);
        ++area.trigger_count;
        area.next_tick += area.interval;
        if (area.next_tick < area.expires) continue;
        area.dead = true;
        if (arrow_rain && HasUpgrade(area.upgrade_mask, ArrowRainUpgrade::ExtendAreaAndLeaveSlow))
        {
            const auto &slow = rules.upgrades.arrow_rain.extend_area_and_leave_slow;
            SpawnArea({.kind = AreaKind::Slow,
                       .source = area.source.Child(ArrowRainUpgrade::ExtendAreaAndLeaveSlow),
                       .position = area.position,
                       .radius = area.radius,
                       .on_hit = {.slow_reduction = slow.post_area_slow_fraction,
                                  .slow_duration = slow.post_area_slow_duration_ticks},
                       .duration = slow.post_area_duration_ticks});
        }
    }
    SpawnPendingFireAreas();
}

void GameSimulation::SimulationWorld::TickEnemyArea(const AreaActor &area)
{
    const auto delta = Subtract(actors.player.position, area.position);
    if (area.ring_outer_radius > 0.0f)
    {
        const auto duration = std::max<Tick>(area.expires - area.active_tick, 1);
        const auto progress = std::clamp(static_cast<float>(tick - area.active_tick) /
                                             static_cast<float>(duration), 0.0f, 1.0f);
        const auto radius = std::lerp(area.ring_inner_radius, area.ring_outer_radius, progress);
        if (!InSafeGap(area, delta) && std::abs(Length(delta) - radius) <= area.ring_half_width &&
            IncrementAreaHit(area.id.value, kPlayerDamageTarget) == 1)
            QueuePlayerDamage({.amount = area.damage,
                               .source = area.source,
                               .incoming_direction = Normalize(delta),
                               .impact_position = actors.player.position,
                               .shockwave_contact = true});
        return;
    }
    if (area.source.enemy >= kBossTelemetryBase && area.source.enemy != kNoSource)
        EmitVfx(DomainSignalKind::BossAreaTicked, area.position, {}, 1.0f, 0.12f, 0, 0,
                AreaGeometry(area, area.radius, tick, tick));
    if (LengthSquared(delta) <= area.radius * area.radius)
        QueuePlayerDamage({.amount = area.damage,
                           .source = area.source,
                           .incoming_direction = Normalize(delta)});
}

void GameSimulation::SimulationWorld::TickTrap(AreaActor &area)
{
    if (tick == area.active_tick)
        EmitVfx(DomainSignalKind::TrapArmed, area.position, {}, area.radius / 2.0f, 0.12f);
    const auto target = NearestEnemy(area.position, area.radius);
    if (!target) return;
    const auto &upgrades = rules.upgrades.trap;
    const auto mask = area.upgrade_mask;
    const auto cast_id = area.source.cast_id;
    const auto pulls = HasUpgrade(mask, TrapUpgrade::PreExplosionPullAndSlow);
    DamageSpec explosion{.amount = area.damage,
                         .source = area.source,
                         .status = area.on_hit,
                         .area = {area.id.value, area.position}};
    bool pulled_enemy{};
    if (pulls)
    {
        const auto &pull = upgrades.pre_explosion_pull_and_slow;
        explosion.status.slow_reduction = pull.slow_fraction;
        explosion.status.slow_duration = pull.slow_duration_ticks;
        EmitVfx(DomainSignalKind::Pull, area.position, {}, area.effect_radius, 0.12f);
        CollectEnemies(area.position, area.effect_radius, combat_state.area_query);
        for (const auto row : combat_state.area_query.rows)
        {
            auto enemy = actors.enemies[row];
            if (enemy.life.dead || enemy.life.boss ||
                DistanceSquared(area.position, enemy.motion.position) >
                    area.effect_radius * area.effect_radius)
                continue;
            const auto displacement = PullEnemy(enemy, area.position, pull.pull_radius,
                                                TrapUpgrade::PreExplosionPullAndSlow);
            pulled_enemy |= LengthSquared(displacement) > kVisibleDisplacementSquared;
        }
    }
    if (HasUpgrade(mask, TrapUpgrade::TriggerMarkOtherActiveDamage))
    {
        constexpr UpgradeRef upgrade = TrapUpgrade::TriggerMarkOtherActiveDamage;
        const auto &mark = upgrades.trigger_mark_other_active_damage;
        ApplyMark(*target, upgrade, mark.mark_explosion_damage_multiplier, mark.mark_duration_ticks);
        RecordUpgradeEffect(upgrade, UpgradeEffectMetric::ExplosionsCreated);
        QueueDamage(target->id.value, {.amount = EffectDamage(area.source, mark.immediate_damage_multiplier),
                                       .source = area.source.Child(upgrade)});
    }
    if (HasUpgrade(mask, TrapUpgrade::TriggerBleed))
        explosion.status.bleed_stacks = static_cast<std::uint8_t>(upgrades.trigger_bleed.bleed_stacks);
    if (HasUpgrade(mask, TrapUpgrade::TriggerBurnAndFireArea))
    {
        explosion.status.burn = true;
        combat_state.pending_fire_areas.push_back(
            {target->motion.position, area.source.Child(TrapUpgrade::TriggerBurnAndFireArea)});
    }
    const auto reactivates = HasUpgrade(mask, TrapUpgrade::SingleReactivation);
    if (reactivates && area.trigger_count > 0)
        explosion.source = area.source.WithUpgrade(TrapUpgrade::SingleReactivation);
    QueueAreaDamage(area.position, area.effect_radius, explosion);
    EmitVfx(DomainSignalKind::TrapDamaged, area.position, {}, 1.0f, 0.28f,
            static_cast<std::uint8_t>(area.source.skill), area.id.value,
            AreaGeometry(area, area.radius, tick, tick));
    combat_state.domain_signals.back().upgrade_cast_id = cast_id;
    combat_state.domain_signals.back().upgrade_owner_id = area.id.value;
    if (++area.trigger_count == 1 && reactivates)
    {
        area.next_tick = tick + upgrades.single_reactivation.reactivation_delay_ticks;
        area.pending_start_tick = tick;
        EmitUpgradeVisual(TrapUpgrade::SingleReactivation, UpgradeVisualStage::Resolve, area.position, {},
                          cast_id, area.id.value, AreaGeometry(area, area.effect_radius, tick, area.next_tick));
    }
    else
    {
        area.dead = true;
    }
    if (pulled_enemy)
        EmitUpgradeVisual(TrapUpgrade::PreExplosionPullAndSlow, UpgradeVisualStage::Resolve, area.position, {},
                          cast_id, area.id.value, AreaGeometry(area, area.effect_radius, tick, tick));
    EmitVfx(DomainSignalKind::TrapTriggered, area.position, {}, area.effect_radius, 0.025f, 0, 0,
            ExplosionGeometry(area.effect_radius));
}

void GameSimulation::SimulationWorld::TickSlowArea(const AreaActor &area)
{
    ForEachEnemyInArea(area, [&](EnemyRow enemy) {
        ApplySlow(enemy, area.on_hit.slow_reduction, area.on_hit.slow_duration, area.source);
    });
}

void GameSimulation::SimulationWorld::TickArrowRain(const AreaActor &area)
{
    const auto &upgrades = rules.upgrades.arrow_rain;
    const auto mask = area.upgrade_mask;
    const auto cast_id = area.source.cast_id;
    EmitVfx(area.trigger_count == 0 ? DomainSignalKind::ArrowRainImpact : DomainSignalKind::ArrowRainPulse,
            area.position, {}, area.radius / 4.0f, 0.12f, 0, 0,
            AreaGeometry(area, area.radius, area.active_tick, area.expires));
    const auto &definition = Skill(SkillKind::ArrowRain);
    const auto extended = HasUpgrade(mask, ArrowRainUpgrade::ExtendAreaAndLeaveSlow) &&
                          area.trigger_count >= definition.duration_ticks / definition.tick_interval_ticks;
    if (extended)
        RecordUpgradeEffect(ArrowRainUpgrade::ExtendAreaAndLeaveSlow,
                            UpgradeEffectMetric::DurationTicksAdded, area.interval);
    const auto source = extended ? area.source.WithUpgrade(ArrowRainUpgrade::ExtendAreaAndLeaveSlow)
                                 : area.source;
    const auto pulls = area.trigger_count == 0 && HasUpgrade(mask, ArrowRainUpgrade::FirstDamageTickPull);
    const auto burns = HasUpgrade(mask, ArrowRainUpgrade::ApplyBurnAndCreateFireAreas);
    const auto fire_source = area.source.Child(ArrowRainUpgrade::ApplyBurnAndCreateFireAreas);
    auto &runtime = FindOrCreateCastRuntime(cast_id, SkillKind::ArrowRain);
    const auto resonance = OwnsRelic(RelicKind::AreaResonance)
                               ? AreaResonanceBonus(CountEnemiesInArea(area)) : 0.0f;
    bool pull_cue_emitted{};
    ForEachEnemyInArea(area, [&](EnemyRow enemy) {
        if (pulls && !enemy.life.boss)
        {
            const auto before = enemy.motion.position;
            const auto displacement = PullEnemy(enemy, area.position,
                                                upgrades.first_damage_tick_pull.pull_radius,
                                                ArrowRainUpgrade::FirstDamageTickPull);
            if (LengthSquared(displacement) > kVisibleDisplacementSquared)
            {
                if (!std::exchange(pull_cue_emitted, true))
                    EmitVfx(DomainSignalKind::Pull, area.position, {}, area.radius, 0.12f);
                const auto destination = Add(before, displacement);
                DomainSignalGeometry geometry{};
                geometry.kind = DomainSignalGeometryKind::Line;
                geometry.width = 0.12f;
                geometry.source_id = enemy.id.value;
                geometry.end_position = {destination.x, 1.05f, destination.y};
                EmitUpgradeVisual(ArrowRainUpgrade::FirstDamageTickPull, UpgradeVisualStage::Resolve,
                                  before, Normalize(displacement), cast_id, enemy.id.value, geometry);
            }
        }
        const auto hit_count = IncrementAreaHit(area.id.value, enemy.id.value);
        if (burns) ApplyBurnIfAbsent(enemy, fire_source);
        DamageSpec hit{.amount = area.damage, .source = source, .status = area.on_hit,
                       .area_resonance = resonance};
        if (HasUpgrade(mask, ArrowRainUpgrade::ThirdAreaHitBleed) &&
            hit_count % upgrades.third_area_hit_bleed.hit_ordinal == 0)
            hit.status.bleed_stacks = static_cast<std::uint8_t>(upgrades.third_area_hit_bleed.bleed_stacks);
        QueueDamage(enemy.id.value, hit);
        if (burns && enemy.status.burn &&
            runtime.spawn_count < upgrades.apply_burn_and_create_fire_areas.maximum_areas_per_cast)
        {
            combat_state.pending_fire_areas.push_back({enemy.motion.position, fire_source});
            ++runtime.spawn_count;
        }
    });
    if (HasUpgrade(mask, ArrowRainUpgrade::TrackingArrowEachDamageTick))
    {
        constexpr UpgradeRef upgrade = ArrowRainUpgrade::TrackingArrowEachDamageTick;
        const auto &tracking = upgrades.tracking_arrow_each_damage_tick;
        if (const auto target = NearestEnemy(area.position, tracking.search_radius))
            if (const auto arrow = FireTrackingArrow(area.source.Child(upgrade), area.position, *target,
                                                     tracking.damage_multiplier))
                EmitUpgradeSpawnVisual(upgrade, *arrow);
    }
}

void GameSimulation::SimulationWorld::TickDamageArea(const AreaActor &area)
{
    if (area.half_length <= 0.0f)
    {
        const auto explosive_fire = area.source.Is(ExplosiveArrowUpgrade::ExplosionLeavesBurningArea);
        const auto fire = explosive_fire || area.source.Is(TrapUpgrade::TriggerBurnAndFireArea) ||
                          area.source.Is(ArrowRainUpgrade::ApplyBurnAndCreateFireAreas);
        EmitVfx(fire ? DomainSignalKind::FireAreaPulse : DomainSignalKind::DamageAreaPulse,
                area.position, {}, area.radius / 1.5f, 0.12f, 0, 0,
                AreaGeometry(area, area.radius, area.active_tick, area.expires));
        if (explosive_fire)
            BindUpgradeVisual(combat_state.domain_signals.back(), area.source.Upgrade(),
                              UpgradeVisualStage::Resolve, area.source.cast_id, area.id.value);
    }
    const auto resonance = OwnsRelic(RelicKind::AreaResonance)
                               ? AreaResonanceBonus(CountEnemiesInArea(area)) : 0.0f;
    ForEachEnemyInArea(area, [&](EnemyRow enemy) {
        QueueDamage(enemy.id.value, {.amount = area.damage, .source = area.source, .status = area.on_hit,
                                     .area_resonance = resonance});
    });
}

void GameSimulation::SimulationWorld::SpawnPendingFireAreas()
{
    const auto spawn = [this](const CombatState::PendingFireArea &pending, float radius, Tick duration,
                              Tick interval, float damage_coefficient) {
        SpawnArea({.kind = AreaKind::Damage,
                   .source = pending.source,
                   .position = pending.position,
                   .radius = radius,
                   .damage = EffectDamage(pending.source, damage_coefficient),
                   .duration = duration,
                   .interval = interval});
    };
    for (const auto &pending : combat_state.pending_fire_areas)
    {
        if (pending.source.Is(TrapUpgrade::TriggerBurnAndFireArea))
        {
            const auto &fire = rules.upgrades.trap.trigger_burn_and_fire_area;
            spawn(pending, fire.area_radius, fire.area_duration_ticks, fire.tick_interval_ticks,
                  fire.damage_multiplier_per_tick);
        }
        else
        {
            const auto &fire = rules.upgrades.arrow_rain.apply_burn_and_create_fire_areas;
            spawn(pending, fire.radius, fire.duration_ticks, fire.tick_interval_ticks,
                  fire.damage_multiplier_per_tick);
        }
    }
}

}
