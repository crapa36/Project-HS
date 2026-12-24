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
    const auto source = EffectSource::Cast(SkillKind::BasicAttack, cast_id).Child(RelicKind::RadialBasicAttack);
    for (std::uint32_t index = 0; index < relic.direction_count; ++index)
    {
        ScheduleAction({.due = tick + release_ticks,
                        .kind = ScheduledKind::Projectile,
                        .source = source,
                        .upgrade_mask = InheritedUpgrades(
                            source, actors.player.upgrades[static_cast<std::size_t>(SkillKind::BasicAttack)]),
                        .position = actors.player.position,
                        .direction = Rotate({0.0f, 1.0f}, index * 360.0f / relic.direction_count),
                        .damage_coefficient = relic.damage_multiplier});
    }
}

void GameSimulation::SimulationWorld::HandleMovementEcho(SkillKind skill)
{
    const auto &relic = rules.relics.movement_echo;
    if (actors.player.movement_since_echo < relic.required_distance) return;
    const auto history_tick = tick > relic.position_history_age_ticks
                                  ? tick - relic.position_history_age_ticks : 0;
    const auto echo_position = relic.position_history_age_ticks == 0
                                  ? actors.player.position
                                  : actors.player_position_history[
                                        history_tick % actors.player_position_history.size()];
    RecordRelicEffect(RelicKind::MovementEcho, UpgradeEffectMetric::Activations);
    QueueCastEcho(skill, RelicKind::MovementEcho, echo_position, relic.power);
    EmitVfx(DomainSignalKind::AfterimageArrowFired, echo_position,
            actors.player.aim, 1.0f, 0.3f,
            static_cast<std::uint8_t>(RelicKind::MovementEcho));
    actors.player.movement_since_echo = 0.0f;
}

float GameSimulation::SimulationWorld::AdvanceSkillLinks(SkillKind skill) noexcept
{
    auto &player = actors.player;
    if (!OwnsRelic(RelicKind::AlternatingSkills)) return 1.0f;
    const auto &relic = rules.relics.alternating_skills;
    const auto linked = player.last_active != SkillKind::Count && player.last_active != skill &&
                        tick - player.last_active_tick <= relic.window_ticks;
    player.skill_links = linked ? std::min(player.skill_links + 1, relic.maximum_links) : 0;
    return 1.0f + relic.power_per_link * static_cast<float>(player.skill_links);
}

void GameSimulation::SimulationWorld::HandleAlternatingSkills(std::size_t cooldown_index)
{
    if (actors.player.skill_links == 0) return;
    const auto &relic = rules.relics.alternating_skills;
    const auto saved = RefundCooldownFraction(actors.player.cooldowns[cooldown_index],
                                              relic.cooldown_refund_fraction);
    EmitSignal(DomainSignalKind::CooldownRefunded, actors.player.position,
               static_cast<std::uint8_t>(RelicKind::AlternatingSkills));
    RecordRelicEffect(RelicKind::AlternatingSkills,
                      UpgradeEffectMetric::Activations);
    RecordRelicEffect(RelicKind::AlternatingSkills,
                      UpgradeEffectMetric::CooldownTicksSaved, saved);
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
        BeginStatusEpisode(enemy, StatusEpisode::Slow, tick);
        enemy.status.slows.push_back(
            {.reduction = relic.slow_fraction, .expires = tick + relic.slow_duration_ticks,
             .source = {.relic = static_cast<std::uint8_t>(RelicKind::DamageKnockback)}});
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

void GameSimulation::SimulationWorld::HandleCombatHitChain(Float2 center, const DamageCommand &event)
{
    if (!event.source.CountsAsHit()) return;
    const auto &relic = rules.relics.combat_hit_chain;
    ++actors.player.combat_hit_progress;
    if (actors.player.combat_hit_progress < relic.hits_per_trigger) return;
    actors.player.combat_hit_progress -= relic.hits_per_trigger;
    RecordRelicEffect(RelicKind::CombatHitChain,
                      UpgradeEffectMetric::Activations);
    if (relic.maximum_targets == 0) return;
    auto &query = combat_state.chain_query;
    CollectEnemies(center, relic.search_radius, query);
    auto &candidates = combat_state.chain_candidates;
    candidates.clear();
    candidates.reserve(query.rows.size());
    const auto radius_squared = relic.search_radius * relic.search_radius;
    for (std::size_t ordinal = 0; ordinal < query.rows.size(); ++ordinal)
    {
        const auto candidate = actors.enemies[query.rows[ordinal]];
        if (candidate.life.dead || candidate.life.health <= 0) continue;
        const auto distance = DistanceSquared(center, candidate.motion.position);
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
                    {.amount = AttackDamage(relic.damage_multiplier),
                     .source = event.source.Child(RelicKind::CombatHitChain)});
        EmitVfx(DomainSignalKind::CombatChainHit, target.motion.position,
                {}, 0.5f, 0.15f);
    }
    RecordRelicEffect(RelicKind::CombatHitChain,
                      UpgradeEffectMetric::ExtraTargetsHit, accepted_count);
}

