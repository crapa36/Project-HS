#include "simulation_combat_helpers.hpp"

#include <algorithm>
#include <cassert>
#include <limits>

namespace hs
{

using namespace gameplay_detail;

void GameSimulation::SimulationWorld::ApplyBleed(EnemyRow enemy, float attack, std::uint8_t stacks,
                SkillKind source_skill,
                std::uint8_t source_upgrade,
                std::uint8_t source_relic)
{
    const auto maximum_stacks = std::min<std::size_t>(
        rules.statuses.bleed.maximum_stacks, enemy.status.bleeds.size());
    if (stacks != 0)
    {
        if (maximum_stacks != 0) BeginStatusEpisode(enemy, 0, tick);
        EmitVfx(DomainSignalKind::BleedApplied, enemy.motion.position);
        if (maximum_stacks != 0)
            BindStatusVisual(combat_state.domain_signals.back(), enemy,
                             source_skill, source_upgrade, 0);
    }
    RecordUpgradeEffect(source_skill, source_upgrade,
                        UpgradeEffectMetric::BleedStacksApplied, stacks);
    if (maximum_stacks == 0) return;
    const BleedEffect effect{attack, tick + rules.statuses.bleed.duration_ticks + 1,
                             tick + rules.statuses.first_tick_delay_ticks, source_skill,
                             source_upgrade, source_relic};
    for (std::uint8_t stack = 0; stack < stacks; ++stack)
        enemy.status.AddBleed(effect, maximum_stacks);
}

void GameSimulation::SimulationWorld::ApplyBurn(EnemyRow enemy, float attack, bool propagated,
               Tick duration,
               SkillKind source_skill,
               std::uint8_t source_upgrade,
               std::uint8_t source_relic)
{
    if (rules.statuses.burn.maximum_instances == 0) return;
    BeginStatusEpisode(enemy, 1, tick);
    EmitVfx(DomainSignalKind::BurnApplied, enemy.motion.position);
    BindStatusVisual(combat_state.domain_signals.back(), enemy,
                     source_skill, source_upgrade, 1);
    RecordUpgradeEffect(source_skill, source_upgrade,
                        UpgradeEffectMetric::BurnApplications);
    const BurnEffect incoming{attack, tick + duration + 1,
                              tick + rules.statuses.first_tick_delay_ticks,
                              source_skill, propagated, source_upgrade, source_relic};
    if (!enemy.status.burn || incoming.attack_snapshot > enemy.status.burn->attack_snapshot)
    {
        enemy.status.burn = incoming;
    }
    else
    {
        enemy.status.burn->expires = tick + duration + 1;
    }
}

void GameSimulation::SimulationWorld::DamageStatusPhase()
{
    if (tick < actors.player.pickup_reward_until)
        RecordRelicEffect(RelicKind::PickupReward,
                          UpgradeEffectMetric::EffectActiveTicks);
    for (auto enemy : actors.enemies)
    {
        if (enemy.life.dead) continue;
        for (std::size_t index = 0; index < enemy.status.bleed_count;)
        {
            auto &bleed = enemy.status.bleeds[index];
            if (bleed.expires <= tick)
            {
                enemy.status.bleeds[index] =
                    enemy.status.bleeds[--enemy.status.bleed_count];
                continue;
            }
            RecordUpgradeEffect(bleed.source_skill, bleed.source_upgrade,
                                UpgradeEffectMetric::BleedActiveTicks);
            if (bleed.source_relic < kRelicCount)
                RecordRelicEffect(static_cast<RelicKind>(bleed.source_relic),
                                  UpgradeEffectMetric::EffectActiveTicks);
            if (bleed.next_tick <= tick)
            {
                EmitVfx(DomainSignalKind::BleedTicked, enemy.motion.position,
                        {}, 1.0f, 0.3f, 0, enemy.id.value);
                combat_state.domain_signals.back().status_episode_generation =
                    enemy.cold.status_visual_episodes[0].generation;
                QueueDamage(enemy.id.value,
                           RoundFinalDamage(bleed.attack_snapshot *
                                            rules.statuses.bleed.attack_power_multiplier_per_tick,
                                            rules),
                           bleed.source_skill, EffectOrigin::DamageOverTime, 0,
                           0, false, 0.0f, 0,
                           bleed.source_upgrade, bleed.source_relic);
                bleed.next_tick += rules.statuses.bleed.tick_interval_ticks;
            }
            ++index;
        }
        if (enemy.status.burn)
        {
            if (enemy.status.burn->expires <= tick)
            {
                enemy.status.burn.reset();
            }
            else if (enemy.status.burn->next_tick <= tick)
            {
                EmitVfx(DomainSignalKind::BurnTicked, enemy.motion.position,
                        {}, 1.0f, 0.3f, 0, enemy.id.value);
                combat_state.domain_signals.back().status_episode_generation =
                    enemy.cold.status_visual_episodes[1].generation;
                QueueDamage(enemy.id.value,
                           RoundFinalDamage(enemy.status.burn->attack_snapshot *
                                            rules.statuses.burn.attack_power_multiplier_per_tick,
                                            rules),
                           enemy.status.burn->source_skill,
                           EffectOrigin::DamageOverTime, 0, 0, false, 0.0f, 0,
                           enemy.status.burn->source_upgrade,
                           enemy.status.burn->source_relic);
                enemy.status.burn->next_tick += rules.statuses.burn.tick_interval_ticks;
            }
            if (enemy.status.burn)
                RecordUpgradeEffect(enemy.status.burn->source_skill,
                                    enemy.status.burn->source_upgrade,
                                    UpgradeEffectMetric::BurnActiveTicks);
            if (enemy.status.burn && enemy.status.burn->source_relic < kRelicCount)
                RecordRelicEffect(
                    static_cast<RelicKind>(enemy.status.burn->source_relic),
                    UpgradeEffectMetric::EffectActiveTicks);
        }
    }

    combat_state.combat.SortByTargetAndSequence();
    const auto sorted_count = combat_state.combat.commands.size();
    std::uint64_t resolved_target{};
    std::optional<EnemyRow> resolved_enemy{};
    for (std::size_t event_index = 0; event_index < combat_state.combat.commands.size(); ++event_index)
    {
        auto event = combat_state.combat.commands[event_index];
        if (event.target == 0)
        {
            event.amount = ApplyIncomingDamageRelics(event.amount);
            const auto source_enemy = event.source_enemy;
            const auto applied_damage = config.scenario.player_invulnerable
                ? static_cast<std::uint64_t>(event.amount)
                : static_cast<std::uint64_t>(
                      std::min(event.amount, std::max(actors.player.health, 0)));
            if (!config.scenario.player_invulnerable)
                actors.player.health -= event.amount;
            telemetry.damage_taken += event.amount;
            EmitVfx(DomainSignalKind::PlayerDamaged, actors.player.position, {},
                    1.0f, 0.1f);
            if (applied_damage > 0)
            {
                DomainSignalGeometry contact{};
                contact.source_id = event.cast_id;
                contact.start_tick = contact.end_tick = tick;
                EmitVfx(DomainSignalKind::PlayerHitDirection, actors.player.position,
                        event.incoming_direction, 1.0f, 0.1f, 0, 0, contact);
                if (event.shockwave_contact)
                    EmitVfx(DomainSignalKind::BossShockwaveContact, event.impact_position,
                            event.incoming_direction, 1.0f, 0.1f, 0, 0, contact);
            }
            if (source_enemy < kEnemyArchetypeCount)
            {
                if (Metrics().hit_rates_captured &&
                    telemetry.balance_observer.RecordEnemyHit(
                        source_enemy, event.cast_id & 0x00FFFFFFFFFFFFFFull))
                {
                    ++Metrics().enemy_hits[source_enemy];
                }
                Metrics().enemy_damage[source_enemy] += applied_damage;
            }
            DispatchPlayerDamagedRules();
            continue;
        }
        // The initial target groups share a lookup; proc tails retain insertion order.
        if (event_index >= sorted_count || event.target != resolved_target)
        {
            resolved_target = event.target;
            resolved_enemy.reset();
            if (auto found = FindEnemy(event.target)) resolved_enemy.emplace(*found);
        }
        auto enemy = resolved_enemy;
        if (!enemy || enemy->life.dead || enemy->life.health <= 0 ||
            tick < enemy->action.invulnerable_until)
        {
            continue;
        }
        const auto health_before = std::max(enemy->life.health, 0);
        const auto applied_damage = std::min(event.amount, health_before);
        enemy->life.health -= event.amount;
        telemetry.damage_dealt += applied_damage;
        if (event.skill < SkillKind::Count)
        {
            const auto skill_index = static_cast<std::size_t>(event.skill);
            telemetry.damage_by_skill[skill_index] += applied_damage;
            if (enemy->life.boss)
                Metrics().skill_boss_damage[skill_index] += applied_damage;
            if (Metrics().CapturesAttackCounts())
                ++Metrics().skill_hit_events[skill_index];
            if (Metrics().hit_rates_captured && event.cast_id != 0)
            {
                if (BalanceObserver::RecordHit(
                        telemetry.balance_observer.player_hit_casts, event.cast_id))
                {
                    ++Metrics().skill_casts_with_hit[skill_index];
                }
            }
            if (event.source_upgrade < kUpgradeCount)
            {
                Metrics().upgrade_damage[skill_index][event.source_upgrade] += applied_damage;
                ++Metrics().upgrade_triggers[skill_index][event.source_upgrade];
            }
            for (std::size_t index = 0; index < event.amplified_count; ++index)
            {
                const auto attributed = static_cast<std::uint64_t>(std::llround(
                    static_cast<double>(applied_damage) *
                    event.amplified_damage[index] /
                    std::max(1, event.amount)));
                RecordUpgradeDamage(event.skill,
                                    event.amplified_upgrades[index], attributed);
            }
        }
        if (event.source_relic < kRelicCount)
        {
            Metrics().relic_damage[event.source_relic] += applied_damage;
            ++Metrics().relic_triggers[event.source_relic];
            if (event.origin == EffectOrigin::DamageOverTime)
            {
                const auto relic = static_cast<RelicKind>(event.source_relic);
                RecordRelicEffect(relic, UpgradeEffectMetric::DamageOverTime,
                                  applied_damage);
                RecordRelicEffect(relic, UpgradeEffectMetric::DamageOverTimeEvents);
            }
        }
        if (event.skill < SkillKind::Count && event.source_upgrade < kUpgradeCount &&
            event.source_relic < kRelicCount)
        {
            const auto relic = static_cast<RelicKind>(event.source_relic);
            RecordUpgradeRelicSynergy(
                event.skill, event.source_upgrade, relic,
                UpgradeRelicSynergyMetric::Damage, applied_damage);
            RecordUpgradeRelicSynergy(
                event.skill, event.source_upgrade, relic,
                UpgradeRelicSynergyMetric::DamageEvents);
        }
        bool pickup_made_lethal{};
        if (tick < actors.player.pickup_reward_until && applied_damage != 0)
        {
            const auto pickup_multiplier =
                1.0 + rules.relics.pickup_reward.attack_power_fraction;
            const auto without_pickup = static_cast<std::uint64_t>(std::llround(
                static_cast<double>(event.amount) / pickup_multiplier));
            const auto applied = static_cast<std::uint64_t>(applied_damage);
            const auto without_pickup_applied = std::min<std::uint64_t>(
                without_pickup, static_cast<std::uint64_t>(health_before));
            const auto incremental = applied - std::min(applied, without_pickup_applied);
            pickup_made_lethal = event.source_relic >= kRelicCount &&
                                 event.amount >= health_before &&
                                 without_pickup < static_cast<std::uint64_t>(health_before);
            Metrics().relic_damage[static_cast<std::size_t>(RelicKind::PickupReward)] += incremental;
            RecordRelicEffect(RelicKind::PickupReward,
                              UpgradeEffectMetric::DamageAmplified, incremental);
            if (event.skill < SkillKind::Count && event.source_upgrade < kUpgradeCount)
                RecordUpgradeRelicSynergy(event.skill, event.source_upgrade,
                                          RelicKind::PickupReward,
                                          UpgradeRelicSynergyMetric::Damage,
                                          incremental);
        }
        if (event.origin == EffectOrigin::Original) Metrics().direct_damage += applied_damage;
        else if (event.origin == EffectOrigin::Derived) Metrics().derived_damage += applied_damage;
        else Metrics().damage_over_time += applied_damage;
        const auto attack_points =
            actors.player.stats[static_cast<std::size_t>(StatKind::AttackPower)];
        if (attack_points != 0 && Metrics().detailed_balance_captured)
        {
            const auto multiplier = 1.0 + rules.stats.allocations[static_cast<std::size_t>(StatKind::AttackPower)].amount_per_point * attack_points;
            const auto without_stat = static_cast<std::uint64_t>(
                std::llround(static_cast<double>(applied_damage) / multiplier));
            Metrics().stat_utility[static_cast<std::size_t>(StatKind::AttackPower)] +=
                static_cast<std::uint64_t>(applied_damage) -
                std::min(static_cast<std::uint64_t>(applied_damage), without_stat);
        }
        enemy->cold.last_damage_skill = event.skill;
        enemy->cold.last_damage_origin = event.origin;
        enemy->cold.last_damage_cast = event.cast_id;
        enemy->cold.last_damage_upgrade = event.source_upgrade;
        enemy->cold.last_damage_relic = pickup_made_lethal
            ? static_cast<std::uint8_t>(RelicKind::PickupReward)
            : event.source_relic;
        DispatchAfterDamageRules(*enemy, event);
        if (event.bleed_stacks)
        {
            auto source_upgrade = event.source_upgrade;
            if (event.skill == SkillKind::BasicAttack) source_upgrade = 3;
            else if (event.skill == SkillKind::PiercingShot) source_upgrade = 2;
            else if (event.skill == SkillKind::MultiShot) source_upgrade = 4;
            else if (event.skill == SkillKind::ChargedShot) source_upgrade = 4;
            else if (event.skill == SkillKind::Trap) source_upgrade = 3;
            else if (event.skill == SkillKind::ArrowRain) source_upgrade = 2;
            Float2 trap_position{};
            std::uint64_t trap_owner_id{};
            bool trap_context_found = false;
            if (event.skill == SkillKind::Trap)
            {
                const DomainSignal *context_signal = nullptr;
                if (event.originating_area_id != 0)
                {
                    for (const auto &signal : combat_state.domain_signals)
                    {
                        if (signal.kind != DomainSignalKind::TrapDamaged ||
                            signal.tick != tick || signal.upgrade_cast_id != event.cast_id ||
                            signal.upgrade_owner_id != event.originating_area_id)
                            continue;
                        context_signal = &signal;
                        break;
                    }
                }
                if (context_signal)
                {
                    trap_position = {context_signal->position.x, context_signal->position.z};
                    trap_owner_id = context_signal->upgrade_owner_id;
                    trap_context_found = true;
                }
            }
            ApplyBleed(*enemy, EffectiveAttack(), event.bleed_stacks, event.skill,
                       source_upgrade, event.source_relic);
            if (event.skill == SkillKind::Trap && source_upgrade == 3 &&
                rules.statuses.bleed.maximum_stacks != 0 && trap_context_found &&
                !std::ranges::any_of(combat_state.domain_signals,
                                     [&](const auto &signal) {
                    return signal.kind == DomainSignalKind::UpgradeVisual &&
                           signal.upgrade_skill ==
                               static_cast<std::uint8_t>(SkillKind::Trap) &&
                           signal.upgrade_index == 3 &&
                           signal.upgrade_stage == UpgradeVisualStage::Resolve &&
                           signal.upgrade_cast_id == event.cast_id &&
                           signal.upgrade_owner_id == trap_owner_id &&
                           signal.tick == tick;
                }))
            {
                EmitUpgradeVisual(SkillKind::Trap, 4,
                                  UpgradeVisualStage::Resolve, trap_position, {},
                                  event.cast_id, trap_owner_id);
            }
        }
        if (event.burn)
        {
            const auto had_bleed = enemy->status.bleed_count != 0;
            auto source_upgrade = event.source_upgrade;
            if (event.skill == SkillKind::BasicAttack) source_upgrade = 4;
            else if (event.skill == SkillKind::ExplosiveArrow) source_upgrade = 3;
            else if (event.skill == SkillKind::Trap) source_upgrade = 4;
            else if (event.skill == SkillKind::ArrowRain) source_upgrade = 3;
            ApplyBurn(*enemy, EffectiveAttack(), false, rules.statuses.burn.duration_ticks, event.skill,
                      source_upgrade, event.source_relic);
            if (had_bleed && event.origin == EffectOrigin::Original)
                DispatchStatusAppliedRules(*enemy, event, source_upgrade);
        }
        if (event.slow_reduction > 0.0f)
        {
            auto source_upgrade = event.source_upgrade;
            if (event.skill == SkillKind::ArrowRain) source_upgrade = 5;
            else if (event.skill == SkillKind::Trap) source_upgrade = 5;
            BeginStatusEpisode(*enemy, 2, tick);
            enemy->status.slows.push_back(
                {event.slow_reduction, tick + event.slow_duration,
                 event.skill, source_upgrade, event.source_relic});
            EmitVfx(DomainSignalKind::SlowApplied, enemy->motion.position, {},
                    enemy->life.boss ? 1.4f : 0.75f, 0.025f);
            BindStatusVisual(combat_state.domain_signals.back(), *enemy,
                             event.skill, source_upgrade, 2);
            RecordUpgradeEffect(event.skill, source_upgrade,
                                UpgradeEffectMetric::SlowApplications);
            RecordUpgradeEffect(event.skill, source_upgrade,
                                UpgradeEffectMetric::SlowTargetTicks,
                                event.slow_duration);
        }
        const auto original_player_hit = event.skill < SkillKind::Count &&
                                         event.origin == EffectOrigin::Original;
        if (original_player_hit && enemy->cold.marked_by_skill != SkillKind::Count &&
            enemy->cold.marked_by_skill != event.skill && tick <= enemy->cold.mark_expires)
        {
            const auto coefficient = enemy->cold.marked_damage_coefficient;
            const auto marked_skill = enemy->cold.marked_by_skill;
            enemy->cold.marked_by_skill = SkillKind::Count;
            enemy->cold.mark_expires = 0;
            EmitVfx(DomainSignalKind::MarkTriggered, enemy->motion.position, {},
                    enemy->life.boss ? 1.4f : 0.75f, 0.025f);
            if (marked_skill == SkillKind::Trap)
            {
                auto &signal = combat_state.domain_signals.back();
                signal.upgrade_skill = static_cast<std::uint8_t>(SkillKind::Trap);
                signal.upgrade_index = 6;
                signal.upgrade_stage = UpgradeVisualStage::Resolve;
                signal.upgrade_cast_id = event.cast_id;
                signal.upgrade_owner_id = enemy->id.value;
            }
            RecordUpgradeEffect(marked_skill, 6,
                                UpgradeEffectMetric::ExplosionsCreated);
             QueueAreaDamage(enemy->motion.position, rules.skills[static_cast<std::size_t>(marked_skill)].area_radius,
                        RoundFinalDamage(EffectiveAttack() * coefficient, rules), marked_skill,
                       EffectOrigin::Derived, event.cast_id, 0, false, 0.0f, 0,
                       6);
        }
    }
    combat_state.combat.Clear();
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
    ++telemetry.kills;
    auto &metrics = Metrics();
    if (metrics.detailed_balance_captured)
    {
        const auto enemy_index = EnemyTelemetryIndex(enemy);
        ++metrics.enemy_killed[enemy_index];
        metrics.enemy_lifetime_ticks[enemy_index] += tick - enemy.life.spawned_tick;
        if (enemy.cold.last_damage_skill < SkillKind::Count)
            ++metrics.skill_kills[static_cast<std::size_t>(enemy.cold.last_damage_skill)];
    }
    if (enemy.cold.last_damage_relic < kRelicCount)
    {
        ++Metrics().relic_kills[enemy.cold.last_damage_relic];
        if (enemy.cold.last_damage_origin == EffectOrigin::DamageOverTime)
            RecordRelicEffect(static_cast<RelicKind>(enemy.cold.last_damage_relic),
                              UpgradeEffectMetric::DamageOverTimeKills);
    }
    RecordUpgradeEffect(enemy.cold.last_damage_skill, enemy.cold.last_damage_upgrade,
                        UpgradeEffectMetric::Kills);
    CastRuntime *runtime = enemy.cold.last_damage_cast != 0
                               ? FindCastRuntime(enemy.cold.last_damage_cast)
                               : nullptr;
    const auto xp = EnemyExperience(enemy);
    if (xp)
    {
        if (metrics.detailed_balance_captured)
            ++metrics.pickup_drop_attempts[static_cast<std::size_t>(PickupKind::Experience)];
        SpawnPickup(PickupKind::Experience, enemy.motion.position, xp);
    }
    if (enemy.life.boss)
    {
        if (*enemy.life.boss != BossKind::Final &&
            config.scenario.progression_enabled)
        {
            if (metrics.detailed_balance_captured)
                ++metrics.pickup_drop_attempts[static_cast<std::size_t>(PickupKind::RelicChest)];
            SpawnPickup(PickupKind::RelicChest, enemy.motion.position,
                        rules.relic_drop.guaranteed_boxes_per_mid_boss, true);
            Heal(RoundDamage(actors.player.max_health * rules.relic_drop
                                           .mid_boss_maximum_hp_heal_fraction));
        }
    }
    else
    {
        if (runtime)
        {
            ++runtime->kills;
            if (runtime->skill == SkillKind::ChargedShot && runtime->full_charge &&
                HasUpgrade(runtime->upgrade_mask, 8) &&
                runtime->kills >= rules.upgrades.charged_shot.full_charge_multi_kill_cooldown_refund
                                   .minimum_normal_enemy_kills && !runtime->refund_triggered)
            {
                auto &cooldown = actors.player.cooldowns[
                    static_cast<std::size_t>(SkillKind::ChargedShot) - 1];
                const auto before = cooldown;
                cooldown -= static_cast<Tick>(cooldown * rules.upgrades.charged_shot
                                                   .full_charge_multi_kill_cooldown_refund
                                                   .current_cooldown_refund_fraction);
                const auto saved = before - cooldown;
                RecordUpgradeEffect(SkillKind::ChargedShot, 7,
                                    UpgradeEffectMetric::CooldownTicksSaved,
                                    saved);
                if (saved > 0)
                {
                    EmitUpgradeVisual(SkillKind::ChargedShot, 8,
                                      UpgradeVisualStage::Resolve,
                                      actors.player.position, actors.player.aim,
                                      runtime->cast_id, kPlayerRenderId);
                }
                runtime->refund_triggered = true;
            }
            if (runtime->skill == SkillKind::RicochetArrow &&
                HasUpgrade(runtime->upgrade_mask, 5) &&
                enemy.cold.last_damage_origin == EffectOrigin::Original &&
                runtime->spawn_count < rules.upgrades.ricochet_arrow.kill_small_arrows
                                             .maximum_arrows_per_cast)
            {
                std::array<std::uint64_t, 4> excluded{enemy.id.value};
                const auto &small = rules.upgrades.ricochet_arrow.kill_small_arrows;
                std::uint64_t first_small_arrow_id{};
                Float2 first_small_arrow_position{};
                Float2 first_small_arrow_velocity{};
                for (std::size_t index = 0; index < small.arrows_per_kill; ++index)
                {
                    if (runtime->spawn_count >= small.maximum_arrows_per_cast) break;
                    auto target = NearestEnemy(
                        enemy.motion.position, small.search_radius,
                        std::span(excluded.data(), index + 1));
                    if (!target) break;
                    {
                        auto arrow = FireProjectile(
                                SkillKind::RicochetArrow, enemy.motion.position,
                                Normalize(Subtract(target->motion.position, enemy.motion.position)),
                                 small.damage_multiplier, EffectOrigin::Derived, runtime->cast_id, 0,
                                true, 4);
                        arrow.combat.homing = true;
                        arrow.combat.homing_target = target->id.value;
                        excluded[index + 1] = target->id.value;
                        ++runtime->spawn_count;
                        if (first_small_arrow_id == 0)
                        {
                            first_small_arrow_id = arrow.id.value;
                            first_small_arrow_position = arrow.motion.position;
                            first_small_arrow_velocity = arrow.motion.velocity;
                        }
                    }
                }
                if (first_small_arrow_id != 0)
                    EmitUpgradeVisual(SkillKind::RicochetArrow, 5,
                                      UpgradeVisualStage::Spawn,
                                      first_small_arrow_position,
                                      Normalize(first_small_arrow_velocity),
                                      runtime->cast_id, first_small_arrow_id);
            }
            if (runtime->skill == SkillKind::RicochetArrow &&
                enemy.cold.last_damage_origin == EffectOrigin::Original &&
                HasUpgrade(runtime->upgrade_mask, 6) &&
                !runtime->refund_triggered)
            {
                const auto &chain = rules.upgrades.ricochet_arrow.original_ricochet_kill_new_chain;
                if (auto target = NearestEnemy(enemy.motion.position, chain.search_radius))
                {
                    {
                        auto arrow = FireProjectile(
                                SkillKind::RicochetArrow, enemy.motion.position,
                                 Normalize(Subtract(target->motion.position, enemy.motion.position)),
                                   chain.damage_multiplier, EffectOrigin::Derived, runtime->cast_id, 0, true, 5);
                        arrow.combat.homing = true;
                        arrow.combat.homing_target = target->id.value;
                        arrow.combat.bounce_remaining = static_cast<std::uint8_t>(chain.new_chain_targets - 1);
                        runtime->refund_triggered = true;
                        EmitUpgradeVisual(SkillKind::RicochetArrow, 6,
                                          UpgradeVisualStage::Spawn, arrow.motion.position,
                                          Normalize(arrow.motion.velocity), runtime->cast_id,
                                          arrow.id.value);
                    }
                }
            }
            if (runtime->skill == SkillKind::ArrowRain &&
                HasUpgrade(runtime->upgrade_mask, 7) &&
                enemy.cold.last_damage_origin == EffectOrigin::Original &&
                runtime->transfer_count < rules.upgrades.arrow_rain.area_kill_arrow_outside
                                             .maximum_triggers_per_cast)
            {
                const auto source = std::ranges::find_if(actors.areas, [&](const AreaActor &area) {
                    return !area.dead && area.cast_id == runtime->cast_id &&
                           area.skill == SkillKind::ArrowRain &&
                           area.origin == EffectOrigin::Original;
                });
                if (source != actors.areas.end())
                {
                    std::optional<EnemyRow> target{};
                    auto best = std::numeric_limits<float>::max();
                    for (auto candidate : actors.enemies)
                    {
                        if (candidate.life.dead ||
                            DistanceSquared(source->position, candidate.motion.position) <=
                                source->radius * source->radius)
                        {
                            continue;
                        }
                        const auto distance = DistanceSquared(enemy.motion.position,
                                                              candidate.motion.position);
                        if (distance < best)
                        {
                            target.emplace(candidate);
                            best = distance;
                        }
                    }
                    if (target)
                    {
                        {
                            auto arrow = FireProjectile(
                                    SkillKind::ArrowRain, enemy.motion.position,
                                     Normalize(Subtract(target->motion.position, enemy.motion.position)),
                                       rules.upgrades.arrow_rain.area_kill_arrow_outside.damage_multiplier,
                                       EffectOrigin::Derived, runtime->cast_id, 0, true, 6);
                            arrow.combat.homing = true;
                            arrow.combat.homing_target = target->id.value;
                            ++runtime->transfer_count;
                            EmitUpgradeVisual(SkillKind::ArrowRain, 7,
                                              UpgradeVisualStage::Spawn, arrow.motion.position,
                                              Normalize(arrow.motion.velocity), runtime->cast_id,
                                              arrow.id.value);
                        }
                    }
                }
            }
            if (runtime->skill == SkillKind::Trap &&
                HasUpgrade(runtime->upgrade_mask, 8) &&
                enemy.cold.last_damage_origin == EffectOrigin::Original &&
                runtime->spawn_count < rules.upgrades.trap.trap_kill_small_trap
                                             .maximum_small_traps_per_cast)
            {
                const auto &small = rules.upgrades.trap.trap_kill_small_trap;
                if (auto target = NearestEnemy(
                        enemy.motion.position, std::numeric_limits<float>::max()))
                {
                    {
                        auto &small_trap = SpawnArea(AreaKind::Trap, SkillKind::Trap, target->motion.position,
                                  small.detection_radius, small.damage_multiplier,
                                  static_cast<float>(small.active_duration_ticks) / 60.0f,
                                  static_cast<float>(small.activation_delay_ticks) / 60.0f,
                                  EffectOrigin::Derived, runtime->cast_id, 0,
                                  0.0f, 0.0f, small.explosion_radius, false, 7);
                        EmitUpgradeVisual(SkillKind::Trap, 8,
                                          UpgradeVisualStage::Spawn,
                                          small_trap.position, {}, runtime->cast_id,
                                          small_trap.id.value);
                    }
                    ++runtime->spawn_count;
                }
            }
        }
        ++progression.normal_chest_kills;
        if (metrics.detailed_balance_captured)
        {
            ++metrics.pickup_drop_attempts[static_cast<std::size_t>(PickupKind::Heal)];
            ++metrics.pickup_drop_attempts[static_cast<std::size_t>(PickupKind::Magnet)];
        }
        const auto utility_drop = [&](std::uint32_t &misses,
                                      std::uint64_t purpose,
                                      float chance_multiplier) {
            const auto chance = std::min(
                1.0f, (rules.growth.utility_pickup_base_chance +
                       rules.growth.utility_pickup_miss_increment * misses) *
                          chance_multiplier);
            const auto dropped = RandomUnit(enemy.cold.random_key, purpose) < chance;
            misses = dropped ? 0 : misses + 1;
            return dropped;
        };
        if (RandomUnit(enemy.cold.random_key, 0x4845414Cull) <
            rules.relic_drop.healing_pickup_probability)
        {
            progression.heal_pickup_misses = 0;
            SpawnPickup(PickupKind::Heal, enemy.motion.position,
                        RoundDamage(actors.player.max_health * rules.relic_drop
                                                       .healing_pickup_maximum_hp_heal_fraction));
        }
        else
            ++progression.heal_pickup_misses;
        if (utility_drop(progression.magnet_pickup_misses, 0x4D41474E4554ull,
                         rules.growth.magnet_pickup_chance_multiplier))
        {
            SpawnPickup(PickupKind::Magnet, enemy.motion.position, 1);
        }
        if (config.scenario.progression_enabled &&
            (!rules.relic_drop.stop_normal_box_rolls_after_all_acquired ||
             actors.player.relic_mask != kAllRelicsMask))
        {
            if (metrics.detailed_balance_captured)
                ++metrics.pickup_drop_attempts[static_cast<std::size_t>(PickupKind::RelicChest)];
            const auto chance = std::min(
                rules.relic_drop.normal_enemy_probability_cap,
                rules.relic_drop.normal_enemy_base_probability +
                          rules.relic_drop.normal_enemy_probability_increment_per_kill * progression.normal_chest_kills);
            if (RandomUnit(enemy.cold.random_key, 0x4348455354ull) < chance)
            {
                SpawnPickup(PickupKind::RelicChest, enemy.motion.position, 1);
                progression.normal_chest_kills = 0;
            }
        }
    }
    DispatchEnemyKilledRules(enemy, runtime);
}

void GameSimulation::SimulationWorld::DeathDropPhase()
{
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
            enemy.life.health <= enemy.life.max_health * rules.bosses[static_cast<std::size_t>(
                BossKind::Final)].phase_transition.hp_fraction)
        {
            const auto &transition = rules.bosses[static_cast<std::size_t>(
                BossKind::Final)].phase_transition;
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
    }
    if (final_dead)
    {
        session_phase = SessionPhase::Victory;
        EmitSignal(DomainSignalKind::SessionVictory, actors.player.position);
    }
    else if (actors.player.health <= 0)
    {
        const auto revived = DispatchPlayerDeathRules();
        if (!revived)
        {
            EmitVfx(DomainSignalKind::PlayerDied, actors.player.position, {},
                    1.0f, 0.2f);
            session_phase = SessionPhase::Defeat;
            EmitSignal(DomainSignalKind::SessionDefeat, actors.player.position);
        }
    }
}

} // namespace hs
