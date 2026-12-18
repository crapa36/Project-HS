#include "simulation_combat_helpers.hpp"

#include <algorithm>
#include <cassert>
#include <limits>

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

bool GameSimulation::SimulationWorld::OnProjectileHit(ProjectileRow projectile,
                                                       EnemyRow enemy,
                                                       Float2 contact_position)
{
    RecordHit(projectile, enemy.id.value);
    if (HasRelic(actors.player.relic_mask, RelicKind::ProjectileCadenceReward))
        HandleProjectileCadenceReward();
    const auto cast_hit = IncrementCastHit(projectile.combat.cast_id, enemy.id.value);
    auto &runtime = FindOrCreateCastRuntime(projectile.combat.cast_id, projectile.combat.skill);
    if (!enemy.life.boss) ++runtime.normal_hits;
    auto damage = projectile.combat.damage;
    if (projectile.combat.skill == SkillKind::PiercingShot)
    {
        const auto &piercing = rules.skills[static_cast<std::size_t>(
            SkillKind::PiercingShot)];
        const auto multiplier = std::max(
            piercing.minimum_damage_fraction,
            1.0f - piercing.pierce_damage_decay_fraction *
                       (projectile.combat.hit_count - 1));
        damage = RoundFinalDamage(projectile.combat.damage * multiplier, rules);
    }
    auto bleed = projectile.combat.bleed_stacks;
    auto burn = projectile.combat.burn;
    auto damage_upgrade = projectile.combat.source_upgrade;
    if (damage_upgrade == kNoSource &&
        projectile.combat.skill == SkillKind::BasicAttack &&
        HasUpgrade(projectile.combat.upgrade_mask, 2) && projectile.combat.hit_count > 1)
    {
        damage_upgrade = 1;
        EmitUpgradeVisual(SkillKind::BasicAttack, 2, UpgradeVisualStage::Resolve,
                          contact_position, Normalize(projectile.motion.velocity),
                          projectile.combat.cast_id, projectile.id.value);
    }
    if (damage_upgrade == kNoSource &&
        projectile.combat.skill == SkillKind::MultiShot)
    {
        if (HasUpgrade(projectile.combat.upgrade_mask, 3) && projectile.combat.hit_count > 2)
        {
            damage_upgrade = 2;
            EmitUpgradeVisual(SkillKind::MultiShot, 3, UpgradeVisualStage::Resolve,
                              contact_position, Normalize(projectile.motion.velocity),
                              projectile.combat.cast_id, projectile.id.value);
        }
    }
    if (damage_upgrade == kNoSource &&
        projectile.combat.skill == SkillKind::ChargedShot &&
        HasUpgrade(projectile.combat.upgrade_mask, 4) && projectile.combat.hit_count > 4)
    {
        damage_upgrade = 3;
        EmitUpgradeVisual(SkillKind::ChargedShot, 4, UpgradeVisualStage::Resolve,
                          contact_position, Normalize(projectile.motion.velocity),
                          projectile.combat.cast_id, projectile.id.value);
    }
    if (damage_upgrade == kNoSource &&
        projectile.combat.skill == SkillKind::RicochetArrow &&
        HasUpgrade(projectile.combat.upgrade_mask, 3) && projectile.combat.hit_count > 6)
        damage_upgrade = 2;
    if (damage_upgrade < kUpgradeCount &&
        projectile.combat.source_upgrade == kNoSource)
        RecordUpgradeEffect(projectile.combat.skill, damage_upgrade,
                            UpgradeEffectMetric::ExtraTargetsHit);
    if (projectile.combat.skill == SkillKind::PiercingShot && HasUpgrade(projectile.combat.upgrade_mask, 3))
    {
        bleed = static_cast<std::uint8_t>(std::max<unsigned>(bleed,
            std::min<unsigned>(rules.upgrades.piercing_shot.apply_bleed.bleed_stacks, 255)));
    }
    if (projectile.combat.skill == SkillKind::MultiShot &&
        HasUpgrade(projectile.combat.upgrade_mask, 5) && cast_hit == 1)
    {
        bleed = std::max<std::uint8_t>(bleed, 1);
    }
    // Authored per-cast hit cap (PiercingShot 1, MultiShot 2); zero means unlimited.
    const auto authored_hit_limit = projectile.combat.skill < SkillKind::Count
        ? unsigned{rules.skills[static_cast<std::size_t>(projectile.combat.skill)].maximum_hits_per_target}
        : 0u;
    if (authored_hit_limit == 0 || cast_hit <= authored_hit_limit)
    {
        if (projectile.combat.carried_burn_attack > 0.0f)
        {
            ApplyBurn(enemy, projectile.combat.carried_burn_attack, false,
                      projectile.combat.carried_burn_expires > tick
                          ? projectile.combat.carried_burn_expires - tick
                          : 1,
                      projectile.combat.skill, 3);
            projectile.combat.carried_burn_attack = 0.0f;
        }
        if (projectile.combat.skill == SkillKind::ChargedShot && projectile.combat.full_charge &&
            HasUpgrade(projectile.combat.upgrade_mask, 5) &&
            enemy.status.bleed_count >=
                rules.upgrades.charged_shot.charge_bleed_full_charge_rupture.existing_bleed_stacks_for_rupture)
        {
            QueueDamage(enemy.id.value,
                       RoundFinalDamage(EffectiveAttack() * rules.upgrades.charged_shot
                                       .charge_bleed_full_charge_rupture.rupture_damage_multiplier,
                                       rules),
                       projectile.combat.skill, EffectOrigin::Derived,
                       projectile.combat.cast_id, 0, false, 0.0f, 0, 4);
        }
        if (projectile.combat.skill != SkillKind::ExplosiveArrow ||
            projectile.combat.explosion_radius <= 0.0f)
        {
            QueueDamage(enemy.id.value, damage, projectile.combat.skill, projectile.combat.origin,
                       projectile.combat.cast_id, bleed, burn, 0.0f, 0,
                       damage_upgrade, projectile.combat.source_relic);
            if (projectile.combat.skill == SkillKind::ChargedShot)
            {
                auto &event = combat_state.combat.commands.back();
                const auto &charged = rules.skills[static_cast<std::size_t>(
                    SkillKind::ChargedShot)];
                const auto &charge_upgrades = rules.upgrades.charged_shot;
                const auto add_amplifier = [&](std::uint8_t upgrade,
                                               float coefficient) {
                    if (coefficient <= 0.0f ||
                        event.amplified_count == event.amplified_damage.size())
                        return;
                    const auto index = event.amplified_count++;
                    event.amplified_upgrades[index] = upgrade;
                    event.amplified_damage[index] =
                        RoundFinalDamage(EffectiveAttack() * coefficient, rules);
                };
                if (HasUpgrade(projectile.combat.upgrade_mask, 1))
                    add_amplifier(
                        0, (charge_upgrades.extended_full_charge_explosion
                                .maximum_damage_multiplier -
                            charged.maximum_damage_multiplier) *
                               projectile.combat.charge_ratio);
                if (HasUpgrade(projectile.combat.upgrade_mask, 3))
                    add_amplifier(2,
                                   (charge_upgrades.increase_minimum_charge_damage
                                        .minimum_damage_multiplier -
                                    charged.minimum_damage_multiplier) *
                                      (1.0f - projectile.combat.charge_ratio));
            }
        }
    }

    if (projectile.combat.skill == SkillKind::BasicAttack &&
        HasUpgrade(projectile.combat.upgrade_mask, 6) && projectile.combat.hit_count == 1)
    {
        const auto &slow_rule = rules.upgrades.basic_attack.first_hit_slow_and_cooldown;
        BeginStatusEpisode(enemy, 2, tick);
        enemy.status.slows.push_back({slow_rule.slow_fraction,
                                      tick + slow_rule.slow_duration_ticks,
                                      SkillKind::BasicAttack, 5});
        EmitVfx(DomainSignalKind::SlowApplied, enemy.motion.position, {},
                enemy.life.boss ? 1.4f : 0.75f, 0.025f);
        BindStatusVisual(combat_state.domain_signals.back(), enemy,
                         SkillKind::BasicAttack, 5, 2);
        RecordUpgradeEffect(SkillKind::BasicAttack, 5,
                            UpgradeEffectMetric::SlowApplications);
        RecordUpgradeEffect(SkillKind::BasicAttack, 5,
                            UpgradeEffectMetric::SlowTargetTicks,
                             slow_rule.slow_duration_ticks);
        auto &longest = *std::ranges::max_element(actors.player.cooldowns);
        const auto before = longest;
        longest = longest > slow_rule.cooldown_reduction_ticks
                      ? longest - slow_rule.cooldown_reduction_ticks
                      : 0;
        RecordUpgradeEffect(SkillKind::BasicAttack, 5,
                            UpgradeEffectMetric::CooldownTicksSaved,
                            before - longest);
        if (before > longest)
            EmitUpgradeVisual(SkillKind::BasicAttack, 6,
                              UpgradeVisualStage::Spawn, actors.player.position,
                              actors.player.aim, projectile.combat.cast_id,
                              kPlayerRenderId);
    }
    if (projectile.combat.skill == SkillKind::PiercingShot &&
        HasUpgrade(projectile.combat.upgrade_mask, 6) && !enemy.life.boss)
    {
        const auto &align = rules.upgrades.piercing_shot.align_hit_normal_enemy;
        const auto before = enemy.motion.position;
        const auto displacement = Multiply(Normalize(projectile.motion.velocity),
                                           align.move_distance);
        QueueEnemyDisplacement(enemy, displacement);
        EmitVfx(DomainSignalKind::Push, before,
                Normalize(projectile.motion.velocity), 1.0f,
                0.75f);
        EmitUpgradeVisual(SkillKind::PiercingShot, 6,
                          UpgradeVisualStage::Resolve, before,
                          Normalize(projectile.motion.velocity), projectile.combat.cast_id,
                          projectile.id.value);
        RecordUpgradeDisplacement(SkillKind::PiercingShot, 5, before,
                                  Add(before, displacement));
    }
    if (projectile.combat.skill == SkillKind::PiercingShot &&
        HasUpgrade(projectile.combat.upgrade_mask, 7))
    {
        if (runtime.transfer_count == 0)
        {
            if (!enemy.status.burn)
                ApplyBurn(enemy, EffectiveAttack(), false, rules.statuses.burn.duration_ticks,
                          projectile.combat.skill, 6);
            runtime.has_stored_burn = true;
            runtime.stored_burn_attack = enemy.status.burn->attack_snapshot;
            runtime.stored_burn_remaining = enemy.status.burn->expires > tick
                ? enemy.status.burn->expires - tick
                : 1;
            runtime.transfer_count = 1;
        }
        else if (runtime.transfer_count <
                     1 + rules.upgrades.piercing_shot.apply_and_transfer_burn
                             .maximum_transfer_targets &&
                 runtime.has_stored_burn)
        {
            const auto source = projectile.combat.hit_ids.size() >= 2
                                     ? FindEnemy(projectile.combat.hit_ids[projectile.combat.hit_ids.size() - 2])
                                     : std::nullopt;
            EmitVfxLine(DomainSignalKind::BurnTransferred,
                        source ? source->motion.position : projectile.motion.previous_position,
                        enemy.motion.position);
            BindUpgradeLink(combat_state.domain_signals.back(), projectile.combat.skill,
                            6, projectile.combat.cast_id);
            ApplyBurn(enemy, runtime.stored_burn_attack, false,
                      runtime.stored_burn_remaining, projectile.combat.skill, 6);
            ++runtime.transfer_count;
        }
    }
    if (projectile.combat.skill == SkillKind::ChargedShot &&
        HasUpgrade(projectile.combat.upgrade_mask, 6) && !runtime.triggered &&
        (enemy.life.boss || runtime.normal_hits >= rules.upgrades.charged_shot.boss_or_fifth_pierce_split.normal_enemy_pierce_count))
    {
        runtime.triggered = true;
        const auto direction = Normalize(projectile.motion.velocity);
        const auto &split = rules.upgrades.charged_shot.boss_or_fifth_pierce_split;
        for (std::uint32_t index = 0; index < split.projectile_count; ++index)
            {
                auto child = FireProjectile(projectile.combat.skill, projectile.motion.position,
                               Rotate(direction, split.angles_degrees[index]),
                               split.damage_multiplier,
                               EffectOrigin::Derived, projectile.combat.cast_id, 0, true, 5);
                EmitUpgradeVisual(SkillKind::ChargedShot, 6,
                                  UpgradeVisualStage::Spawn, child.motion.position,
                                  Normalize(child.motion.velocity), projectile.combat.cast_id,
                                  child.id.value);
            }
    }
    if (projectile.combat.skill == SkillKind::ChargedShot &&
        HasUpgrade(projectile.combat.upgrade_mask, 7) && runtime.transfer_count == 0)
    {
        if (!enemy.status.burn)
            ApplyBurn(enemy, EffectiveAttack(), false, rules.statuses.burn.duration_ticks,
                       projectile.combat.skill, 6);
        runtime.transfer_count = 1;
        RecordUpgradeEffect(SkillKind::ChargedShot, 6,
                            UpgradeEffectMetric::ExplosionsCreated);
        const auto &burn_explosion = rules.upgrades.charged_shot.first_hit_burn_explosion;
        QueueAreaDamage(enemy.motion.position, burn_explosion.radius,
                   RoundFinalDamage(EffectiveAttack() * burn_explosion.damage_multiplier, rules), projectile.combat.skill,
                   EffectOrigin::Derived, projectile.combat.cast_id, 0, false, 0.0f, 0, 6);
        EmitVfx(DomainSignalKind::LargeExplosion, enemy.motion.position, {},
                burn_explosion.radius, 0.15f, 0, 0, ExplosionGeometry(burn_explosion.radius));
        auto &burn_signal = combat_state.domain_signals.back();
        burn_signal.upgrade_skill = static_cast<std::uint8_t>(projectile.combat.skill);
        burn_signal.upgrade_index = 6;
        burn_signal.upgrade_stage = UpgradeVisualStage::Resolve;
        burn_signal.upgrade_cast_id = projectile.combat.cast_id;
        burn_signal.upgrade_owner_id = projectile.id.value;
        burn_signal.geometry.source_id = burn_signal.upgrade_owner_id;
    }
    if (projectile.combat.skill == SkillKind::MultiShot &&
        HasUpgrade(projectile.combat.upgrade_mask, 6) &&
        projectile.combat.origin == EffectOrigin::Original &&
        runtime.transfer_count < rules.upgrades.multishot.apply_burn_and_transfer_arrow
                                  .maximum_transfers_per_cast)
    {
        if (!enemy.status.burn)
            ApplyBurn(enemy, EffectiveAttack(), false, rules.statuses.burn.duration_ticks,
                       projectile.combat.skill, 5);
        std::optional<EnemyRow> target{};
        auto best = std::numeric_limits<float>::max();
        for (auto candidate : actors.enemies)
        {
            if (candidate.life.dead || candidate.id.value == enemy.id.value ||
                candidate.status.burn)
                continue;
            const auto distance = DistanceSquared(enemy.motion.position, candidate.motion.position);
            if (distance < best)
            {
                best = distance;
                target.emplace(candidate);
            }
        }
        if (target)
        {
            {
                auto arrow = FireProjectile(
                        projectile.combat.skill, enemy.motion.position,
                        Normalize(Subtract(target->motion.position, enemy.motion.position)),
                        rules.upgrades.multishot.apply_burn_and_transfer_arrow
                            .damage_multiplier,
                        EffectOrigin::Derived, projectile.combat.cast_id,
                        static_cast<std::uint8_t>(projectile.combat.upgrade_mask &
                                                  (std::uint8_t{1} << 7)),
                        true, 5);
                arrow.combat.homing = true;
                arrow.combat.homing_target = target->id.value;
                arrow.combat.burn = true;
                ++runtime.transfer_count;
                EmitVfxLine(DomainSignalKind::BurnTransferred,
                            enemy.motion.position, target->motion.position);
                BindUpgradeLink(combat_state.domain_signals.back(), projectile.combat.skill,
                                5, projectile.combat.cast_id);
                EmitUpgradeVisual(SkillKind::MultiShot, 6,
                                  UpgradeVisualStage::Spawn, arrow.motion.position,
                                  Normalize(arrow.motion.velocity), projectile.combat.cast_id,
                                  arrow.id.value);
            }
        }
    }
    if (projectile.combat.skill == SkillKind::ExplosiveArrow &&
        projectile.combat.origin == EffectOrigin::Original &&
        HasUpgrade(projectile.combat.upgrade_mask, 7))
    {
        const auto &mark = rules.upgrades.explosive_arrow.direct_hit_mark_other_active_explosion;
        BeginStatusEpisode(enemy, 3, tick);
        enemy.cold.marked_by_skill = projectile.combat.skill;
        enemy.cold.marked_damage_coefficient = mark.mark_explosion_damage_multiplier;
        enemy.cold.mark_expires = tick + mark.mark_duration_ticks;
        EmitVfx(DomainSignalKind::MarkApplied, enemy.motion.position, {},
                enemy.life.boss ? 1.4f : 0.75f, 0.025f);
        BindStatusVisual(combat_state.domain_signals.back(), enemy,
                         SkillKind::ExplosiveArrow, 6, 3);
        RecordUpgradeEffect(SkillKind::ExplosiveArrow, 6,
                            UpgradeEffectMetric::ExplosionsCreated);
        QueueAreaDamage(enemy.motion.position,
                   rules.skills[static_cast<std::size_t>(SkillKind::ExplosiveArrow)]
                       .area_radius,
                    RoundFinalDamage(EffectiveAttack() * mark.immediate_explosion_damage_multiplier, rules),
                   projectile.combat.skill,
                   EffectOrigin::Derived, projectile.combat.cast_id, 0, false,
                    0.0f, 0, 6);
        EmitUpgradeVisual(SkillKind::ExplosiveArrow, 7,
                          UpgradeVisualStage::Resolve, enemy.motion.position, {},
                          projectile.combat.cast_id, projectile.id.value);
        RecordUpgradeEffect(SkillKind::ExplosiveArrow, 6,
                            UpgradeEffectMetric::MarksApplied);
    }
    if (projectile.combat.skill == SkillKind::RetreatShot &&
        HasUpgrade(projectile.combat.upgrade_mask, 4) &&
        runtime.spawn_count < rules.upgrades.retreat_shot.apply_bleed_and_tracking_arrow
                                  .maximum_triggers_per_cast)
    {
        const auto &tracking = rules.upgrades.retreat_shot.apply_bleed_and_tracking_arrow;
        if (enemy.status.bleed_count == 0)
            ApplyBleed(enemy, EffectiveAttack(), static_cast<std::uint8_t>(std::min<unsigned>(tracking.bleed_stacks, 255)), projectile.combat.skill, 3);
        if (auto target = NearestEnemy(
                enemy.motion.position,
                tracking.search_radius,
                std::span(projectile.combat.hit_ids)))
        {
            {
                auto arrow = FireProjectile(projectile.combat.skill, enemy.motion.position,
                        Normalize(Subtract(target->motion.position, enemy.motion.position)),
                        tracking.damage_multiplier,
                        EffectOrigin::Derived, projectile.combat.cast_id, 0, true, 3);
                arrow.combat.homing = true;
                arrow.combat.homing_target = target->id.value;
                ++runtime.spawn_count;
                EmitUpgradeVisual(SkillKind::RetreatShot, 4,
                                  UpgradeVisualStage::Spawn, arrow.motion.position,
                                  Normalize(arrow.motion.velocity), projectile.combat.cast_id,
                                  arrow.id.value);
            }
        }
    }
    if (projectile.combat.skill == SkillKind::RetreatShot &&
        HasUpgrade(projectile.combat.upgrade_mask, 7) && !runtime.triggered &&
        (enemy.life.boss || runtime.normal_hits >=
             rules.upgrades.retreat_shot.boss_or_three_normal_hits_heal
                 .minimum_normal_enemy_hits))
    {
        runtime.triggered = true;
        RecordUpgradeEffect(
            SkillKind::RetreatShot, 6, UpgradeEffectMetric::Activations);
        RecordUpgradeEffect(
            SkillKind::RetreatShot, 6, UpgradeEffectMetric::Healing,
            Heal(RoundDamage(actors.player.max_health * rules.upgrades.retreat_shot
                                 .boss_or_three_normal_hits_heal.maximum_hp_heal_fraction)));
        EmitUpgradeVisual(SkillKind::RetreatShot, 7,
                          UpgradeVisualStage::Resolve, actors.player.position,
                          {}, projectile.combat.cast_id, projectile.id.value);
    }

    if (projectile.combat.origin == EffectOrigin::Original)
    {
        const auto direction = Normalize(projectile.motion.velocity);
        if (projectile.combat.skill == SkillKind::BasicAttack &&
            HasUpgrade(projectile.combat.upgrade_mask, 3) && projectile.combat.hit_count == 1)
        {
            const auto &split = rules.upgrades.basic_attack.first_hit_split;
            std::uint64_t first_child_id{};
            Float2 first_child_position{};
            Float2 first_child_velocity{};
            for (std::uint32_t index = 0; index < split.projectile_count; ++index)
            {
                auto child = FireProjectile(
                        projectile.combat.skill, projectile.motion.position,
                        Rotate(direction, split.angles_degrees[index]),
                        split.damage_multiplier, EffectOrigin::Derived,
                        projectile.combat.cast_id, 0, true, 2);
                // Split children must not re-hit enemies the parent already struck.
                child.combat.hit_ids = projectile.combat.hit_ids;
                if (first_child_id == 0)
                {
                    first_child_id = child.id.value;
                    first_child_position = child.motion.position;
                    first_child_velocity = child.motion.velocity;
                }
            }
            if (first_child_id != 0)
                EmitUpgradeVisual(SkillKind::BasicAttack, 3,
                                  UpgradeVisualStage::Spawn, first_child_position,
                                  Normalize(first_child_velocity), projectile.combat.cast_id,
                                  first_child_id);
        }
        if (projectile.combat.skill == SkillKind::MultiShot &&
            HasUpgrade(projectile.combat.upgrade_mask, 2) && projectile.combat.hit_count == 1)
        {
            const auto &split = rules.upgrades.multishot.original_arrow_first_hit_split;
            for (std::uint32_t index = 0; index < split.projectile_count_per_original; ++index)
                {
                    auto child = FireProjectile(projectile.combat.skill, projectile.motion.position,
                                   Rotate(direction, split.angles_degrees[index]),
                                   split.damage_multiplier, EffectOrigin::Derived, projectile.combat.cast_id,
                                   static_cast<std::uint8_t>(projectile.combat.upgrade_mask &
                                                             (std::uint8_t{1} << 7)),
                                   true, 1);
                    EmitUpgradeVisual(SkillKind::MultiShot, 2,
                                      UpgradeVisualStage::Spawn, child.motion.position,
                                      Normalize(child.motion.velocity), projectile.combat.cast_id,
                                      child.id.value);
                }
        }
        if (projectile.combat.skill == SkillKind::PiercingShot &&
            HasUpgrade(projectile.combat.upgrade_mask, 5) &&
            projectile.combat.hit_count % rules.upgrades.piercing_shot
                                      .per_three_pierces_perpendicular.normal_enemy_pierce_interval == 0)
        {
            const auto &split = rules.upgrades.piercing_shot.per_three_pierces_perpendicular;
            for (std::uint32_t index = 0; index < split.projectile_count; ++index)
            {
                const auto angle = index == 0 ? -split.angle_from_direction
                                              : split.angle_from_direction;
                {
                    auto child = FireProjectile(projectile.combat.skill, projectile.motion.position, Rotate(direction, angle),
                                   split.damage_multiplier, EffectOrigin::Derived, projectile.combat.cast_id,
                                   0, true, 4);
                    child.combat.hit_ids = projectile.combat.hit_ids;
                    EmitUpgradeVisual(SkillKind::PiercingShot, 5,
                                      UpgradeVisualStage::Spawn, child.motion.position,
                                      Normalize(child.motion.velocity), projectile.combat.cast_id,
                                      child.id.value);
                }
            }
        }
    }
    const auto hit_height = enemy.life.boss ? 1.4f : 0.75f;
    if (const auto impact = ProjectileImpactKind(projectile);
        impact != DomainSignalKind::Count)
        EmitVfx(impact, contact_position,
                {projectile.motion.velocity.x, projectile.motion.velocity.y}, 1.0f,
                projectile.combat.player_owned ? 1.05f : 0.45f, 0, 0,
                ProjectileImpactGeometry(projectile));
    constexpr auto hit_scale = 1.0f;
    const auto hit_direction = Normalize(projectile.motion.velocity);
    if (projectile.combat.skill == SkillKind::ChargedShot && projectile.combat.full_charge)
        EmitVfx(DomainSignalKind::HeavyHit, enemy.motion.position,
                hit_direction, hit_scale, hit_height);
    else if (projectile.combat.skill == SkillKind::RicochetArrow)
        EmitVfx(DomainSignalKind::RicochetArrowHit, enemy.motion.position,
                hit_direction, hit_scale, hit_height);
    else if (projectile.combat.skill == SkillKind::BasicAttack)
        EmitVfx(DomainSignalKind::BasicAttackImpact, enemy.motion.position,
                hit_direction, hit_scale, hit_height);
    else
        EmitVfx(DomainSignalKind::ProjectileHit, enemy.motion.position,
                hit_direction, hit_scale, hit_height,
                static_cast<std::uint8_t>(projectile.combat.skill));

    if (projectile.combat.skill == SkillKind::RicochetArrow && !projectile.combat.returning && projectile.combat.bounce_remaining > 0)
    {
        if (HasUpgrade(projectile.combat.upgrade_mask, 3))
        {
            if (enemy.status.bleed_count == 0)
                ApplyBleed(enemy, EffectiveAttack(), 1, projectile.combat.skill, 2);
        }
        const auto &ricochet_upgrades = rules.upgrades.ricochet_arrow;
        if (HasUpgrade(projectile.combat.upgrade_mask, 3) &&
            runtime.transfer_count < ricochet_upgrades.apply_bleed_and_extend_ricochets
                                      .maximum_additional_ricochets)
        {
            const auto previous_bounces = projectile.combat.bounce_remaining;
            projectile.combat.bounce_remaining = static_cast<std::uint8_t>(
                projectile.combat.bounce_remaining + ricochet_upgrades.apply_bleed_and_extend_ricochets
                                                   .additional_ricochets_per_bleeding_hit);
            if (projectile.combat.bounce_remaining > previous_bounces)
                projectile.episodes.bleed_extend_ticks.push_back(tick);
            runtime.transfer_count = static_cast<std::uint8_t>(
                runtime.transfer_count + ricochet_upgrades.apply_bleed_and_extend_ricochets
                                             .additional_ricochets_per_bleeding_hit);
            RecordUpgradeEffect(SkillKind::RicochetArrow, 2,
                                UpgradeEffectMetric::ExtraBounces);
        }
        --projectile.combat.bounce_remaining;
        std::optional<EnemyRow> next{};
        auto best_bleed = false;
        const auto search_radius = rules.skills[static_cast<std::size_t>(SkillKind::RicochetArrow)]
                                       .ricochet_search_radius;
        auto best_distance = search_radius * search_radius;
        const auto excluded = std::span(projectile.combat.hit_ids);
        auto &query = combat_state.nearest_query;
        CollectEnemies(projectile.motion.position, search_radius, query);
        for (const auto row : query.rows)
        {
            auto candidate = actors.enemies[row];
            if (candidate.life.dead ||
                std::ranges::find(excluded, candidate.id.value) != excluded.end())
                continue;
            const auto distance = DistanceSquared(projectile.motion.position, candidate.motion.position);
            if (distance > search_radius * search_radius) continue;
            const auto bleeding = candidate.status.bleed_count > 0;
            if (!next || (bleeding && !best_bleed) ||
                (bleeding == best_bleed && distance < best_distance))
            {
                next.emplace(candidate);
                best_bleed = bleeding;
                best_distance = distance;
            }
        }
        if (next)
        {
            EmitVfxLine(DomainSignalKind::RicochetLinked, enemy.motion.position, next->motion.position);
            if (projectile.combat.origin == EffectOrigin::Original &&
                HasUpgrade(projectile.combat.upgrade_mask, 2) && projectile.combat.hit_count == 1)
                BindUpgradeLink(combat_state.domain_signals.back(), projectile.combat.skill,
                                1, projectile.combat.cast_id);
            else if (projectile.combat.origin == EffectOrigin::Derived && projectile.combat.source_upgrade == 5)
                BindUpgradeLink(combat_state.domain_signals.back(), projectile.combat.skill,
                                5, projectile.combat.cast_id);
            if (projectile.combat.origin == EffectOrigin::Original &&
                HasUpgrade(projectile.combat.upgrade_mask, 7))
            {
                Tick *longest{};
                for (std::size_t index = 0; index < actors.player.cooldowns.size(); ++index)
                {
                    if (index == static_cast<std::size_t>(
                                     SkillKind::RicochetArrow) - 1)
                        continue;
                    if (!longest || actors.player.cooldowns[index] > *longest)
                        longest = &actors.player.cooldowns[index];
                }
                if (longest)
                {
                    const auto before = *longest;
                    const auto maximum = ricochet_upgrades.ricochet_cooldown_reduction
                                             .maximum_reduction_ticks;
                    const auto available = maximum > runtime.cooldown_ticks_saved
                        ? maximum - runtime.cooldown_ticks_saved : 0;
                    const auto reduction = std::min(
                        ricochet_upgrades.ricochet_cooldown_reduction
                            .cooldown_reduction_per_ricochet_ticks,
                        available);
                    *longest = before > reduction ? before - reduction : 0;
                    const auto saved = before - *longest;
                    runtime.cooldown_ticks_saved += saved;
                    RecordUpgradeEffect(SkillKind::RicochetArrow, 6,
                                        UpgradeEffectMetric::CooldownTicksSaved,
                                        saved);
                    if (saved > 0)
                    {
                        EmitUpgradeVisual(SkillKind::RicochetArrow, 7,
                                          UpgradeVisualStage::Resolve,
                                          actors.player.position, actors.player.aim,
                                          projectile.combat.cast_id, kPlayerRenderId);
                    }
                }
            }
            if (HasUpgrade(projectile.combat.upgrade_mask, 4) &&
                ricochet_upgrades.apply_and_copy_burn_to_next_target.enabled)
            {
                if (!enemy.status.burn)
                    ApplyBurn(enemy, EffectiveAttack(), false, rules.statuses.burn.duration_ticks,
                              projectile.combat.skill, 3);
                EmitVfxLine(DomainSignalKind::BurnTransferred,
                            enemy.motion.position, next->motion.position);
                BindUpgradeLink(combat_state.domain_signals.back(), projectile.combat.skill,
                                3, projectile.combat.cast_id);
                projectile.combat.carried_burn_attack = enemy.status.burn->attack_snapshot;
                projectile.combat.carried_burn_expires = enemy.status.burn->expires;
            }
            if (projectile.combat.origin == EffectOrigin::Original &&
                HasUpgrade(projectile.combat.upgrade_mask, 2) && projectile.combat.hit_count == 1)
            {
                {
                    auto branch = FireProjectile(
                            projectile.combat.skill, projectile.motion.position,
                             Normalize(Subtract(next->motion.position, projectile.motion.position)),
                             ricochet_upgrades.first_ricochet_branch_chain.damage_multiplier,
                            EffectOrigin::Derived, projectile.combat.cast_id, 0, true, 1);
                    branch.combat.homing = true;
                    branch.combat.homing_target = next->id.value;
                    branch.combat.bounce_remaining = static_cast<std::uint8_t>(
                        ricochet_upgrades.first_ricochet_branch_chain.maximum_targets - 1);
                    EmitUpgradeVisual(SkillKind::RicochetArrow, 2,
                                      UpgradeVisualStage::Spawn, branch.motion.position,
                                      Normalize(branch.motion.velocity), projectile.combat.cast_id,
                                      branch.id.value);
                }
            }
            projectile.combat.homing = true;
            projectile.combat.homing_target = next->id.value;
            projectile.motion.velocity = Multiply(Normalize(Subtract(next->motion.position,
                                                              projectile.motion.position)),
                                            projectile.motion.speed);
            projectile.motion.remaining_range = search_radius;
            return true;
        }
        if (projectile.combat.origin == EffectOrigin::Original)
        {
            runtime.terminal_target = enemy.id.value;
        }
    }
    if (projectile.combat.skill == SkillKind::RicochetArrow &&
        HasUpgrade(projectile.combat.upgrade_mask, 1) && !projectile.combat.returning)
    {
        const auto &ricochet_upgrades = rules.upgrades.ricochet_arrow;
        projectile.combat.returning = true;
        projectile.episodes.return_started_tick = tick;
        projectile.episodes.return_start_position = projectile.motion.position;
        projectile.combat.source_upgrade = 0;
        projectile.combat.homing = false;
        projectile.combat.homing_target = 0;
        projectile.combat.hit_count = 0;
        projectile.combat.hit_ids.clear();
        projectile.combat.pierce_remaining = static_cast<std::uint8_t>(
            ricochet_upgrades.return_to_player_rehit.maximum_rehit_targets);
        projectile.combat.damage = RoundFinalDamage(EffectiveAttack() *
                                             ricochet_upgrades.return_to_player_rehit.damage_multiplier,
                                             rules);
        projectile.motion.remaining_range = std::max(0.1f,
            Length(Subtract(actors.player.position, projectile.motion.position)));
        projectile.motion.velocity = Multiply(
            Normalize(Subtract(actors.player.position, projectile.motion.position)),
            projectile.motion.speed);
        return true;
    }
    if (projectile.combat.pierce_remaining == 255)
    {
        if (enemy.life.boss) projectile.combat.dead = true;
    }
    else if (projectile.combat.pierce_remaining > 0)
    {
        --projectile.combat.pierce_remaining;
    }
    else
    {
        projectile.combat.dead = true;
    }
    return false;
}