std::uint64_t GameSimulation::SimulationWorld::ReduceActiveCooldowns(Tick reduction) noexcept
{
    std::uint64_t saved{};
    for (auto &cooldown : actors.player.cooldowns)
    {
        const auto applied = std::min(cooldown, reduction);
        cooldown -= applied;
        saved += applied;
    }
    return saved;
}

void GameSimulation::SimulationWorld::EmitRelicCue(RelicKind relic, Float2 position)
{
    constexpr Tick kRelicCueInterval = 15;
    auto &ready = combat_state.relic_cue_ready[static_cast<std::size_t>(relic)];
    if (tick < ready) return;
    ready = tick + kRelicCueInterval;
    EmitSignal(DomainSignalKind::RelicTriggered, position, static_cast<std::uint8_t>(relic));
}

void GameSimulation::SimulationWorld::HandleProjectileCadenceReward(const EffectSource &source)
{
    constexpr auto kind = RelicKind::ProjectileCadenceReward;
    if (!source.CountsAsHit()) return;
    const auto &relic = rules.relics.projectile_cadence_reward;
    if (++actors.player.projectile_cadence_progress < relic.hits_per_trigger) return;
    actors.player.projectile_cadence_progress -= relic.hits_per_trigger;
    if (actors.player.last_active == SkillKind::Count) return;
    QueueCastEcho(actors.player.last_active, kind, actors.player.position, relic.power);
    RecordRelicEffect(kind, UpgradeEffectMetric::Activations);
    EmitRelicCue(kind, actors.player.position);
}

std::int32_t GameSimulation::SimulationWorld::ApplyIncomingDamageRelics(
    std::int32_t amount)
{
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
    if (OwnsRelic(RelicKind::PreDamageGuard))
        reduce(RelicKind::PreDamageGuard,
               rules.relics.pre_damage_guard.damage_reduction_fraction,
               rules.relics.pre_damage_guard.cooldown_ticks,
               actors.player.pre_damage_guard_ready);
    if (OwnsRelic(RelicKind::LowHealthSurvival) &&
        !(actors.player.health > actors.player.max_health *
                                 rules.relics.low_health_survival.health_threshold_fraction))
        reduce(RelicKind::LowHealthSurvival,
               rules.relics.low_health_survival.damage_reduction_fraction,
               rules.relics.low_health_survival.cooldown_ticks,
               actors.player.low_health_survival_ready);
    return amount;
}

float GameSimulation::SimulationWorld::AreaResonanceBonus(std::size_t enemies) const noexcept
{
    const auto &relic = rules.relics.area_resonance;
    return std::min(relic.maximum_damage_bonus, relic.damage_bonus_per_enemy * static_cast<float>(enemies));
}

void GameSimulation::SimulationWorld::HandleBossPressureKill()
{
    const auto &relic = rules.relics.boss_pressure;
    auto &player = actors.player;
    if (player.boss_pressure_charges >= relic.maximum_charges ||
        ++player.boss_pressure_kills < relic.kills_per_charge)
        return;
    player.boss_pressure_kills = 0;
    ++player.boss_pressure_charges;
}

