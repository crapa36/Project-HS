#include "simulation_combat_helpers.hpp"

#include <algorithm>

namespace hs
{

using namespace gameplay_detail;

void GameSimulation::SimulationWorld::HandleRadialBasicAttack(Tick release_ticks, std::uint64_t cast_id)
{
    const auto &relic = rules.relics.radial_basic_attack;
    if (actors.player.basic_sequence % relic.cadence_interval != 0) return;
    EmitVfx(DomainSignalKind::RadialArrowsCast, actors.player.position,
            actors.player.aim, 1.0f, 0.15f);
    RecordRelicEffect(RelicKind::RadialBasicAttack,
                      UpgradeEffectMetric::Activations);
    RecordRelicEffect(RelicKind::RadialBasicAttack,
                      UpgradeEffectMetric::ProjectilesCreated,
                      relic.direction_count);
    for (std::uint32_t index = 0; index < relic.direction_count; ++index)
    {
        ScheduleAction({tick + release_ticks, ScheduledKind::Projectile,
                  SkillKind::BasicAttack, actors.player.position,
                  Rotate({0.0f, 1.0f}, index * 360.0f / relic.direction_count),
                  relic.damage_multiplier, 0.0f, 0.0f, 1, 0,
                  EffectOrigin::Derived, cast_id, kNoSource,
                  static_cast<std::uint8_t>(RelicKind::RadialBasicAttack)});
    }
}

void GameSimulation::SimulationWorld::HandleMovementEcho(Tick release_ticks, std::uint64_t cast_id)
{
    const auto &relic = rules.relics.movement_echo;
    if (actors.player.movement_since_echo < relic.required_distance) return;
    // CastAttack precedes Movement: tick-age is a completed movement sample
    // for positive ages. Age zero uses the current pre-movement position.
    const auto history_tick = tick > relic.position_history_age_ticks
                                  ? tick - relic.position_history_age_ticks : 0;
    const auto echo_position = relic.position_history_age_ticks == 0
                                  ? actors.player.position
                                  : actors.player_position_history[
                                        history_tick % actors.player_position_history.size()];
    RecordRelicEffect(RelicKind::MovementEcho, UpgradeEffectMetric::Activations);
    RecordRelicEffect(RelicKind::MovementEcho,
                      UpgradeEffectMetric::ProjectilesCreated);
    ScheduleAction({tick + release_ticks, ScheduledKind::Projectile,
              SkillKind::BasicAttack, echo_position, actors.player.aim,
              relic.damage_multiplier, 0.0f, 0.0f, 1, 0,
              EffectOrigin::Derived, cast_id, kNoSource,
              static_cast<std::uint8_t>(RelicKind::MovementEcho)});
    EmitVfx(DomainSignalKind::AfterimageArrowFired, echo_position,
            actors.player.aim, 1.0f, 0.3f,
            static_cast<std::uint8_t>(RelicKind::MovementEcho));
    actors.player.movement_since_echo = 0.0f;
}

void GameSimulation::SimulationWorld::HandleAlternatingSkills(SkillKind skill, std::size_t cooldown_index)
{
    const auto &relic = rules.relics.alternating_skills;
    if (actors.player.last_active == SkillKind::Count || actors.player.last_active == skill ||
        tick - actors.player.last_active_tick > relic.window_ticks) return;
    const auto before = actors.player.cooldowns[cooldown_index];
    actors.player.cooldowns[cooldown_index] -= static_cast<Tick>(
        actors.player.cooldowns[cooldown_index] * relic.cooldown_refund_fraction);
    EmitSignal(DomainSignalKind::CooldownRefunded, actors.player.position,
               static_cast<std::uint8_t>(RelicKind::AlternatingSkills));
    RecordRelicEffect(RelicKind::AlternatingSkills,
                      UpgradeEffectMetric::Activations);
    RecordRelicEffect(RelicKind::AlternatingSkills,
                      UpgradeEffectMetric::CooldownTicksSaved,
                      before - actors.player.cooldowns[cooldown_index]);
}

void GameSimulation::SimulationWorld::HandleDamageKnockback()
{
    if (tick < actors.player.damage_relic_ready) return;
    const auto &relic = rules.relics.damage_knockback;
    EmitVfx(DomainSignalKind::DamagePush, actors.player.position, {}, 1.0f, 0.15f);
    std::uint64_t affected{};
    CollectEnemiesWithin(actors.player.position, relic.radius, combat_state.knockback_query);
    for (const auto row : combat_state.knockback_query.rows)
    {
        auto enemy = actors.enemies[row];
        if (enemy.life.dead || enemy.life.boss ||
            DistanceSquared(actors.player.position, enemy.motion.position) >
                relic.radius * relic.radius) continue;
        const auto direction = Normalize(Subtract(enemy.motion.position, actors.player.position));
        const auto displacement = Multiply(direction, relic.push_distance);
        QueueEnemyDisplacement(enemy, displacement);
        BeginStatusEpisode(enemy, 2, tick);
        enemy.status.slows.push_back(
            {relic.slow_fraction, tick + relic.slow_duration_ticks,
             SkillKind::Count, kNoSource,
             static_cast<std::uint8_t>(RelicKind::DamageKnockback)});
        RecordRelicEffect(
            RelicKind::DamageKnockback,
            UpgradeEffectMetric::DisplacementMillimetres,
            static_cast<std::uint64_t>(std::llround(
                Length(displacement) * 1000.0f)));
        ++affected;
    }
    RecordRelicEffect(RelicKind::DamageKnockback,
                      UpgradeEffectMetric::Activations);
    RecordRelicEffect(RelicKind::DamageKnockback,
                      UpgradeEffectMetric::SlowApplications, affected);
    RecordRelicEffect(RelicKind::DamageKnockback,
                      UpgradeEffectMetric::SlowTargetTicks,
                      affected * relic.slow_duration_ticks);
    actors.player.damage_relic_ready = tick + relic.cooldown_ticks;
}

void GameSimulation::SimulationWorld::HandleCombatHitChain(const DamageCommand &event)
{
    if (event.skill >= SkillKind::Count ||
        event.origin != EffectOrigin::Original) return;
    const auto &relic = rules.relics.combat_hit_chain;
    ++actors.player.combat_hit_progress;
    if (actors.player.combat_hit_progress < relic.direct_hits_per_trigger) return;
    actors.player.combat_hit_progress -= relic.direct_hits_per_trigger;
    RecordRelicEffect(RelicKind::CombatHitChain,
                      UpgradeEffectMetric::Activations);
    if (relic.maximum_targets == 0) return;
    auto &query = combat_state.chain_query;
    CollectEnemies(actors.player.position, relic.search_radius, query);
    auto &candidates = combat_state.chain_candidates;
    candidates.clear();
    candidates.reserve(query.rows.size());
    const auto radius_squared = relic.search_radius * relic.search_radius;
    for (std::size_t ordinal = 0; ordinal < query.rows.size(); ++ordinal)
    {
        const auto candidate = actors.enemies[query.rows[ordinal]];
        if (candidate.life.dead || candidate.life.health <= 0) continue;
        const auto distance = DistanceSquared(actors.player.position,
                                               candidate.motion.position);
        if (distance <= radius_squared)
            candidates.push_back({distance, ordinal});
    }
    const auto farther_priority = [](const CombatState::ChainCandidate &a,
                                     const CombatState::ChainCandidate &b) {
        return a.distance_squared != b.distance_squared
            ? a.distance_squared > b.distance_squared
            : a.query_ordinal < b.query_ordinal;
    };
    std::make_heap(candidates.begin(), candidates.end(), farther_priority);
    std::size_t accepted_count{};
    while (accepted_count < relic.maximum_targets && !candidates.empty())
    {
        std::pop_heap(candidates.begin(), candidates.end(), farther_priority);
        const auto candidate = candidates.back();
        candidates.pop_back();
        const auto target = actors.enemies[query.rows[candidate.query_ordinal]];
        ++accepted_count;
        QueueDamage(target.id.value,
                   RoundFinalDamage(EffectiveAttack() * relic.damage_multiplier, rules),
                   SkillKind::Count, EffectOrigin::Derived, event.cast_id, 0,
                   false, 0.0f, 0, kNoSource,
                   static_cast<std::uint8_t>(RelicKind::CombatHitChain));
        EmitVfx(DomainSignalKind::CombatChainHit, target.motion.position,
                {}, 0.5f, 0.15f);
    }
    RecordRelicEffect(RelicKind::CombatHitChain,
                      UpgradeEffectMetric::ExtraTargetsHit, accepted_count);
}

void GameSimulation::SimulationWorld::HandleProjectileCadenceReward()
{
    const auto &relic = rules.relics.projectile_cadence_reward;
    if (++actors.player.projectile_cadence_progress < relic.hits_per_trigger) return;
    actors.player.projectile_cadence_progress -= relic.hits_per_trigger;
    std::uint64_t saved{};
    for (auto &cooldown : actors.player.cooldowns)
    {
        const auto reduction = std::min(cooldown, relic.cooldown_reduction_ticks);
        cooldown -= reduction;
        saved += reduction;
    }
    RecordRelicEffect(RelicKind::ProjectileCadenceReward,
                      UpgradeEffectMetric::Activations);
    EmitSignal(DomainSignalKind::RelicTriggered, actors.player.position,
               static_cast<std::uint8_t>(RelicKind::ProjectileCadenceReward));
    RecordRelicEffect(RelicKind::ProjectileCadenceReward,
                      UpgradeEffectMetric::CooldownTicksSaved, saved);
}

std::int32_t GameSimulation::SimulationWorld::ApplyIncomingDamageRelics(
    std::int32_t amount)
{
    constexpr auto hook_mask = RelicBit(RelicKind::PreDamageGuard) |
                               RelicBit(RelicKind::LowHealthSurvival);
    if ((actors.player.relic_mask & hook_mask) == 0) return amount;
    const auto reduce = [&](RelicKind relic, float reduction, Tick cooldown, Tick &ready) {
        if (tick < ready) return;
        const auto before_reduction = amount;
        amount = RoundFinalDamage(amount * (1.0f - reduction), rules);
        ready = tick + cooldown;
        RecordRelicEffect(relic, UpgradeEffectMetric::Activations);
        EmitSignal(DomainSignalKind::RelicTriggered, actors.player.position,
                   static_cast<std::uint8_t>(relic));
        RecordRelicEffect(relic, UpgradeEffectMetric::DamagePrevented,
                          static_cast<std::uint64_t>(before_reduction - amount));
    };
    if (HasRelic(actors.player.relic_mask, RelicKind::PreDamageGuard))
        reduce(RelicKind::PreDamageGuard,
               rules.relics.pre_damage_guard.damage_reduction_fraction,
               rules.relics.pre_damage_guard.cooldown_ticks,
               actors.player.pre_damage_guard_ready);
    if (HasRelic(actors.player.relic_mask, RelicKind::LowHealthSurvival) &&
        !(actors.player.health > actors.player.max_health *
                                 rules.relics.low_health_survival.health_threshold_fraction))
        reduce(RelicKind::LowHealthSurvival,
               rules.relics.low_health_survival.damage_reduction_fraction,
               rules.relics.low_health_survival.cooldown_ticks,
               actors.player.low_health_survival_ready);
    return amount;
}

void GameSimulation::SimulationWorld::HandleSlowSynergy(
    EnemyRow enemy, const DamageCommand &event)
{
    if (event.origin != EffectOrigin::Original || tick < enemy.cold.slow_synergy_ready ||
        !std::ranges::any_of(enemy.status.slows,
                             [this](const SlowEffect &slow) { return slow.expires > tick; }))
        return;
    const auto &relic = rules.relics.slow_synergy;
    enemy.cold.slow_synergy_ready = tick + relic.per_target_cooldown_ticks;
    QueueDamage(enemy.id.value,
                RoundFinalDamage(EffectiveAttack() * relic.damage_multiplier, rules),
                event.skill, EffectOrigin::Derived, event.cast_id, 0, false,
                0.0f, 0, event.source_upgrade,
                static_cast<std::uint8_t>(RelicKind::SlowSynergy));
    RecordRelicEffect(RelicKind::SlowSynergy, UpgradeEffectMetric::Activations);
    EmitSignal(DomainSignalKind::RelicTriggered, enemy.motion.position,
               static_cast<std::uint8_t>(RelicKind::SlowSynergy));
}

void GameSimulation::SimulationWorld::HandleAreaResonance(
    EnemyRow enemy, const DamageCommand &event)
{
    if (event.origin != EffectOrigin::Original || tick < actors.player.area_resonance_ready ||
        (event.skill != SkillKind::ArrowRain && event.skill != SkillKind::Trap))
        return;
    const auto &relic = rules.relics.area_resonance;
    actors.player.area_resonance_ready = tick + relic.cooldown_ticks;
    QueueDamage(enemy.id.value,
                RoundFinalDamage(EffectiveAttack() * relic.damage_multiplier, rules),
                event.skill, EffectOrigin::Derived, event.cast_id, 0, false,
                0.0f, 0, event.source_upgrade,
                static_cast<std::uint8_t>(RelicKind::AreaResonance));
    RecordRelicEffect(RelicKind::AreaResonance, UpgradeEffectMetric::Activations);
    EmitSignal(DomainSignalKind::RelicTriggered, enemy.motion.position,
               static_cast<std::uint8_t>(RelicKind::AreaResonance));
}

void GameSimulation::SimulationWorld::HandleBossPressure(
    EnemyRow enemy, const DamageCommand &event)
{
    if (!enemy.life.boss || event.origin != EffectOrigin::Original ||
        tick < enemy.cold.boss_pressure_ready)
        return;
    const auto &relic = rules.relics.boss_pressure;
    enemy.cold.boss_pressure_ready = tick + relic.per_target_cooldown_ticks;
    QueueDamage(enemy.id.value,
                RoundFinalDamage(EffectiveAttack() * relic.damage_multiplier, rules),
                event.skill, EffectOrigin::Derived, event.cast_id, 0, false,
                0.0f, 0, event.source_upgrade,
                static_cast<std::uint8_t>(RelicKind::BossPressure));
    RecordRelicEffect(RelicKind::BossPressure, UpgradeEffectMetric::Activations);
    EmitSignal(DomainSignalKind::RelicTriggered, enemy.motion.position,
               static_cast<std::uint8_t>(RelicKind::BossPressure));
}

void GameSimulation::SimulationWorld::HandleHitStreakReward(
    EnemyRow enemy, const DamageCommand &event)
{
    if (event.skill >= SkillKind::Count || event.origin != EffectOrigin::Original)
        return;
    const auto &relic = rules.relics.hit_streak_reward;
    if (++actors.player.hit_streak_progress < relic.direct_hits_per_trigger) return;
    actors.player.hit_streak_progress -= relic.direct_hits_per_trigger;
    QueueDamage(enemy.id.value,
                RoundFinalDamage(EffectiveAttack() * relic.damage_multiplier, rules),
                event.skill, EffectOrigin::Derived, event.cast_id, 0, false,
                0.0f, 0, event.source_upgrade,
                static_cast<std::uint8_t>(RelicKind::HitStreakReward));
    RecordRelicEffect(RelicKind::HitStreakReward, UpgradeEffectMetric::Activations);
    EmitSignal(DomainSignalKind::RelicTriggered, enemy.motion.position,
               static_cast<std::uint8_t>(RelicKind::HitStreakReward));
}

void GameSimulation::SimulationWorld::HandlePickupReward(PickupKind kind)
{
    if (kind != PickupKind::Experience && kind != PickupKind::Heal) return;
    actors.player.pickup_reward_until =
        std::max(actors.player.pickup_reward_until, tick + rules.relics.pickup_reward.duration_ticks);
    RecordRelicEffect(RelicKind::PickupReward, UpgradeEffectMetric::Activations);
    EmitSignal(DomainSignalKind::RelicTriggered, actors.player.position,
               static_cast<std::uint8_t>(RelicKind::PickupReward));
}

void GameSimulation::SimulationWorld::HandleBleedBurnExplosion(EnemyRow enemy,
                              const DamageCommand &event,
                              std::uint8_t source_upgrade)
{
    if (tick < enemy.cold.bleed_burn_ready) return;
    const auto &relic = rules.relics.bleed_burn_explosion;
    enemy.cold.bleed_burn_ready = tick + relic.per_target_cooldown_ticks;
    QueueAreaDamage(enemy.motion.position, relic.radius,
                RoundFinalDamage(EffectiveAttack() * relic.damage_multiplier, rules),
               event.skill, EffectOrigin::Derived, event.cast_id, 0,
               false, 0.0f, 0, source_upgrade,
               static_cast<std::uint8_t>(RelicKind::BleedBurnExplosion));
    EmitVfx(DomainSignalKind::BleedBurnExploded, enemy.motion.position,
            {}, 1.0f, 0.15f);
    RecordUpgradeRelicSynergy(
        event.skill, source_upgrade, RelicKind::BleedBurnExplosion,
        UpgradeRelicSynergyMetric::Activations);
    std::array<std::array<bool, kUpgradeCount>, kCombatSkillCount> recorded{};
    for (std::size_t bleed = 0; bleed < enemy.status.bleed_count; ++bleed)
    {
        const auto &source = enemy.status.bleeds[bleed];
        if (source.source_skill >= SkillKind::Count ||
            source.source_upgrade >= kUpgradeCount ||
            std::exchange(recorded[static_cast<std::size_t>(source.source_skill)]
                                  [source.source_upgrade], true)) continue;
        RecordUpgradeRelicSynergy(
            source.source_skill, source.source_upgrade,
            RelicKind::BleedBurnExplosion,
            UpgradeRelicSynergyMetric::Activations);
    }
}

void GameSimulation::SimulationWorld::HandleDifferentSkillTracker(EnemyRow enemy,
                                 const DamageCommand &event)
{
    if (event.skill <= SkillKind::BasicAttack ||
        event.skill >= SkillKind::Count ||
        event.origin != EffectOrigin::Original) return;
    const auto &relic = rules.relics.different_skill_tracker;
    if (enemy.cold.last_active_hit != SkillKind::Count &&
        enemy.cold.last_active_hit != event.skill &&
        tick - enemy.cold.last_active_hit_tick <= relic.window_ticks &&
        tick >= enemy.cold.different_skill_ready)
    {
        EmitVfxLine(DomainSignalKind::RelicChainLinked,
                    actors.player.position, enemy.motion.position);
        {
            auto arrow = FireProjectile(
                    event.skill, actors.player.position,
                    Normalize(Subtract(enemy.motion.position, actors.player.position)),
                    relic.damage_multiplier, EffectOrigin::Derived,
                    event.cast_id, 0, true, kNoSource,
                    static_cast<std::uint8_t>(RelicKind::DifferentSkillTracker));
            arrow.combat.homing = true;
            arrow.combat.homing_target = enemy.id.value;
            EmitVfx(DomainSignalKind::TrackingArrowFired, actors.player.position,
                    Normalize(Subtract(enemy.motion.position, actors.player.position)), 1.0f,
                    0.3f,
                    static_cast<std::uint8_t>(RelicKind::DifferentSkillTracker));
            RecordRelicEffect(RelicKind::DifferentSkillTracker,
                              UpgradeEffectMetric::Activations);
            RecordRelicEffect(RelicKind::DifferentSkillTracker,
                              UpgradeEffectMetric::ProjectilesCreated);
        }
        enemy.cold.different_skill_ready = tick + relic.per_target_cooldown_ticks;
    }
    enemy.cold.last_active_hit = event.skill;
    enemy.cold.last_active_hit_tick = tick;
}

void GameSimulation::SimulationWorld::HandleKillCooldownSurge()
{
    const auto &relic = rules.relics.kill_cooldown_surge;
    ++actors.player.kill_cooldown_progress;
    if (actors.player.kill_cooldown_progress < relic.kills_per_trigger) return;
    actors.player.kill_cooldown_progress -= relic.kills_per_trigger;
    std::uint64_t saved{};
    for (auto &cooldown : actors.player.cooldowns)
    {
        const auto before = cooldown;
        cooldown -= std::min<Tick>(cooldown, relic.cooldown_reduction_ticks);
        saved += before - cooldown;
    }
    RecordRelicEffect(RelicKind::KillCooldownSurge,
                      UpgradeEffectMetric::Activations);
    RecordRelicEffect(RelicKind::KillCooldownSurge,
                      UpgradeEffectMetric::CooldownTicksSaved, saved);
    EmitSignal(DomainSignalKind::CooldownSurged, actors.player.position,
               static_cast<std::uint8_t>(RelicKind::KillCooldownSurge));
}

void GameSimulation::SimulationWorld::HandleBasicKillTracker(EnemyRow enemy, CastRuntime *runtime)
{
    if (!runtime || runtime->skill != SkillKind::BasicAttack ||
        enemy.cold.last_damage_origin != EffectOrigin::Original) return;
    const auto &relic = rules.relics.basic_kill_tracker;
    if (runtime->basic_relic_triggers >=
        relic.maximum_triggers_per_attack) return;
    std::optional<EnemyRow> target{};
    auto best = relic.search_radius * relic.search_radius;
    for (auto candidate : actors.enemies)
    {
        if (candidate.life.dead || candidate.id.value == enemy.id.value) continue;
        const auto distance = DistanceSquared(enemy.motion.position, candidate.motion.position);
        if (distance < best &&
            !combat_state.cast_hit_index.contains(std::pair{runtime->cast_id, candidate.id.value}))
        {
            target.emplace(candidate);
            best = distance;
        }
    }
    if (!target) return;
    {
        auto arrow = FireProjectile(
                SkillKind::BasicAttack, enemy.motion.position,
                Normalize(Subtract(target->motion.position, enemy.motion.position)),
                relic.damage_multiplier, EffectOrigin::Derived,
                runtime->cast_id, 0, true, kNoSource,
                static_cast<std::uint8_t>(RelicKind::BasicKillTracker));
        arrow.combat.homing = true;
        arrow.combat.homing_target = target->id.value;
        EmitVfx(DomainSignalKind::TrackingArrowFired, enemy.motion.position,
                Normalize(Subtract(target->motion.position, enemy.motion.position)), 1.0f,
                0.3f,
                static_cast<std::uint8_t>(RelicKind::BasicKillTracker));
        ++runtime->basic_relic_triggers;
        RecordRelicEffect(RelicKind::BasicKillTracker,
                          UpgradeEffectMetric::Activations);
        RecordRelicEffect(RelicKind::BasicKillTracker,
                          UpgradeEffectMetric::ProjectilesCreated);
    }
}

void GameSimulation::SimulationWorld::HandleBleedKillHeal(ConstEnemyRow enemy)
{
    if (enemy.status.bleed_count == 0 || tick < actors.player.bleed_heal_ready) return;
    const auto &relic = rules.relics.bleed_kill_heal;
    const auto healed = Heal(RoundDamage(
        actors.player.max_health * relic.maximum_hp_heal_fraction));
    RecordRelicEffect(RelicKind::BleedKillHeal,
                      UpgradeEffectMetric::Activations);
    RecordRelicEffect(RelicKind::BleedKillHeal,
                      UpgradeEffectMetric::Healing, healed);
    std::array<std::array<bool, kUpgradeCount>, kCombatSkillCount> recorded{};
    for (std::size_t bleed = 0; bleed < enemy.status.bleed_count; ++bleed)
    {
        const auto &source = enemy.status.bleeds[bleed];
        if (source.source_skill >= SkillKind::Count ||
            source.source_upgrade >= kUpgradeCount ||
            std::exchange(recorded[static_cast<std::size_t>(source.source_skill)]
                                  [source.source_upgrade], true)) continue;
        RecordUpgradeRelicSynergy(source.source_skill, source.source_upgrade,
                                  RelicKind::BleedKillHeal,
                                  UpgradeRelicSynergyMetric::Healing, healed);
    }
    actors.player.bleed_heal_ready = tick + relic.internal_cooldown_ticks;
}

void GameSimulation::SimulationWorld::HandleBurnPropagation(ConstEnemyRow enemy)
{
    if (!enemy.status.burn || enemy.status.burn->propagated) return;
    const auto &relic = rules.relics.burn_propagation;
    std::vector<std::uint64_t> excluded{enemy.id.value};
    excluded.reserve(static_cast<std::size_t>(relic.maximum_targets) + 1);
    for (std::uint32_t index = 0; index < relic.maximum_targets; ++index)
    {
        auto target = NearestEnemy(enemy.motion.position, relic.search_radius,
                                    std::span(excluded));
        if (!target) break;
        EmitVfxLine(DomainSignalKind::BurnTransferred,
                    enemy.motion.position, target->motion.position);
        ApplyBurn(*target,
                  enemy.status.burn->attack_snapshot * relic.copied_burn_strength,
                  true,
                  enemy.status.burn->expires > tick
                      ? enemy.status.burn->expires - tick : 1,
                  enemy.status.burn->source_skill,
                  enemy.status.burn->source_upgrade,
                  static_cast<std::uint8_t>(RelicKind::BurnPropagation));
        RecordRelicEffect(RelicKind::BurnPropagation,
                          UpgradeEffectMetric::Activations);
        RecordRelicEffect(RelicKind::BurnPropagation,
                          UpgradeEffectMetric::BurnApplications);
        RecordUpgradeRelicSynergy(
            enemy.status.burn->source_skill,
            enemy.status.burn->source_upgrade,
            RelicKind::BurnPropagation,
            UpgradeRelicSynergyMetric::BurnApplications);
        excluded.push_back(target->id.value);
    }
}

bool GameSimulation::SimulationWorld::HandleOnceRevive()
{
    const auto &relic = rules.relics.once_revive;
    if (actors.player.revives_used >= relic.maximum_triggers_per_session) return false;
    ++actors.player.revives_used;
    actors.player.health = std::max(
        1, RoundDamage(actors.player.max_health * relic.health_fraction));
    actors.player.revive_invulnerable_until = tick + relic.invulnerability_ticks;
    actors.player.revive_invulnerable_started = tick;
    RecordRelicEffect(RelicKind::OnceRevive, UpgradeEffectMetric::Activations);
    RecordRelicEffect(RelicKind::OnceRevive, UpgradeEffectMetric::Healing,
                      static_cast<std::uint64_t>(actors.player.health));
    EmitVfx(DomainSignalKind::PlayerHealed, actors.player.position, {}, 1.5f, 0.5f);
    EmitSignal(DomainSignalKind::PlayerRevived, actors.player.position,
               static_cast<std::uint8_t>(RelicKind::OnceRevive));
    return true;
}

void GameSimulation::SimulationWorld::DispatchBasicAttackRules(Tick release_ticks, std::uint64_t cast_id)
{
    constexpr auto hook_mask = RelicBit(RelicKind::RadialBasicAttack) | RelicBit(RelicKind::MovementEcho);
    if ((actors.player.relic_mask & hook_mask) == 0) return;
    if (HasRelic(actors.player.relic_mask, RelicKind::RadialBasicAttack))
        HandleRadialBasicAttack(release_ticks, cast_id);
    if (HasRelic(actors.player.relic_mask, RelicKind::MovementEcho))
        HandleMovementEcho(release_ticks, cast_id);
}

void GameSimulation::SimulationWorld::DispatchAbilityRules(SkillKind skill, std::size_t cooldown_index)
{
    if (HasRelic(actors.player.relic_mask, RelicKind::AlternatingSkills))
        HandleAlternatingSkills(skill, cooldown_index);
}

void GameSimulation::SimulationWorld::DispatchPlayerDamagedRules()
{
    if (HasRelic(actors.player.relic_mask, RelicKind::DamageKnockback))
        HandleDamageKnockback();
}

void GameSimulation::SimulationWorld::DispatchAfterDamageRules(EnemyRow enemy, const DamageCommand &event)
{
    constexpr auto hook_mask = RelicBit(RelicKind::DifferentSkillTracker) |
                               RelicBit(RelicKind::CombatHitChain) | RelicBit(RelicKind::SlowSynergy) |
                               RelicBit(RelicKind::AreaResonance) | RelicBit(RelicKind::BossPressure) |
                               RelicBit(RelicKind::HitStreakReward);
    if ((actors.player.relic_mask & hook_mask) == 0) return;
    if (HasRelic(actors.player.relic_mask, RelicKind::DifferentSkillTracker))
        HandleDifferentSkillTracker(enemy, event);
    if (HasRelic(actors.player.relic_mask, RelicKind::CombatHitChain))
        HandleCombatHitChain(event);
    if (HasRelic(actors.player.relic_mask, RelicKind::SlowSynergy))
        HandleSlowSynergy(enemy, event);
    if (HasRelic(actors.player.relic_mask, RelicKind::AreaResonance))
        HandleAreaResonance(enemy, event);
    if (HasRelic(actors.player.relic_mask, RelicKind::BossPressure))
        HandleBossPressure(enemy, event);
    if (HasRelic(actors.player.relic_mask, RelicKind::HitStreakReward))
        HandleHitStreakReward(enemy, event);
}

void GameSimulation::SimulationWorld::DispatchStatusAppliedRules(EnemyRow enemy,
                                const DamageCommand &event,
                                std::uint8_t source_upgrade)
{
    if (HasRelic(actors.player.relic_mask, RelicKind::BleedBurnExplosion))
        HandleBleedBurnExplosion(enemy, event, source_upgrade);
}

void GameSimulation::SimulationWorld::DispatchEnemyKilledRules(EnemyRow enemy, CastRuntime *runtime)
{
    constexpr auto hook_mask = RelicBit(RelicKind::BleedKillHeal) | RelicBit(RelicKind::BurnPropagation) |
                               RelicBit(RelicKind::KillCooldownSurge) | RelicBit(RelicKind::BasicKillTracker);
    if ((actors.player.relic_mask & hook_mask) == 0) return;
    if (HasRelic(actors.player.relic_mask, RelicKind::BleedKillHeal))
        HandleBleedKillHeal(enemy);
    if (HasRelic(actors.player.relic_mask, RelicKind::BurnPropagation))
        HandleBurnPropagation(enemy);
    if (HasRelic(actors.player.relic_mask, RelicKind::KillCooldownSurge))
        HandleKillCooldownSurge();
    if (HasRelic(actors.player.relic_mask, RelicKind::BasicKillTracker))
        HandleBasicKillTracker(enemy, runtime);
}

bool GameSimulation::SimulationWorld::DispatchPlayerDeathRules()
{
    return HasRelic(actors.player.relic_mask, RelicKind::OnceRevive) && HandleOnceRevive();
}

} // namespace hs