void GameSimulation::SimulationWorld::ExplodeProjectile(ProjectileRow projectile)
{
    if (projectile.combat.explosion_radius <= 0.0f)
    {
        return;
    }
    if (projectile.combat.origin == EffectOrigin::Original &&
        projectile.combat.skill == SkillKind::ExplosiveArrow &&
        HasUpgrade(projectile.combat.upgrade_mask, 6))
    {
        const auto &pull = rules.upgrades.explosive_arrow.pre_explosion_pull;
        EmitVfx(DomainSignalKind::Pull, projectile.motion.position, {},
                pull.pull_radius, 0.12f);
        auto geometry = ExplosionGeometry(pull.pull_radius);
        geometry.source_id = projectile.id.value;
        EmitUpgradeVisual(SkillKind::ExplosiveArrow, 6,
                          UpgradeVisualStage::Resolve, projectile.motion.position, {},
                          projectile.combat.cast_id, projectile.id.value,
                          geometry);
        CollectEnemiesWithin(projectile.motion.position, pull.pull_radius,
                             combat_state.explosion_query);
        for (const auto row : combat_state.explosion_query.rows)
        {
            auto enemy = actors.enemies[row];
            if (!enemy.life.dead && !enemy.life.boss &&
                DistanceSquared(projectile.motion.position, enemy.motion.position) <=
                    pull.pull_radius * pull.pull_radius)
            {
                const auto before = enemy.motion.position;
                const auto delta = Subtract(projectile.motion.position, enemy.motion.position);
                const auto displacement = Multiply(Normalize(delta),
                                                    std::min(pull.pull_radius, Length(delta)));
                QueueEnemyDisplacement(enemy, displacement);
                RecordUpgradeDisplacement(SkillKind::ExplosiveArrow, 5, before,
                                          Add(before, displacement));
            }
        }
    }
    const auto explosion_source =
        projectile.combat.explosion_source_upgrade < kUpgradeCount
            ? projectile.combat.explosion_source_upgrade
            : projectile.combat.source_upgrade;
    RecordUpgradeEffect(projectile.combat.skill, explosion_source,
                        UpgradeEffectMetric::ExplosionsCreated);
    QueueAreaDamage(projectile.motion.position, projectile.combat.explosion_radius,
               projectile.combat.explosion_damage != 0 ? projectile.combat.explosion_damage
                                                : projectile.combat.damage,
               projectile.combat.skill, projectile.combat.origin, projectile.combat.cast_id, 0, false, 0.0f, 0,
               explosion_source,
               projectile.combat.source_relic);
    if (projectile.combat.origin == EffectOrigin::Original &&
        projectile.combat.skill == SkillKind::ExplosiveArrow)
    {
        if (HasUpgrade(projectile.combat.upgrade_mask, 1))
        {
            const auto &reexplosion = rules.upgrades.explosive_arrow.delayed_reexplosion;
            ScheduleAction({tick + reexplosion.delay_ticks, ScheduledKind::Explosion,
                      projectile.combat.skill, projectile.motion.position, {}, reexplosion.damage_multiplier,
                      reexplosion.radius, 0.0f, 1,
                      0, EffectOrigin::Derived,
                      projectile.combat.cast_id, 0});
        }
        if (HasUpgrade(projectile.combat.upgrade_mask, 2))
        {
            const auto &satellite = rules.upgrades.explosive_arrow.three_delayed_satellite_bombs;
            for (std::uint32_t index = 0; index < satellite.bomb_count; ++index)
            {
                const auto position = Add(projectile.motion.position, Multiply(
                    Rotate({0.0f, 1.0f}, index * satellite.angular_spacing), satellite.placement_radius));
                if (!ContainsArenaPoint(rules.arena_boundary, position, 0.0f))
                    continue;
                ScheduleAction({tick + satellite.delay_ticks, ScheduledKind::Explosion, projectile.combat.skill,
                          position,
                          {}, satellite.damage_multiplier, satellite.explosion_radius, 0.0f, 1, 0,
                          EffectOrigin::Derived, projectile.combat.cast_id, 1});
            }
        }
        if (HasUpgrade(projectile.combat.upgrade_mask, 3))
        {
            const auto &fragments = rules.upgrades.explosive_arrow.eight_direction_fragments;
            const auto step = 360.0f / static_cast<float>(fragments.direction_count);
            for (std::uint32_t index = 0; index < fragments.direction_count; ++index)
            {
                {
                    auto fragment = FireProjectile(
                            projectile.combat.skill, projectile.motion.position,
                            Rotate({0.0f, 1.0f}, index * step), fragments.damage_multiplier,
                            EffectOrigin::Derived, projectile.combat.cast_id, 0, true, 2);
                    fragment.motion.radius *= fragments.collision_radius_multiplier;
                    fragment.combat.pierce_remaining = static_cast<std::uint8_t>(fragments.pierce);

                    // The shard visual is emitted only after the projectile has
                    // been fully initialized.  Its owner is the actual child
                    // projectile, so presentation can keep one stable identity
                    // for the lifetime of this cosmetic activation.
                    DomainSignal signal;
                    signal.sequence = NextSimulationSequence(event_sequence);
                    signal.tick = tick;
                    signal.session_id = session_id;
                    signal.kind = DomainSignalKind::UpgradeVisual;
                    signal.position = {fragment.motion.position.x, 1.05f, fragment.motion.position.y};
                    const auto fragment_direction = Normalize(fragment.motion.velocity);
                    signal.direction = {fragment_direction.x, 0.0f, fragment_direction.y};
                    signal.upgrade_skill = static_cast<std::uint8_t>(projectile.combat.skill);
                    signal.upgrade_index = 2;
                    signal.upgrade_stage = UpgradeVisualStage::Spawn;
                    signal.upgrade_cast_id = projectile.combat.cast_id;
                    signal.upgrade_owner_id = fragment.id.value;
                    combat_state.domain_signals.push_back(signal);
                }
            }
        }
        if (HasUpgrade(projectile.combat.upgrade_mask, 4))
        {
            const auto &fire = rules.upgrades.explosive_arrow.explosion_leaves_burning_area;
            SpawnArea(AreaKind::Damage, projectile.combat.skill, projectile.motion.position,
                      fire.radius, fire.damage_multiplier_per_tick,
                      static_cast<float>(fire.duration_ticks) / 60.0f, 0.0f,
                      EffectOrigin::Derived,
                      projectile.combat.cast_id, 0, 0.0f, 0.0f, 0.0f, true, 3);
        }
        if (HasUpgrade(projectile.combat.upgrade_mask, 5))
        {
            const auto &blood = rules.upgrades.explosive_arrow.apply_bleed_and_blood_explosions;
            std::uint8_t blood_explosions{};
            CollectEnemiesWithin(projectile.motion.position, blood.radius,
                                 combat_state.explosion_query);
            for (const auto row : combat_state.explosion_query.rows)
            {
                auto enemy = actors.enemies[row];
                if (blood_explosions >= blood.maximum_explosions_per_cast) break;
                if (!enemy.life.dead &&
                    DistanceSquared(projectile.motion.position, enemy.motion.position) <=
                        blood.radius * blood.radius)
                {
                    if (enemy.status.bleed_count == 0)
                        ApplyBleed(enemy, EffectiveAttack(), static_cast<std::uint8_t>(blood.bleed_stacks),
                                   projectile.combat.skill, 4);
                    QueueAreaDamage(enemy.motion.position, blood.radius,
                                RoundFinalDamage(EffectiveAttack() * blood.damage_multiplier, rules),
                               projectile.combat.skill, EffectOrigin::Derived,
                               projectile.combat.cast_id, 0, false, 0.0f, 0, 4);
                    EmitVfx(DomainSignalKind::SmallExplosion, enemy.motion.position,
                            {}, blood.radius, 0.15f, 0, 0, ExplosionGeometry(blood.radius));
                    auto &blood_signal = combat_state.domain_signals.back();
                    blood_signal.upgrade_skill = static_cast<std::uint8_t>(projectile.combat.skill);
                    blood_signal.upgrade_index = 4;
                    blood_signal.upgrade_stage = UpgradeVisualStage::Resolve;
                    blood_signal.upgrade_cast_id = projectile.combat.cast_id;
                    blood_signal.upgrade_owner_id = projectile.id.value;
                    blood_signal.geometry.source_id = blood_signal.upgrade_owner_id;
                    RecordUpgradeEffect(SkillKind::ExplosiveArrow, 4,
                                        UpgradeEffectMetric::ExplosionsCreated);
                    ++blood_explosions;
                }
            }
        }
    }
    if (projectile.combat.skill == SkillKind::ExplosiveArrow &&
        projectile.combat.origin == EffectOrigin::Original)
        EmitVfx(DomainSignalKind::ExplosiveArrowMain, projectile.motion.position, {},
                projectile.combat.explosion_radius / 3.0f, 0.15f, 0, 0, ExplosionGeometry(projectile.combat.explosion_radius));
    else
        EmitVfx(DomainSignalKind::LargeExplosion, projectile.motion.position, {},
                projectile.combat.explosion_radius, 0.15f, 0, 0, ExplosionGeometry(projectile.combat.explosion_radius));
    if (projectile.combat.skill == SkillKind::ChargedShot &&
        projectile.combat.origin == EffectOrigin::Original &&
        projectile.combat.explosion_source_upgrade == 0)
    {
        auto &end_signal = combat_state.domain_signals.back();
        end_signal.upgrade_skill = static_cast<std::uint8_t>(projectile.combat.skill);
        end_signal.upgrade_index = 0;
        end_signal.upgrade_stage = UpgradeVisualStage::Resolve;
        end_signal.upgrade_cast_id = projectile.combat.cast_id;
        end_signal.upgrade_owner_id = projectile.id.value;
        end_signal.geometry.source_id = end_signal.upgrade_owner_id;
    }
}