void GameSimulation::SimulationWorld::HandleHitStreakReward(const DamageCommand &event)
{
    if (!event.source.CountsAsHit()) return;
    const auto &relic = rules.relics.hit_streak_reward;
    auto &player = actors.player;
    if (++player.hit_streak_progress < relic.hits_per_trigger) return;
    player.hit_streak_progress -= relic.hits_per_trigger;
    player.hit_streak_stacks = std::min(HitStreakPierce() + 1, relic.maximum_stacks);
    player.hit_streak_until = tick + relic.duration_ticks;
    RecordRelicEffect(RelicKind::HitStreakReward, UpgradeEffectMetric::Activations);
    EmitRelicCue(RelicKind::HitStreakReward, player.position);
}

std::uint32_t GameSimulation::SimulationWorld::HitStreakPierce() const noexcept
{
    return tick < actors.player.hit_streak_until ? actors.player.hit_streak_stacks : 0;
}

void GameSimulation::SimulationWorld::HandlePickupReward()
{
    const auto &relic = rules.relics.pickup_reward;
    auto &player = actors.player;
    const auto stacks = tick < player.pickup_reward_until ? player.pickup_reward_stacks : 0;
    player.pickup_reward_stacks = std::min(stacks + 1, relic.maximum_stacks);
    player.pickup_reward_until = tick + relic.duration_ticks;
    RecordRelicEffect(RelicKind::PickupReward, UpgradeEffectMetric::Activations);
    EmitRelicCue(RelicKind::PickupReward, player.position);
}

void GameSimulation::SimulationWorld::HandleBleedBurnExplosion(EnemyRow enemy, const EffectSource &burn)
{
    const auto &relic = rules.relics.bleed_burn_explosion;
    auto &stacks = enemy.status.bleed_count;
    if (stacks < relic.minimum_bleed_stacks || stacks <= relic.remaining_bleed_stacks) return;
    RecordUpgradeRelicSynergy(burn.Upgrade(), RelicKind::BleedBurnExplosion,
                              UpgradeRelicSynergyMetric::Activations);
    RecordBleedRelicSynergy(enemy, RelicKind::BleedBurnExplosion, UpgradeRelicSynergyMetric::Activations);
    RecordRelicEffect(RelicKind::BleedBurnExplosion, UpgradeEffectMetric::Activations);
    const auto consumed = stacks - relic.remaining_bleed_stacks;
    stacks = static_cast<std::uint8_t>(relic.remaining_bleed_stacks);
    combat_state.deferred_explosions.push_back(
        {enemy.motion.position, relic.radius,
         {.amount = AttackDamage(relic.damage_multiplier_per_stack * static_cast<float>(consumed)),
          .source = burn.Child(RelicKind::BleedBurnExplosion)}});
    EmitVfx(DomainSignalKind::BleedBurnExploded, enemy.motion.position, {}, 1.0f, 0.15f);
}

void GameSimulation::SimulationWorld::FireRelicTrackingArrow(const EffectSource &source, Float2 position,
                                                             ConstEnemyRow target, float damage_multiplier,
                                                             std::uint8_t upgrade_mask)
{
    const auto fired = FireTrackingArrow(source, position, target, damage_multiplier, upgrade_mask).has_value();
    RecordRelicEffect(source.Relic(), UpgradeEffectMetric::Activations);
    if (!fired) return;
    EmitVfx(DomainSignalKind::TrackingArrowFired, position,
            Normalize(Subtract(target.motion.position, position)), 1.0f, 0.3f, source.relic);
    RecordRelicEffect(source.Relic(), UpgradeEffectMetric::ProjectilesCreated);
}

