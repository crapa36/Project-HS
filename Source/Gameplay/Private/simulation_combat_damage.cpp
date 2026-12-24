#include "simulation_combat_helpers.hpp"

#include <algorithm>
#include <cassert>
#include <limits>

namespace hs
{

using namespace gameplay_detail;

namespace
{

EffectSource BleedSource(const EffectSource &hit) noexcept
{
    switch (hit.skill)
    {
    case SkillKind::BasicAttack: return hit.WithUpgrade(BasicAttackUpgrade::DirectArrowBleed);
    case SkillKind::PiercingShot: return hit.WithUpgrade(PiercingShotUpgrade::ApplyBleed);
    case SkillKind::MultiShot: return hit.WithUpgrade(MultiShotUpgrade::FirstCastHitBleed);
    case SkillKind::ChargedShot: return hit.WithUpgrade(ChargedShotUpgrade::ChargeBleedFullChargeRupture);
    case SkillKind::ArrowRain: return hit.WithUpgrade(ArrowRainUpgrade::ThirdAreaHitBleed);
    case SkillKind::Trap: return hit.WithUpgrade(TrapUpgrade::TriggerBleed);
    default: return hit;
    }
}

EffectSource BurnSource(const EffectSource &hit) noexcept
{
    switch (hit.skill)
    {
    case SkillKind::BasicAttack: return hit.WithUpgrade(BasicAttackUpgrade::DirectArrowBurn);
    case SkillKind::ExplosiveArrow: return hit.WithUpgrade(ExplosiveArrowUpgrade::ExplosionLeavesBurningArea);
    case SkillKind::ArrowRain: return hit.WithUpgrade(ArrowRainUpgrade::ApplyBurnAndCreateFireAreas);
    case SkillKind::Trap: return hit.WithUpgrade(TrapUpgrade::TriggerBurnAndFireArea);
    default: return hit;
    }
}

EffectSource SlowSource(const EffectSource &hit) noexcept
{
    switch (hit.skill)
    {
    case SkillKind::ArrowRain: return hit.WithUpgrade(ArrowRainUpgrade::AreaSlow);
    case SkillKind::Trap: return hit.WithUpgrade(TrapUpgrade::PreExplosionPullAndSlow);
    default: return hit;
    }
}

UpgradeRef MarkUpgrade(SkillKind skill) noexcept
{
    if (skill == SkillKind::Trap) return TrapUpgrade::TriggerMarkOtherActiveDamage;
    return ExplosiveArrowUpgrade::DirectHitMarkOtherActiveExplosion;
}

}

void GameSimulation::SimulationWorld::ApplyBleed(EnemyRow enemy, float attack, std::uint32_t stacks,
                                                 const EffectSource &source)
{
    const auto maximum_stacks = std::min<std::size_t>(
        rules.statuses.bleed.maximum_stacks, enemy.status.bleeds.size());
    if (stacks != 0)
    {
        if (maximum_stacks != 0) BeginStatusEpisode(enemy, StatusEpisode::Bleed, tick);
        EmitVfx(DomainSignalKind::BleedApplied, enemy.motion.position);
        if (maximum_stacks != 0)
            BindStatusVisual(combat_state.domain_signals.back(), enemy, source.Upgrade(), StatusEpisode::Bleed);
    }
    RecordUpgradeEffect(source.Upgrade(), UpgradeEffectMetric::BleedStacksApplied, stacks);
    if (maximum_stacks == 0) return;
    const BleedEffect effect{.attack_snapshot = attack,
                             .expires = tick + rules.statuses.bleed.duration_ticks + 1,
                             .next_tick = tick + rules.statuses.first_tick_delay_ticks,
                             .source = source};
    for (std::uint32_t stack = 0; stack < stacks; ++stack)
        enemy.status.AddBleed(effect, maximum_stacks);
}

void GameSimulation::SimulationWorld::ApplyBurn(EnemyRow enemy, float attack, Tick duration,
                                                const EffectSource &source)
{
    if (rules.statuses.burn.maximum_instances == 0) return;
    BeginStatusEpisode(enemy, StatusEpisode::Burn, tick);
    EmitVfx(DomainSignalKind::BurnApplied, enemy.motion.position);
    BindStatusVisual(combat_state.domain_signals.back(), enemy, source.Upgrade(), StatusEpisode::Burn);
    RecordUpgradeEffect(source.Upgrade(), UpgradeEffectMetric::BurnApplications);
    const BurnEffect incoming{.attack_snapshot = attack,
                              .expires = tick + duration + 1,
                              .next_tick = tick + rules.statuses.first_tick_delay_ticks,
                              .source = source};
    if (!enemy.status.burn || incoming.attack_snapshot > enemy.status.burn->attack_snapshot)
        enemy.status.burn = incoming;
    else
        enemy.status.burn->expires = std::max(enemy.status.burn->expires, incoming.expires);
    DispatchEnemyBurnedRules(enemy, source);
}

void GameSimulation::SimulationWorld::ApplyBurnIfAbsent(EnemyRow enemy, const EffectSource &source)
{
    if (!enemy.status.burn)
        ApplyBurn(enemy, StatusAttack(source), rules.statuses.burn.duration_ticks, source);
}

void GameSimulation::SimulationWorld::ApplySlow(EnemyRow enemy, float reduction, Tick duration,
                                                const EffectSource &source)
{
    BeginStatusEpisode(enemy, StatusEpisode::Slow, tick);
    enemy.status.slows.push_back({.reduction = reduction, .expires = tick + duration, .source = source});
    EmitVfx(DomainSignalKind::SlowApplied, enemy.motion.position, {}, StatusVisualHeight(enemy), 0.025f);
    BindStatusVisual(combat_state.domain_signals.back(), enemy, source.Upgrade(), StatusEpisode::Slow);
    RecordUpgradeEffect(source.Upgrade(), UpgradeEffectMetric::SlowApplications);
    RecordUpgradeEffect(source.Upgrade(), UpgradeEffectMetric::SlowTargetTicks, duration);
}

void GameSimulation::SimulationWorld::ApplyMark(EnemyRow enemy, UpgradeRef upgrade,
                                                float damage_coefficient, Tick duration)
{
    BeginStatusEpisode(enemy, StatusEpisode::Mark, tick);
    enemy.cold.marked_by_skill = upgrade.skill;
    enemy.cold.marked_damage_coefficient = damage_coefficient;
    enemy.cold.mark_expires = tick + duration;
    EmitVfx(DomainSignalKind::MarkApplied, enemy.motion.position, {}, StatusVisualHeight(enemy), 0.025f);
    BindStatusVisual(combat_state.domain_signals.back(), enemy, upgrade, StatusEpisode::Mark);
    RecordUpgradeEffect(upgrade, UpgradeEffectMetric::MarksApplied);
}

void GameSimulation::SimulationWorld::DamageStatusPhase()
{
    if (tick < actors.player.pickup_reward_until)
        RecordRelicEffect(RelicKind::PickupReward, UpgradeEffectMetric::EffectActiveTicks);
    TickStatusDamage();
    combat_state.trap_bleed_visual_areas.clear();
    combat_state.combat.SortByTargetAndSequence();
    const auto &commands = combat_state.combat.commands;
    const auto sorted_count = commands.size();
    std::uint64_t resolved_target{};
    std::optional<EnemyRow> enemy{};
    for (std::size_t index = 0; index < commands.size(); ++index)
    {
        auto event = commands[index];
        if (event.target == kPlayerDamageTarget)
        {
            ResolvePlayerDamage(event);
            continue;
        }
        if (index >= sorted_count || event.target != resolved_target)
        {
            resolved_target = event.target;
            enemy.reset();
            if (const auto found = FindEnemy(event.target)) enemy.emplace(*found);
        }
        if (enemy && !enemy->life.dead && enemy->life.health > 0 &&
            tick >= enemy->action.invulnerable_until)
        {
            event.amount = AmplifyEnemyDamage(*enemy, event);
            ResolveEnemyDamage(*enemy, event);
        }
    }
    combat_state.combat.Clear();
}

void GameSimulation::SimulationWorld::TickStatusDamage()
{
    const auto queue_tick = [this](EnemyRow enemy, StatusEpisode episode, DomainSignalKind signal,
                                   float amount, const EffectSource &source) {
        EmitVfx(signal, enemy.motion.position, {}, 1.0f, 0.3f, 0, enemy.id.value);
        combat_state.domain_signals.back().status_episode_generation =
            enemy.cold.status_visual_episodes[static_cast<std::size_t>(episode)].generation;
        QueueDamage(enemy.id.value,
                    {.amount = RoundFinalDamage(amount, rules), .source = source.DamageOverTime()});
    };
    const auto record_active = [this](const EffectSource &source, UpgradeEffectMetric metric) {
        RecordUpgradeEffect(source.Upgrade(), metric);
        if (source.FromRelic())
            RecordRelicEffect(source.Relic(), UpgradeEffectMetric::EffectActiveTicks);
    };
    for (auto enemy : actors.enemies)
    {
        if (enemy.life.dead) continue;
        for (std::size_t index = 0; index < enemy.status.bleed_count;)
        {
            auto &bleed = enemy.status.bleeds[index];
            if (bleed.expires <= tick)
            {
                bleed = enemy.status.bleeds[--enemy.status.bleed_count];
                continue;
            }
            record_active(bleed.source, UpgradeEffectMetric::BleedActiveTicks);
            if (bleed.next_tick <= tick)
            {
                queue_tick(enemy, StatusEpisode::Bleed, DomainSignalKind::BleedTicked,
                           bleed.attack_snapshot * rules.statuses.bleed.attack_power_multiplier_per_tick,
                           bleed.source);
                bleed.next_tick += rules.statuses.bleed.tick_interval_ticks;
            }
            ++index;
        }
        auto &burn = enemy.status.burn;
        if (!burn) continue;
        if (burn->expires <= tick)
        {
            burn.reset();
            continue;
        }
        if (burn->next_tick <= tick)
        {
            queue_tick(enemy, StatusEpisode::Burn, DomainSignalKind::BurnTicked,
                       burn->attack_snapshot * rules.statuses.burn.attack_power_multiplier_per_tick,
                       burn->source);
            burn->next_tick += rules.statuses.burn.tick_interval_ticks;
        }
        record_active(burn->source, UpgradeEffectMetric::BurnActiveTicks);
    }
}

void GameSimulation::SimulationWorld::ResolvePlayerDamage(DamageCommand event)
{
    event.amount = ApplyIncomingDamageRelics(event.amount);
    const auto applied_damage = config.scenario.player_invulnerable
        ? static_cast<std::uint64_t>(event.amount)
        : static_cast<std::uint64_t>(std::min(event.amount, std::max(actors.player.health, 0)));
    if (!config.scenario.player_invulnerable)
        actors.player.health -= event.amount;
    telemetry.damage_taken += event.amount;
    EmitVfx(DomainSignalKind::PlayerDamaged, actors.player.position, {}, 1.0f, 0.1f);
    if (applied_damage > 0)
    {
        DomainSignalGeometry contact{};
        contact.source_id = event.source.cast_id;
        contact.start_tick = contact.end_tick = tick;
        EmitVfx(DomainSignalKind::PlayerHitDirection, actors.player.position,
                event.incoming_direction, 1.0f, 0.1f, 0, 0, contact);
        if (event.shockwave_contact)
            EmitVfx(DomainSignalKind::BossShockwaveContact, event.impact_position,
                    event.incoming_direction, 1.0f, 0.1f, 0, 0, contact);
    }
    if (const auto enemy = event.source.enemy; enemy < kEnemyArchetypeCount)
    {
        if (Metrics().hit_rates_captured &&
            telemetry.balance_observer.RecordEnemyHit(
                enemy, event.source.cast_id & 0x00FFFFFFFFFFFFFFull))
            ++Metrics().enemy_hits[enemy];
        Metrics().enemy_damage[enemy] += applied_damage;
    }
    DispatchPlayerDamagedRules();
}

std::int32_t GameSimulation::SimulationWorld::AmplifyEnemyDamage(EnemyRow enemy, const DamageCommand &event)
{
    const auto &source = event.source;
    auto amount = event.amount;
    const auto chained = source.generation > rules.stats.combat.resplit_generations ||
                         (source.FromRelic() && !source.IsOriginal());
    if (enemy.life.boss && chained)
        amount = RoundFinalDamage(
            static_cast<float>(amount) * rules.stats.combat.chained_boss_damage_multiplier, rules);
    const auto amplify = [&](RelicKind relic, float bonus) {
        const auto amplified = RoundFinalDamage(static_cast<float>(amount) * (1.0f + bonus), rules);
        const auto gained = static_cast<std::uint64_t>(
            std::max(0, std::min(amplified, enemy.life.health) - std::min(amount, enemy.life.health)));
        amount = amplified;
        Metrics().relic_damage[static_cast<std::size_t>(relic)] += gained;
        RecordRelicEffect(relic, UpgradeEffectMetric::DamageAmplified, gained);
        RecordRelicEffect(relic, UpgradeEffectMetric::Activations);
        RecordUpgradeRelicSynergy(source.Upgrade(), relic, UpgradeRelicSynergyMetric::Damage, gained);
        EmitRelicCue(relic, enemy.motion.position);
    };
    if (event.area_resonance > 0.0f) amplify(RelicKind::AreaResonance, event.area_resonance);
    if (OwnsRelic(RelicKind::SlowSynergy) && source.IsHit() && source.generation > 0 &&
        StatusActive(enemy, StatusEpisode::Slow, tick))
        amplify(RelicKind::SlowSynergy, rules.relics.slow_synergy.derived_damage_bonus);
    if (enemy.life.boss && source.generation == 0 && source.IsHit() &&
        OwnsRelic(RelicKind::BossPressure) && actors.player.boss_pressure_charges > 0)
    {
        --actors.player.boss_pressure_charges;
        amplify(RelicKind::BossPressure, rules.relics.boss_pressure.damage_bonus);
    }
    return amount;
}

void GameSimulation::SimulationWorld::ResolveEnemyDamage(EnemyRow enemy, const DamageCommand &event)
{
    const auto health_before = enemy.life.health;
    const auto applied_damage = std::min(event.amount, health_before);
    enemy.life.health -= event.amount;
    RecordEnemyDamage(enemy, event, applied_damage);
    enemy.cold.last_damage = event.source;
    if (RecordPickupAmplification(event, health_before, applied_damage))
        ++Metrics().relic_kills[static_cast<std::size_t>(RelicKind::PickupReward)];
    DispatchAfterDamageRules(enemy, event);
    ApplyHitStatuses(enemy, event);
    DetonateMark(enemy, event);
}

void GameSimulation::SimulationWorld::RecordEnemyDamage(ConstEnemyRow enemy, const DamageCommand &event,
                                                        std::int32_t applied_damage)
{
    const auto &source = event.source;
    auto &metrics = Metrics();
    telemetry.damage_dealt += applied_damage;
    if (source.IsPlayerSkill())
    {
        const auto skill = static_cast<std::size_t>(source.skill);
        telemetry.damage_by_skill[skill] += applied_damage;
        if (enemy.life.boss) metrics.skill_boss_damage[skill] += applied_damage;
        if (metrics.CapturesAttackCounts()) ++metrics.skill_hit_events[skill];
        if (metrics.hit_rates_captured && source.cast_id != 0 && !source.FromRelic() &&
            BalanceObserver::RecordHit(telemetry.balance_observer.player_hit_casts, source.cast_id))
            ++metrics.skill_casts_with_hit[skill];
        if (source.Upgrade().Valid())
        {
            metrics.upgrade_damage[skill][source.upgrade] += applied_damage;
            ++metrics.upgrade_triggers[skill][source.upgrade];
        }
        for (std::size_t index = 0; index < event.amplification.count; ++index)
            RecordUpgradeDamage({source.skill, event.amplification.upgrades[index]},
                                static_cast<std::uint64_t>(std::llround(
                                    static_cast<double>(applied_damage) *
                                    event.amplification.damage[index] / std::max(1, event.amount))));
    }
    if (source.FromRelic())
    {
        metrics.relic_damage[source.relic] += applied_damage;
        ++metrics.relic_triggers[source.relic];
        if (source.origin == EffectOrigin::DamageOverTime)
        {
            RecordRelicEffect(source.Relic(), UpgradeEffectMetric::DamageOverTime, applied_damage);
            RecordRelicEffect(source.Relic(), UpgradeEffectMetric::DamageOverTimeEvents);
        }
        RecordUpgradeRelicSynergy(source.Upgrade(), source.Relic(),
                                  UpgradeRelicSynergyMetric::Damage, applied_damage);
        RecordUpgradeRelicSynergy(source.Upgrade(), source.Relic(), UpgradeRelicSynergyMetric::DamageEvents);
    }
    if (source.IsOriginal()) metrics.direct_damage += applied_damage;
    else if (source.origin == EffectOrigin::Derived) metrics.derived_damage += applied_damage;
    else metrics.damage_over_time += applied_damage;
    const auto attack_points = actors.player.stats[static_cast<std::size_t>(StatKind::AttackPower)];
    if (attack_points != 0 && metrics.detailed_balance_captured)
    {
        const auto multiplier = 1.0 + rules.stats.allocations[static_cast<std::size_t>(StatKind::AttackPower)].amount_per_point * attack_points;
        const auto applied = static_cast<std::uint64_t>(applied_damage);
        const auto without_stat = static_cast<std::uint64_t>(
            std::llround(static_cast<double>(applied_damage) / multiplier));
        metrics.stat_utility[static_cast<std::size_t>(StatKind::AttackPower)] +=
            applied - std::min(applied, without_stat);
    }
}

bool GameSimulation::SimulationWorld::RecordPickupAmplification(const DamageCommand &event,
                                                                std::int32_t health_before,
                                                                std::int32_t applied_damage)
{
    if (tick >= actors.player.pickup_reward_until || applied_damage == 0) return false;
    const auto multiplier = 1.0 + static_cast<double>(PickupRewardBonus());
    const auto without_pickup = static_cast<std::uint64_t>(std::llround(
        static_cast<double>(event.amount) / multiplier));
    const auto health = static_cast<std::uint64_t>(health_before);
    const auto applied = static_cast<std::uint64_t>(applied_damage);
    const auto incremental = applied - std::min({applied, without_pickup, health});
    Metrics().relic_damage[static_cast<std::size_t>(RelicKind::PickupReward)] += incremental;
    RecordRelicEffect(RelicKind::PickupReward, UpgradeEffectMetric::DamageAmplified, incremental);
    RecordUpgradeRelicSynergy(event.source.Upgrade(), RelicKind::PickupReward,
                              UpgradeRelicSynergyMetric::Damage, incremental);
    return !event.source.FromRelic() && event.amount >= health_before && without_pickup < health;
}

void GameSimulation::SimulationWorld::ApplyHitStatuses(EnemyRow enemy, const DamageCommand &event)
{
    const auto &status = event.status;
    if (status.bleed_stacks != 0)
    {
        ApplyBleed(enemy, StatusAttack(event.source), status.bleed_stacks, BleedSource(event.source));
        auto &shown_areas = combat_state.trap_bleed_visual_areas;
        if (event.source.skill == SkillKind::Trap && event.area.area_id != 0 &&
            rules.statuses.bleed.maximum_stacks != 0 &&
            std::ranges::find(shown_areas, event.area.area_id) == shown_areas.end())
        {
            shown_areas.push_back(event.area.area_id);
            EmitUpgradeVisual(TrapUpgrade::TriggerBleed, UpgradeVisualStage::Resolve,
                              event.area.position, {}, event.source.cast_id, event.area.area_id);
        }
    }
    if (status.burn)
        ApplyBurn(enemy, StatusAttack(event.source), rules.statuses.burn.duration_ticks, BurnSource(event.source));
    if (status.slow_reduction > 0.0f)
        ApplySlow(enemy, status.slow_reduction, status.slow_duration, SlowSource(event.source));
}

void GameSimulation::SimulationWorld::DetonateMark(EnemyRow enemy, const DamageCommand &event)
{
    if (!event.source.IsPlayerSkill() || !CanResplit(event.source) ||
        enemy.cold.marked_by_skill == event.source.skill ||
        !StatusActive(enemy, StatusEpisode::Mark, tick))
        return;
    const auto upgrade = MarkUpgrade(enemy.cold.marked_by_skill);
    enemy.cold.marked_by_skill = SkillKind::Count;
    enemy.cold.mark_expires = 0;
    EmitVfx(DomainSignalKind::MarkTriggered, enemy.motion.position, {}, StatusVisualHeight(enemy), 0.025f);
    if (upgrade == TrapUpgrade::TriggerMarkOtherActiveDamage)
        BindUpgradeVisual(combat_state.domain_signals.back(), upgrade, UpgradeVisualStage::Resolve,
                          event.source.cast_id, enemy.id.value);
    RecordUpgradeEffect(upgrade, UpgradeEffectMetric::ExplosionsCreated);
    QueueAreaDamage(enemy.motion.position, Skill(upgrade.skill).area_radius,
                    {.amount = AttackDamage(enemy.cold.marked_damage_coefficient),
                     .source = event.source.Child(upgrade)});
}

std::uint64_t GameSimulation::SimulationWorld::Heal(std::int32_t amount,
                                                    bool emit_signal)
{
    const auto before = actors.player.health;
    actors.player.health = std::min(actors.player.max_health, actors.player.health + amount);
    const auto applied = static_cast<std::uint64_t>(
        std::max(0, actors.player.health - before));
    telemetry.healing += applied;
    if (applied != 0 && emit_signal)
        EmitVfx(DomainSignalKind::PlayerHealed, actors.player.position);
    return applied;
}

std::uint32_t GameSimulation::SimulationWorld::EnemyExperience(ConstEnemyRow enemy) const noexcept
{
    if (enemy.life.boss)
    {
        return rules.progression.boss_xp[static_cast<std::size_t>(*enemy.life.boss)];
    }
    return rules.progression.enemy_xp[static_cast<std::size_t>(enemy.life.kind)];
}

void GameSimulation::SimulationWorld::HandleEnemyDeath(EnemyRow enemy)
{
    EmitEnemyDeath(enemy);
    RecordEnemyKill(enemy);
    if (const auto experience = EnemyExperience(enemy))
    {
        if (Metrics().detailed_balance_captured)
            ++Metrics().pickup_drop_attempts[static_cast<std::size_t>(PickupKind::Experience)];
        SpawnPickup(PickupKind::Experience, enemy.motion.position, experience);
    }
    const auto cast_id = enemy.cold.last_damage.cast_id;
    auto *runtime = cast_id != 0 ? FindCastRuntime(cast_id) : nullptr;
    if (enemy.life.boss)
    {
        DropMidBossRewards(enemy);
    }
    else
    {
        if (runtime) OnSkillKill(enemy, *runtime);
        DropNormalEnemyRewards(enemy);
    }
    DispatchEnemyKilledRules(enemy);
}

void GameSimulation::SimulationWorld::EmitEnemyDeath(EnemyRow enemy)
{
    EmitVfx(DomainSignalKind::EnemyDied, enemy.motion.position,
            enemy.action.attacking ? enemy.action.locked_aim : enemy.motion.velocity,
            enemy.life.boss ? 1.5f : 1.0f, 0.3f,
            static_cast<std::uint8_t>(enemy.life.kind), enemy.life.boss ? 0 : enemy.id.value);
    if (enemy.life.boss)
    {
        EmitVfx(DomainSignalKind::BossDied, enemy.motion.position, {0.0f, 1.0f}, 1.0f, 0.0f,
                static_cast<std::uint8_t>(*enemy.life.boss), enemy.id.value);
        combat_state.domain_signals.back().status_episode_generation = enemy.action.phase2_started;
        assert(combat_state.boss_death_visual_count < combat_state.boss_death_visuals.size());
        if (combat_state.boss_death_visual_count < combat_state.boss_death_visuals.size())
        {
            auto &capture = combat_state.boss_death_visuals[combat_state.boss_death_visual_count++];
            capture = {};
            capture.sequence = event_sequence;
            capture.tick = tick;
            capture.enemy = EnemyReadView(enemy);
            const auto action = std::find_if(combat_state.boss_actions.begin(), combat_state.boss_actions.end(),
                [&](const auto &value) { return value.boss_id == enemy.id.value; });
            if (action != combat_state.boss_actions.end())
            {
                capture.has_action = true;
                capture.action = BossActionReadView(*action);
            }
        }
    }
}

void GameSimulation::SimulationWorld::RecordEnemyKill(ConstEnemyRow enemy)
{
    const auto &source = enemy.cold.last_damage;
    auto &metrics = Metrics();
    ++telemetry.kills;
    if (metrics.detailed_balance_captured)
    {
        const auto enemy_index = EnemyTelemetryIndex(enemy);
        ++metrics.enemy_killed[enemy_index];
        metrics.enemy_lifetime_ticks[enemy_index] += tick - enemy.life.spawned_tick;
        if (source.IsPlayerSkill()) ++metrics.skill_kills[static_cast<std::size_t>(source.skill)];
    }
    if (source.FromRelic())
    {
        ++metrics.relic_kills[source.relic];
        if (source.origin == EffectOrigin::DamageOverTime)
            RecordRelicEffect(source.Relic(), UpgradeEffectMetric::DamageOverTimeKills);
    }
    RecordUpgradeEffect(source.Upgrade(), UpgradeEffectMetric::Kills);
}

void GameSimulation::SimulationWorld::DropMidBossRewards(ConstEnemyRow enemy)
{
    if (*enemy.life.boss == BossKind::Final || !config.scenario.progression_enabled) return;
    if (Metrics().detailed_balance_captured)
        ++Metrics().pickup_drop_attempts[static_cast<std::size_t>(PickupKind::RelicChest)];
    SpawnPickup(PickupKind::RelicChest, enemy.motion.position,
                rules.relic_drop.guaranteed_boxes_per_mid_boss);
    Heal(RoundDamage(actors.player.max_health * rules.relic_drop.mid_boss_maximum_hp_heal_fraction));
}

void GameSimulation::SimulationWorld::DropNormalEnemyRewards(ConstEnemyRow enemy)
{
    const auto &drop = rules.relic_drop;
    const auto &growth = rules.growth;
    const auto record_attempt = [this](PickupKind kind) {
        if (Metrics().detailed_balance_captured)
            ++Metrics().pickup_drop_attempts[static_cast<std::size_t>(kind)];
    };
    if (tick >= progression.next_heal_pickup_tick)
    {
        record_attempt(PickupKind::Heal);
        if (RandomUnit(enemy.cold.random_key, 0x4845414Cull) < drop.healing_pickup_probability)
        {
            progression.next_heal_pickup_tick = tick + drop.healing_pickup_interval_ticks;
            SpawnPickup(PickupKind::Heal, enemy.motion.position,
                        RoundDamage(actors.player.max_health * drop.healing_pickup_maximum_hp_heal_fraction));
        }
    }
    if (tick >= progression.next_magnet_pickup_tick)
    {
        record_attempt(PickupKind::Magnet);
        const auto chance = (growth.utility_pickup_base_chance +
                             growth.utility_pickup_miss_increment * progression.magnet_pickup_misses) *
                            growth.magnet_pickup_chance_multiplier;
        if (RandomUnit(enemy.cold.random_key, 0x4D41474E4554ull) < chance)
        {
            progression.magnet_pickup_misses = 0;
            progression.next_magnet_pickup_tick = tick + growth.magnet_pickup_interval_ticks;
            SpawnPickup(PickupKind::Magnet, enemy.motion.position, 1);
        }
        else
            ++progression.magnet_pickup_misses;
    }
    if (config.scenario.progression_enabled &&
        growth_ticks >= progression.next_relic_box_growth_tick &&
        (!drop.stop_normal_boxes_after_all_acquired || actors.player.relic_mask != kAllRelicsMask))
    {
        record_attempt(PickupKind::RelicChest);
        progression.next_relic_box_growth_tick = growth_ticks + drop.normal_enemy_box_interval_ticks;
        SpawnPickup(PickupKind::RelicChest, enemy.motion.position, 1);
    }
}

void GameSimulation::SimulationWorld::BeginFinalBossPhaseTwo(EnemyRow enemy)
{
    const auto &transition = rules.bosses[static_cast<std::size_t>(BossKind::Final)].phase_transition;
    enemy.action.final_phase = 2;
    enemy.action.phase2_started = tick;
    enemy.action.invulnerable_until = tick + transition.invulnerability_ticks;
    enemy.action.pattern_ready = enemy.action.invulnerable_until;
    enemy.action.dash_until = 0;
    enemy.action.dash_started = 0;
    enemy.motion.velocity = {};
    std::erase_if(combat_state.boss_actions, [&](const BossAction &action) {
        return action.boss_id == enemy.id.value;
    });
    if (combat_state.boss_actions.empty())
        combat_state.next_boss_schedule_sequence = 0;
    if (transition.remove_enemy_projectiles)
        actors.projectiles.EraseIf([](ConstProjectileRow projectile) {
            return !projectile.combat.player_owned;
        });
    if (transition.remove_enemy_areas)
        std::erase_if(actors.areas, [](const AreaActor &area) {
            return area.kind == AreaKind::EnemyDamage;
        });
    EmitVfx(DomainSignalKind::BossPhaseChanged, enemy.motion.position,
            {}, 1.0f, 1.25f, 0, enemy.id.value);
    combat_state.domain_signals.back().status_episode_generation = enemy.action.phase2_started;
}

void GameSimulation::SimulationWorld::DeathDropPhase()
{
    combat_state.corpse_explosion_visuals.clear();
    bool final_dead{};
    for (auto enemy : actors.enemies)
    {
        if (!enemy.life.dead && enemy.life.health <= 0)
        {
            enemy.life.dead = true;
            HandleEnemyDeath(enemy);
            final_dead |= enemy.life.boss && *enemy.life.boss == BossKind::Final;
        }
        if (enemy.life.boss && *enemy.life.boss == BossKind::Final && enemy.action.final_phase == 1 &&
            enemy.life.health > 0 &&
            enemy.life.health <= enemy.life.max_health *
                rules.bosses[static_cast<std::size_t>(BossKind::Final)].phase_transition.hp_fraction)
            BeginFinalBossPhaseTwo(enemy);
    }
    if (final_dead)
    {
        session_phase = SessionPhase::Victory;
        EmitSignal(DomainSignalKind::SessionVictory, actors.player.position);
    }
    else if (actors.player.health <= 0)
    {
        if (!DispatchPlayerDeathRules())
        {
            EmitVfx(DomainSignalKind::PlayerDied, actors.player.position, {},
                    1.0f, 0.2f);
            session_phase = SessionPhase::Defeat;
            EmitSignal(DomainSignalKind::SessionDefeat, actors.player.position);
        }
    }
}

}