void GameSimulation::SimulationWorld::CollisionHitPhase()
{
    const auto initial_projectile_count = actors.projectiles.size();
    const auto largest_enemy_radius = MaximumEnemyCollisionRadius(rules);
    for (std::size_t projectile_index = 0;
         projectile_index < initial_projectile_count; ++projectile_index)
    {
        auto projectile = actors.projectiles[projectile_index];
        if (projectile.combat.dead) continue;
        auto segment_start = projectile.motion.previous_position;
        auto segment_end = projectile.motion.position;
        auto remaining_seconds = kTickSeconds;
        auto elapsed_fraction = 0.0f;
        std::uint64_t redirect_target{};
        std::uint32_t redirects{};
        for (;;)
        {
            // Arena obstacles never stop attacks; projectiles fly over them.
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
                // Hit displacement is deferred over eight ticks; this segment's motion stays fixed.
                for (const auto hit : hits)
                {
                    auto enemy = actors.enemies[hit.enemy];
                    if (enemy.life.dead || AlreadyHit(projectile, enemy.id.value)) continue;
                    const auto actor_time = hit.time;
                    // A return clears hit_ids, but its departure contact is not a new hit.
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
                const auto contact_position = Add(
                    segment_start,
                    Multiply(Subtract(segment_end, segment_start), actor_time));
                if (const auto impact = ProjectileImpactKind(projectile);
                    impact != DomainSignalKind::Count)
                    EmitVfx(impact, contact_position,
                            {projectile.motion.velocity.x, projectile.motion.velocity.y}, 1.0f,
                            0.45f, 0, 0, ProjectileImpactGeometry(projectile));
                QueueDamage(0, projectile.combat.damage, SkillKind::Count,
                           EffectOrigin::Original, projectile.combat.cast_id, 0, false, 0.0f, 0,
                           kNoSource, kNoSource,
                           projectile.combat.source_enemy, 0, Normalize(projectile.motion.velocity));
                projectile.combat.dead = true;
            }
            if (projectile.combat.dead) break;
            if (redirected)
            {
                // Stop at the last verified contact if zero-time redirects exhaust the bound.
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
        if (projectile.combat.dead) continue;
        if (projectile.motion.remaining_range <= 0.0f)
        {
            if (projectile.combat.skill == SkillKind::PiercingShot &&
                projectile.combat.origin == EffectOrigin::Original &&
                HasUpgrade(projectile.combat.upgrade_mask, 2))
            {
                const auto direction = Normalize(projectile.motion.velocity);
                const auto &split = rules.upgrades.piercing_shot.range_end_split;
                for (std::uint32_t index = 0; index < split.projectile_count; ++index)
                {
                    const auto angle = split.angles_degrees[index];
                    auto child_direction = Rotate(direction, angle);
                    const auto target = NearestEnemy(projectile.motion.position, split.search_radius);
                    if (target)
                        child_direction = Normalize(Subtract(target->motion.position,
                                                             projectile.motion.position));
                    {
                        auto branch = FireProjectile(
                                projectile.combat.skill, projectile.motion.position, child_direction,
                                 split.damage_multiplier, EffectOrigin::Derived, projectile.combat.cast_id, 0,
                                true, 1);
                        if (target)
                        {
                            branch.combat.homing = true;
                            branch.combat.homing_target = target->id.value;
                        }
                        EmitUpgradeVisual(SkillKind::PiercingShot, 2,
                                          UpgradeVisualStage::Spawn, branch.motion.position,
                                          Normalize(branch.motion.velocity), projectile.combat.cast_id,
                                          branch.id.value);
                    }
                }
                projectile.combat.dead = true;
            }
            else if (projectile.combat.skill == SkillKind::MultiShot &&
                     HasUpgrade(projectile.combat.upgrade_mask, 8) &&
                     projectile.combat.hit_count == 0)
            {
                const auto &retarget = rules.upgrades.multishot.missed_arrow_retarget;
                if (auto target = NearestEnemy(projectile.motion.position, retarget.search_radius))
                {
                    {
                        auto arrow = FireProjectile(
                                projectile.combat.skill, projectile.motion.position,
                                Normalize(Subtract(target->motion.position,
                                                   projectile.motion.position)),
                                 retarget.damage_multiplier, EffectOrigin::Derived,
                                projectile.combat.cast_id, 0, true, 7);
                        arrow.combat.homing = true;
                        arrow.combat.homing_target = target->id.value;
                        EmitUpgradeVisual(SkillKind::MultiShot, 8,
                                          UpgradeVisualStage::Spawn, arrow.motion.position,
                                          Normalize(arrow.motion.velocity), projectile.combat.cast_id,
                                          arrow.id.value);
                    }
                }
                projectile.combat.dead = true;
            }
            else if (projectile.combat.skill == SkillKind::RicochetArrow &&
                     !projectile.combat.returning &&
                     HasUpgrade(projectile.combat.upgrade_mask, 1))
            {
                projectile.combat.returning = true;
                projectile.episodes.return_started_tick = tick;
                projectile.episodes.return_start_position = projectile.motion.position;
                projectile.combat.source_upgrade = 0;
                projectile.combat.hit_count = 0;
                projectile.combat.hit_ids.clear();
                projectile.combat.pierce_remaining = static_cast<std::uint8_t>(
                    rules.upgrades.ricochet_arrow.return_to_player_rehit.maximum_rehit_targets);
                projectile.motion.remaining_range = std::max(
                    0.1f, Length(Subtract(actors.player.position, projectile.motion.position)));
                projectile.motion.velocity = Multiply(
                    Normalize(Subtract(actors.player.position, projectile.motion.position)),
                    projectile.motion.speed);
                projectile.combat.damage = RoundFinalDamage(EffectiveAttack() *
                    rules.upgrades.ricochet_arrow.return_to_player_rehit.damage_multiplier, rules);
                projectile.combat.source_upgrade = 0;
            }
            else if (projectile.combat.skill == SkillKind::RicochetArrow &&
                     projectile.combat.returning)
            {
                projectile.combat.dead = true;
            }
            else if (projectile.combat.skill == SkillKind::BasicAttack &&
                HasUpgrade(projectile.combat.upgrade_mask, 7) && !projectile.combat.returning &&
                projectile.combat.hit_count == 0)
            {
                if (auto target = NearestEnemy(projectile.motion.position,
                                                rules.skills[static_cast<std::size_t>(SkillKind::BasicAttack)].range))
                {
                    projectile.combat.returning = true;
                    projectile.episodes.return_started_tick = tick;
                    projectile.episodes.return_start_position = projectile.motion.position;
                    projectile.combat.source_upgrade = 6;
                    projectile.combat.damage = RoundFinalDamage(EffectiveAttack() *
                        rules.upgrades.basic_attack.missed_arrow_reacquire.damage_multiplier, rules);
                    projectile.motion.remaining_range = rules.skills[static_cast<std::size_t>(SkillKind::BasicAttack)].range;
                    projectile.motion.velocity = Multiply(
                        Normalize(Subtract(target->motion.position, projectile.motion.position)),
                        projectile.motion.speed);
                    projectile.motion.radius *= 2.0f;
                    projectile.combat.homing = true;
                    projectile.combat.homing_target = target->id.value;
                }
                else
                {
                    projectile.combat.dead = true;
                }
            }
            else
            {
                ExplodeProjectile(projectile);
                projectile.combat.dead = true;
            }
        }
    }

    auto &pending_fire_areas = combat_state.pending_fire_areas;
    pending_fire_areas.clear();
    const auto initial_area_count = actors.areas.size();
    for (std::size_t area_index = 0; area_index < initial_area_count; ++area_index)
    {
        auto &area = actors.areas[area_index];
        if (area.dead || tick < area.active_tick || tick < area.next_tick) continue;
        if (area.kind == AreaKind::Trap && tick == area.active_tick)
            EmitVfx(DomainSignalKind::TrapArmed, area.position, {},
                    area.radius / 2.0f, 0.12f);
        if (area.kind == AreaKind::EnemyDamage)
        {
            if (area.ring_outer_radius <= 0.0f && area.source_enemy >= kBossTelemetryBase &&
                area.source_enemy != kNoSource)
            {
                DomainSignalGeometry geometry{};
                geometry.kind = DomainSignalGeometryKind::Circle;
                geometry.radius = area.radius;
                geometry.start_tick = geometry.end_tick = tick;
                geometry.source_id = area.id.value;
                EmitVfx(DomainSignalKind::BossAreaTicked, area.position, {},
                        1.0f, 0.12f, 0, 0, geometry);
            }
            if (area.ring_outer_radius > 0.0f)
            {
                const auto duration = std::max<Tick>(area.expires - area.active_tick, 1);
                const auto progress = std::clamp(
                    static_cast<float>(tick - area.active_tick) /
                        static_cast<float>(duration),
                    0.0f, 1.0f);
                const auto radius = std::lerp(area.ring_inner_radius,
                                              area.ring_outer_radius, progress);
                const auto delta = Subtract(actors.player.position, area.position);
                auto angle = std::atan2(delta.y, delta.x) * 180.0f / kPi;
                if (angle < 0.0f) angle += 360.0f;
                bool safe = false;
                if (area.safe_gap_count != 0)
                {
                    const auto spacing = 360.0f / area.safe_gap_count;
                    const auto offset = static_cast<float>(area.cast_id % 360);
                    const auto nearest_gap = std::fmod(
                        angle - offset + spacing * 0.5f + 360.0f, spacing) -
                        spacing * 0.5f;
                    safe = std::abs(nearest_gap) <= area.safe_gap_degrees * 0.5f;
                }
                if (!safe &&
                    std::abs(Length(delta) - radius) <= area.ring_half_width &&
                    IncrementAreaHit(area.id.value, 0) == 1)
                {
                    QueueDamage(0, area.damage, SkillKind::Count,
                               area.origin, area.cast_id, 0, false, 0.0f, 0,
                               kNoSource, kNoSource,
                               area.source_enemy, 0,
                               Normalize(delta), true, actors.player.position);
                }
            }
            else if (DistanceSquared(area.position, actors.player.position) <=
                     area.radius * area.radius)
            {
                QueueDamage(0, area.damage, SkillKind::Count,
                           area.origin, area.cast_id, 0, false, 0.0f, 0,
                           kNoSource, kNoSource,
                           area.source_enemy, 0,
                           Normalize(Subtract(actors.player.position, area.position)));
            }
        }
        else if (area.kind == AreaKind::Trap)
        {
            if (auto target = NearestEnemy(area.position, area.radius))
            {
                bool pull_displaced = false;
                if (HasUpgrade(area.upgrade_mask, 6))
                {
                    EmitVfx(DomainSignalKind::Pull, area.position, {},
                            area.effect_radius, 0.12f);
                    CollectEnemies(area.position,area.effect_radius,combat_state.area_query);
                    for (const auto row:combat_state.area_query.rows)
                    {
                        auto enemy=actors.enemies[row];
                        if (!enemy.life.dead && !enemy.life.boss &&
                            DistanceSquared(area.position, enemy.motion.position) <=
                                area.effect_radius * area.effect_radius)
                        {
                            const auto delta = Subtract(area.position, enemy.motion.position);
                            const auto before = enemy.motion.position;
                            const auto displacement = Multiply(
                             Normalize(delta), std::min(
                                 rules.upgrades.trap.pre_explosion_pull_and_slow.pull_radius,
                                 Length(delta)));
                            QueueEnemyDisplacement(enemy, displacement);
                            RecordUpgradeDisplacement(SkillKind::Trap, 5, before,
                                                      Add(before, displacement));
                            pull_displaced |= LengthSquared(displacement) > 0.000001f;
                        }
                    }
                }
                if (HasUpgrade(area.upgrade_mask, 7))
                {
                    BeginStatusEpisode(*target, 3, tick);
                    target->cold.marked_by_skill = SkillKind::Trap;
                    const auto &mark = rules.upgrades.trap.trigger_mark_other_active_damage;
                    target->cold.marked_damage_coefficient = mark.mark_explosion_damage_multiplier;
                    target->cold.mark_expires = tick + mark.mark_duration_ticks;
                    EmitVfx(DomainSignalKind::MarkApplied, target->motion.position,
                            {}, target->life.boss ? 1.4f : 0.75f, 0.025f);
                    BindStatusVisual(combat_state.domain_signals.back(), *target,
                                     SkillKind::Trap, 6, 3);
                    RecordUpgradeEffect(SkillKind::Trap, 6,
                                        UpgradeEffectMetric::ExplosionsCreated);
                    QueueDamage(target->id.value,
                        RoundFinalDamage(EffectiveAttack() * rules.upgrades.trap
                                            .trigger_mark_other_active_damage.immediate_damage_multiplier,
                                         rules),
                               SkillKind::Trap, EffectOrigin::Derived,
                               area.cast_id, 0, false, 0.0f, 0, 6);
                    RecordUpgradeEffect(SkillKind::Trap, 6,
                                        UpgradeEffectMetric::MarksApplied);
                }
                const auto damage_source = area.trigger_count > 0 &&
                                                   HasUpgrade(area.upgrade_mask, 3)
                                               ? std::uint8_t{2}
                                               : area.source_upgrade;
                QueueAreaDamage(area.position, area.effect_radius, area.damage, area.skill,
                           area.origin, area.cast_id,
                           HasUpgrade(area.upgrade_mask, 4) ? 3 : 0,
                           HasUpgrade(area.upgrade_mask, 5),
                           HasUpgrade(area.upgrade_mask, 6) ? rules.upgrades.trap.pre_explosion_pull_and_slow.slow_fraction : area.slow_reduction,
                           HasUpgrade(area.upgrade_mask, 6) ? rules.upgrades.trap.pre_explosion_pull_and_slow.slow_duration_ticks
                                                             : area.slow_duration,
                           damage_source, area.source_relic, area.id.value);
                DomainSignalGeometry trap_damage_geometry{};
                trap_damage_geometry.kind = DomainSignalGeometryKind::Circle;
                trap_damage_geometry.radius = area.radius;
                trap_damage_geometry.start_tick = trap_damage_geometry.end_tick = tick;
                trap_damage_geometry.source_id = area.id.value;
                EmitVfx(DomainSignalKind::TrapDamaged, area.position, {},
                        1.0f, 0.28f, static_cast<std::uint8_t>(area.skill), area.id.value,
                        trap_damage_geometry);
                auto &trap_damage_signal = combat_state.domain_signals.back();
                trap_damage_signal.upgrade_cast_id = area.cast_id;
                trap_damage_signal.upgrade_owner_id = area.id.value;
                if (HasUpgrade(area.upgrade_mask, 5))
                {
                    pending_fire_areas.push_back(
                        {target->motion.position, area.cast_id, area.skill, 4});
                }
                ++area.trigger_count;
                if (HasUpgrade(area.upgrade_mask, 3) && area.trigger_count == 1)
                {
                    area.next_tick = tick + rules.upgrades.trap.single_reactivation.reactivation_delay_ticks;
                    area.pending_start_tick = tick;
                    auto geometry = ExplosionGeometry(area.effect_radius);
                    geometry.start_tick = tick;
                    geometry.end_tick = area.next_tick;
                    geometry.source_id = area.id.value;
                    EmitUpgradeVisual(SkillKind::Trap, 3,
                                      UpgradeVisualStage::Resolve, area.position, {},
                                      area.cast_id, area.id.value, geometry);
                }
                else
                {
                    area.dead = true;
                }
                if (pull_displaced)
                {
                    auto geometry = ExplosionGeometry(area.effect_radius);
                    geometry.start_tick = geometry.end_tick = tick;
                    geometry.source_id = area.id.value;
                    EmitUpgradeVisual(SkillKind::Trap, 6,
                                      UpgradeVisualStage::Resolve, area.position, {},
                                      area.cast_id, area.id.value, geometry);
                }
                EmitVfx(DomainSignalKind::TrapTriggered, area.position, {},
                        area.effect_radius, 0.025f, 0, 0, ExplosionGeometry(area.effect_radius));
            }
            continue;
        }
        else if (area.kind == AreaKind::Slow)
        {
            const auto trail_from = Subtract(
                area.position, Multiply(area.direction, area.half_length));
            const auto trail_to = Add(
                area.position, Multiply(area.direction, area.half_length));
            const auto margin=area.radius+MaximumEnemyCollisionRadius(rules);
            CollectEnemies({std::min(trail_from.x,trail_to.x)-margin,std::min(trail_from.y,trail_to.y)-margin},
                {std::max(trail_from.x,trail_to.x)+margin,std::max(trail_from.y,trail_to.y)+margin},
                combat_state.area_query);
            for (const auto row:combat_state.area_query.rows)
            {
                auto enemy=actors.enemies[row];
                if (enemy.life.dead) continue;
                bool inside = DistanceSquared(area.position, enemy.motion.position) <=
                              area.radius * area.radius;
                if (area.half_length > 0.0f)
                {
                    const auto enemy_radius = EnemyCollisionRadius(rules, enemy.life);
                    inside = SegmentCircle(trail_from, trail_to, enemy.motion.position,
                                           area.radius + enemy_radius);
                }
                if (inside)
                {
                    BeginStatusEpisode(enemy, 2, tick);
                    enemy.status.slows.push_back(
                        {area.slow_reduction, tick + area.slow_duration,
                         area.skill, area.source_upgrade, area.source_relic});
                    EmitVfx(DomainSignalKind::SlowApplied, enemy.motion.position, {},
                            enemy.life.boss ? 1.4f : 0.75f, 0.025f);
                    BindStatusVisual(combat_state.domain_signals.back(), enemy,
                                     area.skill, area.source_upgrade, 2);
                    RecordUpgradeEffect(area.skill, area.source_upgrade,
                                        UpgradeEffectMetric::SlowApplications);
                    RecordUpgradeEffect(area.skill, area.source_upgrade,
                                        UpgradeEffectMetric::SlowTargetTicks,
                                        area.slow_duration);
                }
            }
        }
        else
        {
            if (area.skill == SkillKind::ArrowRain &&
                area.origin == EffectOrigin::Original)
            {
                DomainSignalGeometry geometry{};
                geometry.kind = DomainSignalGeometryKind::Circle;
                geometry.radius = area.radius;
                geometry.start_tick = area.active_tick;
                geometry.end_tick = area.expires;
                geometry.source_id = area.id.value;
                EmitVfx(area.trigger_count == 0
                            ? DomainSignalKind::ArrowRainImpact
                            : DomainSignalKind::ArrowRainPulse,
                        area.position, {}, area.radius / 4.0f, 0.12f, 0, 0,
                        geometry);
                if (HasUpgrade(area.upgrade_mask, 8) && area.trigger_count >= 6)
                    RecordUpgradeEffect(area.skill, 7,
                                        UpgradeEffectMetric::DurationTicksAdded,
                                        area.interval);
                auto &runtime = FindOrCreateCastRuntime(area.cast_id, area.skill);
                bool pull_cue_emitted = false;
                CollectEnemies(area.position,area.radius,combat_state.area_query);
                for (const auto row:combat_state.area_query.rows)
                {
                    auto enemy=actors.enemies[row];
                    if (enemy.life.dead || DistanceSquared(area.position, enemy.motion.position) >
                                          area.radius * area.radius)
                    {
                        continue;
                    }
                    if (area.trigger_count == 0 &&
                        HasUpgrade(area.upgrade_mask, 2) && !enemy.life.boss)
                    {
                        const auto delta = Subtract(area.position, enemy.motion.position);
                        const auto before = enemy.motion.position;
                        const auto displacement = Multiply(
                            Normalize(delta), std::min(
                                rules.upgrades.arrow_rain.first_damage_tick_pull.pull_radius,
                                Length(delta)));
                        QueueEnemyDisplacement(enemy, displacement);
                        RecordUpgradeDisplacement(SkillKind::ArrowRain, 1, before,
                                                  Add(before, displacement));
                        if (LengthSquared(displacement) > 0.000001f)
                        {
                            if (!pull_cue_emitted)
                            {
                                EmitVfx(DomainSignalKind::Pull, area.position, {},
                                        area.radius, 0.12f);
                                pull_cue_emitted = true;
                            }
                            DomainSignalGeometry pull_geometry{};
                            pull_geometry.kind = DomainSignalGeometryKind::Line;
                            pull_geometry.width = 0.12f;
                            pull_geometry.source_id = enemy.id.value;
                            const auto destination = Add(before, displacement);
                            pull_geometry.end_position =
                                {destination.x, 1.05f, destination.y};
                            EmitUpgradeVisual(SkillKind::ArrowRain, 2,
                                              UpgradeVisualStage::Resolve, before,
                                              Normalize(displacement), area.cast_id,
                                              enemy.id.value, pull_geometry);
                        }
                    }
                    const auto hit_count = IncrementAreaHit(area.id.value,
                                                            enemy.id.value);
                    if (HasUpgrade(area.upgrade_mask, 4) && !enemy.status.burn)
                        ApplyBurn(enemy, EffectiveAttack(), false, rules.statuses.burn.duration_ticks,
                                  area.skill, 3);
                    const auto damage_source = HasUpgrade(area.upgrade_mask, 8) &&
                                                       area.trigger_count >= 6
                                                   ? std::uint8_t{7}
                                                   : area.source_upgrade;
                    QueueDamage(enemy.id.value, area.damage, area.skill, area.origin,
                               area.cast_id,
                                HasUpgrade(area.upgrade_mask, 3) && hit_count % 2 == 0 ? 3 : 0,
                               false, area.slow_reduction, area.slow_duration,
                               damage_source, area.source_relic);
                    if (HasUpgrade(area.upgrade_mask, 4) && enemy.status.burn &&
                         runtime.spawn_count < rules.upgrades.arrow_rain
                                               .apply_burn_and_create_fire_areas.maximum_areas_per_cast)
                    {
                        pending_fire_areas.push_back(
                            {enemy.motion.position, area.cast_id, area.skill, 3});
                        ++runtime.spawn_count;
                    }
                }
                if (HasUpgrade(area.upgrade_mask, 5))
                {
                    const auto &tracking = rules.upgrades.arrow_rain.tracking_arrow_each_damage_tick;
                    if (auto target = NearestEnemy(area.position, tracking.search_radius))
                    {
                        {
                            auto arrow = FireProjectile(
                                    area.skill, area.position,
                                    Normalize(Subtract(target->motion.position, area.position)),
                                    tracking.damage_multiplier, EffectOrigin::Derived, area.cast_id, 0, true, 4);
                            arrow.combat.homing = true;
                            arrow.combat.homing_target = target->id.value;
                            EmitUpgradeVisual(SkillKind::ArrowRain, 5,
                                              UpgradeVisualStage::Spawn,
                                              arrow.motion.position,
                                              Normalize(arrow.motion.velocity), area.cast_id,
                                              arrow.id.value);
                        }
                    }
                }
            }
            else
            {
                if (area.half_length <= 0.0f)
                {
                    const auto fire_area = area.applies_burn ||
                        (area.skill == SkillKind::ExplosiveArrow &&
                         area.source_upgrade == 3) ||
                        (area.skill == SkillKind::Trap &&
                         area.source_upgrade == 4) ||
                        (area.skill == SkillKind::ArrowRain &&
                         area.source_upgrade == 3);
                    DomainSignalGeometry geometry{};
                    geometry.kind = DomainSignalGeometryKind::Circle;
                    geometry.radius = area.radius;
                    geometry.start_tick = area.active_tick;
                    geometry.end_tick = area.expires;
                    geometry.source_id = area.id.value;
                    EmitVfx(fire_area ? DomainSignalKind::FireAreaPulse
                                      : DomainSignalKind::DamageAreaPulse,
                            area.position, {}, area.radius / 1.5f, 0.12f, 0, 0,
                            geometry);
                    if (fire_area && area.skill == SkillKind::ExplosiveArrow &&
                        area.source_upgrade == 3 && area.origin == EffectOrigin::Derived)
                    {
                        auto &signal = combat_state.domain_signals.back();
                        signal.upgrade_skill = static_cast<std::uint8_t>(area.skill);
                        signal.upgrade_index = 3;
                        signal.upgrade_stage = UpgradeVisualStage::Resolve;
                        signal.upgrade_cast_id = area.cast_id;
                        signal.upgrade_owner_id = area.id.value;
                    }
                }
                if (area.half_length > 0.0f)
                {
                    const auto from = Subtract(
                        area.position, Multiply(area.direction, area.half_length));
                    const auto to = Add(
                        area.position, Multiply(area.direction, area.half_length));
                    const auto margin=area.radius+MaximumEnemyCollisionRadius(rules);
                    CollectEnemies({std::min(from.x,to.x)-margin,std::min(from.y,to.y)-margin},
                        {std::max(from.x,to.x)+margin,std::max(from.y,to.y)+margin},combat_state.area_query);
                    for (const auto row:combat_state.area_query.rows)
                    {
                        const auto enemy=actors.enemies[row];
                        if (enemy.life.dead) continue;
                        const auto enemy_radius = EnemyCollisionRadius(rules, enemy.life);
                        if (SegmentCircle(from, to, enemy.motion.position,
                                          area.radius + enemy_radius))
                        {
                            QueueDamage(enemy.id.value, area.damage, area.skill,
                                       area.origin, area.cast_id, 0,
                                       area.applies_burn, area.slow_reduction,
                                       area.slow_duration, area.source_upgrade,
                                       area.source_relic);
                        }
                    }
                }
                else
                {
                    QueueAreaDamage(area.position, area.radius, area.damage, area.skill,
                               area.origin, area.cast_id, 0, area.applies_burn,
                               area.slow_reduction, area.slow_duration,
                               area.source_upgrade, area.source_relic);
                }
            }
        }
        ++area.trigger_count;
        area.next_tick += area.interval;
        if (area.next_tick >= area.expires)
        {
            area.dead = true;
            if (area.skill == SkillKind::ArrowRain &&
                area.origin == EffectOrigin::Original &&
                HasUpgrade(area.upgrade_mask, 8))
            {
                const auto &slow = rules.upgrades.arrow_rain.extend_area_and_leave_slow;
                SpawnArea(AreaKind::Slow, area.skill, area.position, area.radius,
                          0.0f, static_cast<float>(slow.post_area_duration_ticks) / 60.0f,
                          0.0f, EffectOrigin::Derived,
                          area.cast_id, 0, slow.post_area_slow_fraction,
                          static_cast<float>(slow.post_area_slow_duration_ticks) / 60.0f,
                          0.0f, false, 7);
            }
        }
    }
    for (const auto &pending : pending_fire_areas)
    {
        float radius{}, damage_multiplier{};
        Tick duration{}, interval{};
        switch (pending.source_upgrade)
        {
        case 3:
        {
            const auto &recipe = rules.upgrades.arrow_rain.apply_burn_and_create_fire_areas;
            radius = recipe.radius;
            duration = recipe.duration_ticks;
            interval = recipe.tick_interval_ticks;
            damage_multiplier = recipe.damage_multiplier_per_tick;
            break;
        }
        case 4:
        {
            const auto &recipe = rules.upgrades.trap.trigger_burn_and_fire_area;
            radius = recipe.area_radius;
            duration = recipe.area_duration_ticks;
            interval = recipe.tick_interval_ticks;
            damage_multiplier = recipe.damage_multiplier_per_tick;
            break;
        }
        default:
            assert(false && "unknown fire-area upgrade source");
            continue;
        }
        auto &area = SpawnArea(AreaKind::Damage, pending.skill, pending.position,
                  radius, damage_multiplier,
                  static_cast<float>(duration) / 60.0f, 0.0f,
                  EffectOrigin::Derived, pending.cast_id, 0,
                  0.0f, 0.0f, 0.0f, false,
                  pending.source_upgrade, kNoSource);
        area.interval = interval;
    }
}

} // namespace hs