void GameSimulation::SimulationWorld::HandleDifferentSkillTracker(EnemyRow enemy,
                                 const DamageCommand &event)
{
    const auto skill = event.source.skill;
    if (skill == SkillKind::BasicAttack || !event.source.IsPlayerSkill() || !event.source.IsHit())
        return;
    const auto &relic = rules.relics.different_skill_tracker;
    if (enemy.cold.last_active_hit != SkillKind::Count &&
        enemy.cold.last_active_hit != skill &&
        tick - enemy.cold.last_active_hit_tick <= relic.window_ticks)
    {
        EmitVfxLine(DomainSignalKind::RelicChainLinked,
                    actors.player.position, enemy.motion.position);
        const auto source = event.source.Child(RelicKind::DifferentSkillTracker);
        FireRelicTrackingArrow(source, actors.player.position, enemy, relic.damage_multiplier,
                               InheritedUpgrades(source, actors.player.upgrades[static_cast<std::size_t>(skill)]));
        enemy.cold.last_active_hit = SkillKind::Count;
        return;
    }
    enemy.cold.last_active_hit = skill;
    enemy.cold.last_active_hit_tick = tick;
}

void GameSimulation::SimulationWorld::HandleKillCooldownSurge()
{
    const auto &relic = rules.relics.kill_cooldown_surge;
    ++actors.player.kill_cooldown_progress;
    if (actors.player.kill_cooldown_progress < relic.kills_per_trigger) return;
    actors.player.kill_cooldown_progress -= relic.kills_per_trigger;
    auto &player = actors.player;
    if (tick - player.kill_cooldown_window_start >= Seconds(1.0f))
    {
        player.kill_cooldown_window_start = tick;
        player.kill_cooldown_window_saved = 0;
    }
    const auto reduction = std::min(relic.cooldown_reduction_ticks,
                                    relic.maximum_reduction_per_second_ticks -
                                        std::min(relic.maximum_reduction_per_second_ticks,
                                                 player.kill_cooldown_window_saved));
    if (reduction == 0) return;
    player.kill_cooldown_window_saved += reduction;
    const auto saved = ReduceActiveCooldowns(reduction);
    RecordRelicEffect(RelicKind::KillCooldownSurge,
                      UpgradeEffectMetric::Activations);
    RecordRelicEffect(RelicKind::KillCooldownSurge,
                      UpgradeEffectMetric::CooldownTicksSaved, saved);
    EmitSignal(DomainSignalKind::CooldownSurged, actors.player.position,
               static_cast<std::uint8_t>(RelicKind::KillCooldownSurge));
}

void GameSimulation::SimulationWorld::HandleKillTracker(EnemyRow enemy)
{
    const auto &relic = rules.relics.kill_tracker;
    const auto target = NearestEnemy(enemy.motion.position, relic.search_radius);
    if (!target) return;
    auto source = enemy.cold.last_damage.Child(RelicKind::KillTracker);
    source.skill = SkillKind::BasicAttack;
    source.upgrade = kNoSource;
    FireRelicTrackingArrow(source, enemy.motion.position, *target, relic.damage_multiplier);
}

void GameSimulation::SimulationWorld::HandleCorpseExplosion(ConstEnemyRow enemy)
{
    const auto &relic = rules.relics.corpse_explosion;
    const auto position = enemy.motion.position;
    const auto widened = OwnsRelic(RelicKind::SlowSynergy) && StatusActive(enemy, StatusEpisode::Slow, tick);
    const auto radius = relic.radius +
                        (widened ? rules.relics.slow_synergy.corpse_explosion_radius_bonus : 0.0f);
    combat_state.deferred_explosions.push_back(
        {position, radius,
         {.amount = RoundFinalDamage(
              static_cast<float>(enemy.life.max_health) * relic.maximum_health_fraction, rules),
          .source = enemy.cold.last_damage.Child(RelicKind::CorpseExplosion)}});
    RecordRelicEffect(RelicKind::CorpseExplosion, UpgradeEffectMetric::Activations);
    auto &shown = combat_state.corpse_explosion_visuals;
    const auto merge_squared = relic.visual_merge_distance * relic.visual_merge_distance;
    if (std::ranges::any_of(shown, [&](Float2 other) { return DistanceSquared(other, position) < merge_squared; }))
        return;
    shown.push_back(position);
    EmitVfx(DomainSignalKind::SmallExplosion, position, {}, radius, 0.15f,
            static_cast<std::uint8_t>(RelicKind::CorpseExplosion), 0, ExplosionGeometry(radius));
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
    RecordBleedRelicSynergy(enemy, RelicKind::BleedKillHeal, UpgradeRelicSynergyMetric::Healing, healed);
    actors.player.bleed_heal_ready = tick + relic.internal_cooldown_ticks;
}

void GameSimulation::SimulationWorld::HandleBurnPropagation(ConstEnemyRow enemy)
{
    if (!enemy.status.burn) return;
    const auto &relic = rules.relics.burn_propagation;
    const auto &burn = *enemy.status.burn;
    if (burn.expires <= tick + 1) return;
    const Tick remaining = burn.expires - tick - 1;
    const auto source = burn.source.Child(RelicKind::BurnPropagation);
    std::vector<std::uint64_t> excluded{enemy.id.value};
    excluded.reserve(static_cast<std::size_t>(relic.maximum_targets) + 1);
    for (std::uint32_t index = 0; index < relic.maximum_targets; ++index)
    {
        auto target = NearestEnemy(enemy.motion.position, relic.search_radius,
                                    std::span(excluded));
        if (!target) break;
        EmitVfxLine(DomainSignalKind::BurnTransferred,
                    enemy.motion.position, target->motion.position);
        ApplyBurn(*target, burn.attack_snapshot, remaining, source);
        RecordRelicEffect(RelicKind::BurnPropagation,
                          UpgradeEffectMetric::Activations);
        RecordRelicEffect(RelicKind::BurnPropagation,
                          UpgradeEffectMetric::BurnApplications);
        RecordUpgradeRelicSynergy(burn.source.Upgrade(), RelicKind::BurnPropagation,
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
    if (OwnsRelic(RelicKind::RadialBasicAttack))
        HandleRadialBasicAttack(release_ticks, cast_id);
}

void GameSimulation::SimulationWorld::DispatchAbilityRules(SkillKind skill, std::size_t cooldown_index)
{
    if (OwnsRelic(RelicKind::AlternatingSkills))
        HandleAlternatingSkills(cooldown_index);
    if (OwnsRelic(RelicKind::MovementEcho))
        HandleMovementEcho(skill);
}

void GameSimulation::SimulationWorld::DispatchPlayerDamagedRules()
{
    if (OwnsRelic(RelicKind::DamageKnockback))
        HandleDamageKnockback();
}

void GameSimulation::SimulationWorld::DispatchAfterDamageRules(EnemyRow enemy, const DamageCommand &event)
{
    if (OwnsRelic(RelicKind::DifferentSkillTracker))
        HandleDifferentSkillTracker(enemy, event);
    if (OwnsRelic(RelicKind::CombatHitChain))
        HandleCombatHitChain(enemy.motion.position, event);
    if (OwnsRelic(RelicKind::HitStreakReward))
        HandleHitStreakReward(event);
}

void GameSimulation::SimulationWorld::DispatchEnemyBurnedRules(EnemyRow enemy, const EffectSource &burn)
{
    if (OwnsRelic(RelicKind::BleedBurnExplosion)) HandleBleedBurnExplosion(enemy, burn);
}

void GameSimulation::SimulationWorld::DispatchEnemyKilledRules(EnemyRow enemy)
{
    if (OwnsRelic(RelicKind::BleedKillHeal))
        HandleBleedKillHeal(enemy);
    if (OwnsRelic(RelicKind::BurnPropagation))
        HandleBurnPropagation(enemy);
    if (OwnsRelic(RelicKind::KillCooldownSurge))
        HandleKillCooldownSurge();
    if (OwnsRelic(RelicKind::BossPressure))
        HandleBossPressureKill();
    if (OwnsRelic(RelicKind::KillTracker))
        HandleKillTracker(enemy);
    if (OwnsRelic(RelicKind::CorpseExplosion))
        HandleCorpseExplosion(enemy);
}

bool GameSimulation::SimulationWorld::DispatchPlayerDeathRules()
{
    return OwnsRelic(RelicKind::OnceRevive) && HandleOnceRevive();
}

}
