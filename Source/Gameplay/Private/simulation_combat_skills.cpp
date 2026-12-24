#include "simulation_combat_helpers.hpp"

#include <algorithm>
#include <limits>
#include <span>

namespace hs
{

using namespace gameplay_detail;

namespace
{
struct ExtraTargetRule
{
    UpgradeRef upgrade;
    std::uint32_t base_targets;
    bool shows_visual;
};

constexpr std::array<ExtraTargetRule, 4> kExtraTargetRules{{
    {BasicAttackUpgrade::AdditionalPierce, 1, true},
    {MultiShotUpgrade::AdditionalPiercePerArrow, 2, true},
    {ChargedShotUpgrade::AdditionalPierce, 4, true},
    {RicochetArrowUpgrade::ApplyBleedAndExtendRicochets, 6, false},
}};

const ExtraTargetRule *FindExtraTargetRule(const ProjectileCombat &combat) noexcept
{
    if (combat.source.upgrade != kNoSource) return nullptr;
    const auto rule = std::ranges::find(kExtraTargetRules, combat.source.skill,
                                        [](const ExtraTargetRule &value) { return value.upgrade.skill; });
    return rule != kExtraTargetRules.end() && HasUpgrade(combat.upgrade_mask, rule->upgrade) &&
                   combat.hit_count > rule->base_targets
               ? &*rule : nullptr;
}

std::uint8_t BleedStacks(std::uint32_t stacks) noexcept
{
    return static_cast<std::uint8_t>(std::min<std::uint32_t>(stacks, 255));
}

}

bool GameSimulation::SimulationWorld::OnProjectileHit(ProjectileRow projectile, EnemyRow enemy,
                                                      Float2 contact_position)
{
    const auto &source = projectile.combat.source;
    RecordHit(projectile, enemy.id.value);
    if (OwnsRelic(RelicKind::ProjectileCadenceReward)) HandleProjectileCadenceReward(source);
    const auto direct = source.IsOriginal();
    const auto cast_hit = direct ? IncrementCastHit(source.cast_id, enemy.id.value) : std::uint8_t{};
    auto &runtime = FindOrCreateCastRuntime(source.cast_id, source.skill);
    if (direct && !enemy.life.boss) ++runtime.normal_hits;
    QueueProjectileHitDamage(projectile, enemy, cast_hit, contact_position);
    ApplyProjectileHitUpgrades(projectile, enemy, runtime);
    EmitProjectileImpact(projectile, enemy, contact_position);
    if (source.skill == SkillKind::RicochetArrow && !projectile.combat.returning)
    {
        if (projectile.combat.bounce_remaining > 0 && RedirectRicochet(projectile, enemy, runtime))
            return true;
        if (HasUpgrade(projectile.combat.upgrade_mask, RicochetArrowUpgrade::ReturnToPlayerRehit))
        {
            BeginRicochetReturn(projectile);
            return true;
        }
    }
    auto &pierce = projectile.combat.pierce_remaining;
    if (pierce == kUnlimitedPierce)
        projectile.combat.dead = enemy.life.boss.has_value();
    else if (pierce > 0)
        --pierce;
    else
        projectile.combat.dead = true;
    return false;
}

void GameSimulation::SimulationWorld::QueueProjectileHitDamage(ProjectileRow projectile, EnemyRow enemy,
                                                               std::uint8_t cast_hit,
                                                               Float2 contact_position)
{
    auto &combat = projectile.combat;
    const auto &definition = Skill(combat.source.skill);
    DamageSpec hit{.amount = combat.damage,
                   .source = combat.source,
                   .status = {.bleed_stacks = combat.bleed_stacks, .burn = combat.burn}};
    if (const auto *extra = FindExtraTargetRule(combat))
    {
        hit.source = combat.source.WithUpgrade(extra->upgrade);
        if (extra->shows_visual)
            EmitUpgradeVisual(extra->upgrade, UpgradeVisualStage::Resolve, contact_position,
                              Normalize(projectile.motion.velocity), combat.source.cast_id,
                              projectile.id.value);
        RecordUpgradeEffect(extra->upgrade, UpgradeEffectMetric::ExtraTargetsHit);
    }
    if (definition.maximum_hits_per_target != 0 && cast_hit > definition.maximum_hits_per_target) return;
    if (combat.carried_burn_attack > 0.0f)
    {
        ApplyBurn(enemy, combat.carried_burn_attack,
                  combat.carried_burn_expires > tick ? combat.carried_burn_expires - tick : 1,
                  combat.source.WithUpgrade(RicochetArrowUpgrade::ApplyAndCopyBurnToNextTarget));
        combat.carried_burn_attack = 0.0f;
    }
    switch (combat.source.skill)
    {
    case SkillKind::PiercingShot:
        hit.amount = RoundFinalDamage(
            combat.damage * std::max(definition.minimum_damage_fraction,
                                     1.0f - definition.pierce_damage_decay_fraction *
                                                (combat.hit_count - 1)),
            rules);
        if (HasUpgrade(combat.upgrade_mask, PiercingShotUpgrade::ApplyBleed))
            hit.status.bleed_stacks = std::max(
                hit.status.bleed_stacks, BleedStacks(rules.upgrades.piercing_shot.apply_bleed.bleed_stacks));
        break;
    case SkillKind::MultiShot:
        if (cast_hit == 1 && HasUpgrade(combat.upgrade_mask, MultiShotUpgrade::FirstCastHitBleed))
            hit.status.bleed_stacks = std::max(
                hit.status.bleed_stacks,
                BleedStacks(rules.upgrades.multishot.first_cast_hit_bleed.bleed_stacks));
        break;
    case SkillKind::ChargedShot:
    {
        const auto &upgrades = rules.upgrades.charged_shot;
        const auto &rupture = upgrades.charge_bleed_full_charge_rupture;
        if (combat.full_charge &&
            HasUpgrade(combat.upgrade_mask, ChargedShotUpgrade::ChargeBleedFullChargeRupture) &&
            enemy.status.bleed_count >= rupture.existing_bleed_stacks_for_rupture)
            QueueDamage(enemy.id.value,
                        {.amount = EffectDamage(combat.source, rupture.rupture_damage_multiplier),
                         .source = combat.source.Child(ChargedShotUpgrade::ChargeBleedFullChargeRupture)});
        const auto amplify = [&](UpgradeRef upgrade, float coefficient) {
            if (HasUpgrade(combat.upgrade_mask, upgrade) && coefficient > 0.0f)
                hit.amplification.Add(upgrade, EffectDamage(combat.source, coefficient));
        };
        amplify(ChargedShotUpgrade::ExtendedFullChargeExplosion,
                (upgrades.extended_full_charge_explosion.maximum_damage_multiplier -
                 definition.maximum_damage_multiplier) * combat.charge_ratio);
        amplify(ChargedShotUpgrade::IncreaseMinimumChargeDamage,
                (upgrades.increase_minimum_charge_damage.minimum_damage_multiplier -
                 definition.minimum_damage_multiplier) * (1.0f - combat.charge_ratio));
        break;
    }
    default:
        break;
    }
    const auto damages_by_explosion = combat.source.skill == SkillKind::ExplosiveArrow &&
                                      combat.explosion_radius > 0.0f;
    if (!damages_by_explosion) QueueDamage(enemy.id.value, hit);
}

void GameSimulation::SimulationWorld::ApplyProjectileHitUpgrades(ProjectileRow projectile, EnemyRow enemy,
                                                                 CastRuntime &runtime)
{
    switch (projectile.combat.source.skill)
    {
    case SkillKind::BasicAttack: OnBasicAttackHit(projectile, enemy); break;
    case SkillKind::PiercingShot: OnPiercingShotHit(projectile, enemy, runtime); break;
    case SkillKind::MultiShot: OnMultiShotHit(projectile, enemy, runtime); break;
    case SkillKind::ChargedShot: OnChargedShotHit(projectile, enemy, runtime); break;
    case SkillKind::ExplosiveArrow: OnExplosiveArrowHit(projectile, enemy); break;
    case SkillKind::RetreatShot: OnRetreatShotHit(projectile, enemy, runtime); break;
    default: break;
    }
}

void GameSimulation::SimulationWorld::OnBasicAttackHit(ProjectileRow projectile, EnemyRow enemy)
{
    const auto &combat = projectile.combat;
    const auto &upgrades = rules.upgrades.basic_attack;
    const auto cast_id = combat.source.cast_id;
    if (combat.hit_count != 1) return;
    if (HasUpgrade(combat.upgrade_mask, BasicAttackUpgrade::FirstHitSlowAndCooldown))
    {
        constexpr UpgradeRef upgrade = BasicAttackUpgrade::FirstHitSlowAndCooldown;
        const auto &slow = upgrades.first_hit_slow_and_cooldown;
        ApplySlow(enemy, slow.slow_fraction, slow.slow_duration_ticks,
                  combat.source.Child(upgrade));
        auto &longest = *std::ranges::max_element(actors.player.cooldowns);
        const auto saved = std::min(longest, slow.cooldown_reduction_ticks);
        longest -= saved;
        RecordUpgradeEffect(upgrade, UpgradeEffectMetric::CooldownTicksSaved, saved);
        if (saved > 0)
            EmitUpgradeVisual(upgrade, UpgradeVisualStage::Spawn, actors.player.position,
                              actors.player.aim, cast_id, kPlayerRenderId);
    }
    if (CanResplit(combat.source) && HasUpgrade(combat.upgrade_mask, BasicAttackUpgrade::FirstHitSplit))
    {
        const auto &split = upgrades.first_hit_split;
        const auto direction = Normalize(projectile.motion.velocity);
        const auto source = combat.source.Child(BasicAttackUpgrade::FirstHitSplit);
        if (ProjectileBudgetSpent())
        {
            StrikeInsteadOfSplit(enemy, source, split.damage_multiplier, split.projectile_count);
            return;
        }
        for (std::uint32_t index = 0; index < split.projectile_count; ++index)
        {
            auto child = FireProjectile(
                {.source = source,
                 .upgrade_mask = InheritedUpgrades(source, combat.upgrade_mask),
                 .position = projectile.motion.position,
                 .direction = Rotate(direction, split.angles_degrees[index]),
                 .damage = EffectDamage(source, split.damage_multiplier)});
            child.combat.hit_ids = combat.hit_ids;
            if (index == 0) EmitUpgradeSpawnVisual(BasicAttackUpgrade::FirstHitSplit, child);
        }
    }
}

void GameSimulation::SimulationWorld::OnPiercingShotHit(ProjectileRow projectile, EnemyRow enemy,
                                                        CastRuntime &runtime)
{
    const auto &combat = projectile.combat;
    const auto &upgrades = rules.upgrades.piercing_shot;
    const auto cast_id = combat.source.cast_id;
    const auto direction = Normalize(projectile.motion.velocity);
    if (!enemy.life.boss && HasUpgrade(combat.upgrade_mask, PiercingShotUpgrade::AlignHitNormalEnemy))
    {
        const auto before = enemy.motion.position;
        const auto displacement = Multiply(direction, upgrades.align_hit_normal_enemy.move_distance);
        QueueEnemyDisplacement(enemy, displacement);
        EmitVfx(DomainSignalKind::Push, before, direction, 1.0f, 0.75f);
        EmitUpgradeVisual(PiercingShotUpgrade::AlignHitNormalEnemy, UpgradeVisualStage::Resolve,
                          before, direction, cast_id, projectile.id.value);
        RecordUpgradeDisplacement(PiercingShotUpgrade::AlignHitNormalEnemy, before,
                                  Add(before, displacement));
    }
    if (HasUpgrade(combat.upgrade_mask, PiercingShotUpgrade::ApplyAndTransferBurn))
    {
        const auto source = combat.source.WithUpgrade(PiercingShotUpgrade::ApplyAndTransferBurn);
        if (runtime.transfer_count == 0)
        {
            ApplyBurnIfAbsent(enemy, source);
            runtime.has_stored_burn = true;
            runtime.stored_burn_attack = enemy.status.burn->attack_snapshot;
            runtime.stored_burn_remaining = enemy.status.burn->expires > tick
                ? enemy.status.burn->expires - tick : 1;
            runtime.transfer_count = 1;
        }
        else if (runtime.has_stored_burn &&
                 runtime.transfer_count < 1 + upgrades.apply_and_transfer_burn.maximum_transfer_targets)
        {
            const auto &hits = combat.hit_ids;
            const auto previous = hits.size() >= 2 ? FindEnemy(hits[hits.size() - 2]) : std::nullopt;
            EmitVfxLine(DomainSignalKind::BurnTransferred,
                        previous ? previous->motion.position : projectile.motion.previous_position,
                        enemy.motion.position);
            BindUpgradeLink(combat_state.domain_signals.back(), source.Upgrade(), cast_id);
            ApplyBurn(enemy, runtime.stored_burn_attack, runtime.stored_burn_remaining, source);
            ++runtime.transfer_count;
        }
    }
    const auto &split = upgrades.per_three_pierces_perpendicular;
    if (CanResplit(combat.source) &&
        HasUpgrade(combat.upgrade_mask, PiercingShotUpgrade::PerThreePiercesPerpendicular) &&
        combat.hit_count % split.normal_enemy_pierce_interval == 0)
    {
        const auto source = combat.source.Child(PiercingShotUpgrade::PerThreePiercesPerpendicular);
        if (ProjectileBudgetSpent())
        {
            StrikeInsteadOfSplit(enemy, source, split.damage_multiplier, split.projectile_count);
            return;
        }
        for (std::uint32_t index = 0; index < split.projectile_count; ++index)
        {
            const auto angle = index == 0 ? -split.angle_from_direction : split.angle_from_direction;
            auto child = FireProjectile(
                {.source = source,
                 .upgrade_mask = InheritedUpgrades(source, combat.upgrade_mask),
                 .position = projectile.motion.position,
                 .direction = Rotate(direction, angle),
                 .damage = EffectDamage(source, split.damage_multiplier)});
            child.combat.hit_ids = combat.hit_ids;
            EmitUpgradeSpawnVisual(PiercingShotUpgrade::PerThreePiercesPerpendicular, child);
        }
    }
}

void GameSimulation::SimulationWorld::OnMultiShotHit(ProjectileRow projectile, EnemyRow enemy,
                                                     CastRuntime &runtime)
{
    const auto &combat = projectile.combat;
    if (!CanResplit(combat.source)) return;
    const auto &upgrades = rules.upgrades.multishot;
    const auto cast_id = combat.source.cast_id;
    const auto &transfer = upgrades.apply_burn_and_transfer_arrow;
    if (HasUpgrade(combat.upgrade_mask, MultiShotUpgrade::ApplyBurnAndTransferArrow) &&
        runtime.transfer_count < transfer.maximum_transfers_per_cast)
    {
        const auto source = combat.source.Child(MultiShotUpgrade::ApplyBurnAndTransferArrow);
        ApplyBurnIfAbsent(enemy, source);
        std::optional<EnemyRow> target{};
        auto best = std::numeric_limits<float>::max();
        for (auto candidate : actors.enemies)
        {
            if (candidate.life.dead || candidate.id.value == enemy.id.value || candidate.status.burn)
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
            if (auto arrow = FireTrackingArrow(source, enemy.motion.position, *target, transfer.damage_multiplier,
                                               InheritedUpgrades(source, combat.upgrade_mask)))
            {
                arrow->combat.burn = true;
                EmitUpgradeSpawnVisual(source.Upgrade(), *arrow);
            }
            else
            {
                ApplyBurnIfAbsent(*target, source);
            }
            ++runtime.transfer_count;
            EmitVfxLine(DomainSignalKind::BurnTransferred, enemy.motion.position, target->motion.position);
            BindUpgradeLink(combat_state.domain_signals.back(), source.Upgrade(), cast_id);
        }
    }
    if (combat.hit_count == 1 &&
        HasUpgrade(combat.upgrade_mask, MultiShotUpgrade::OriginalArrowFirstHitSplit))
    {
        const auto &split = upgrades.original_arrow_first_hit_split;
        const auto direction = Normalize(projectile.motion.velocity);
        const auto source = combat.source.Child(MultiShotUpgrade::OriginalArrowFirstHitSplit);
        if (ProjectileBudgetSpent())
        {
            StrikeInsteadOfSplit(enemy, source, split.damage_multiplier, split.projectile_count_per_original);
            return;
        }
        for (std::uint32_t index = 0; index < split.projectile_count_per_original; ++index)
            EmitUpgradeSpawnVisual(
                MultiShotUpgrade::OriginalArrowFirstHitSplit,
                FireProjectile(
                    {.source = source,
                     .upgrade_mask = InheritedUpgrades(source, combat.upgrade_mask),
                     .position = projectile.motion.position,
                     .direction = Rotate(direction, split.angles_degrees[index]),
                     .damage = EffectDamage(combat.source, split.damage_multiplier)}));
    }
}

void GameSimulation::SimulationWorld::OnChargedShotHit(ProjectileRow projectile, EnemyRow enemy,
                                                       CastRuntime &runtime)
{
    const auto &combat = projectile.combat;
    const auto &upgrades = rules.upgrades.charged_shot;
    const auto cast_id = combat.source.cast_id;
    const auto &split = upgrades.boss_or_fifth_pierce_split;
    if (HasUpgrade(combat.upgrade_mask, ChargedShotUpgrade::BossOrFifthPierceSplit) &&
        !runtime.hit_effect_triggered &&
        (enemy.life.boss || runtime.normal_hits >= split.normal_enemy_pierce_count))
    {
        runtime.hit_effect_triggered = true;
        const auto direction = Normalize(projectile.motion.velocity);
        const auto source = combat.source.Child(ChargedShotUpgrade::BossOrFifthPierceSplit);
        const auto budget_spent = ProjectileBudgetSpent();
        if (budget_spent)
            StrikeInsteadOfSplit(enemy, source, split.damage_multiplier, split.projectile_count);
        for (std::uint32_t index = 0; !budget_spent && index < split.projectile_count; ++index)
            EmitUpgradeSpawnVisual(
                ChargedShotUpgrade::BossOrFifthPierceSplit,
                FireProjectile(
                    {.source = source,
                     .position = projectile.motion.position,
                     .direction = Rotate(direction, split.angles_degrees[index]),
                     .damage = EffectDamage(combat.source, split.damage_multiplier)}));
    }
    if (HasUpgrade(combat.upgrade_mask, ChargedShotUpgrade::FirstHitBurnExplosion) &&
        runtime.transfer_count == 0)
    {
        const auto source = combat.source.Child(ChargedShotUpgrade::FirstHitBurnExplosion);
        const auto &explosion = upgrades.first_hit_burn_explosion;
        ApplyBurnIfAbsent(enemy, source);
        runtime.transfer_count = 1;
        TriggerUpgradeExplosion(source, enemy.motion.position, explosion.radius, explosion.damage_multiplier,
                                DomainSignalKind::LargeExplosion, projectile.id.value);
    }
}

void GameSimulation::SimulationWorld::StrikeInsteadOfSplit(ConstEnemyRow enemy, const EffectSource &source,
                                                          float damage_coefficient, std::uint32_t arrows)
{
    QueueDamage(enemy.id.value,
                {.amount = EffectDamage(source, damage_coefficient * static_cast<float>(arrows)),
                 .source = source});
}

void GameSimulation::SimulationWorld::TriggerUpgradeExplosion(const EffectSource &source, Float2 position,
                                                              float radius, float damage_coefficient,
                                                              DomainSignalKind visual, std::uint64_t owner_id)
{
    RecordUpgradeEffect(source.Upgrade(), UpgradeEffectMetric::ExplosionsCreated);
    QueueAreaDamage(position, radius, {.amount = EffectDamage(source, damage_coefficient), .source = source});
    auto geometry = ExplosionGeometry(radius);
    geometry.source_id = owner_id;
    EmitVfx(visual, position, {}, radius, 0.15f, 0, 0, geometry);
    BindUpgradeVisual(combat_state.domain_signals.back(), source.Upgrade(), UpgradeVisualStage::Resolve,
                      source.cast_id, owner_id);
}

void GameSimulation::SimulationWorld::OnExplosiveArrowHit(ProjectileRow projectile, EnemyRow enemy)
{
    constexpr UpgradeRef upgrade = ExplosiveArrowUpgrade::DirectHitMarkOtherActiveExplosion;
    const auto &source = projectile.combat.source;
    if (!source.IsOriginal() || !HasUpgrade(projectile.combat.upgrade_mask, upgrade)) return;
    const auto &mark = rules.upgrades.explosive_arrow.direct_hit_mark_other_active_explosion;
    ApplyMark(enemy, upgrade, mark.mark_explosion_damage_multiplier, mark.mark_duration_ticks);
    RecordUpgradeEffect(upgrade, UpgradeEffectMetric::ExplosionsCreated);
    QueueAreaDamage(enemy.motion.position, Skill(SkillKind::ExplosiveArrow).area_radius,
                    {.amount = EffectDamage(source, mark.immediate_explosion_damage_multiplier),
                     .source = source.Child(upgrade)});
    EmitUpgradeVisual(upgrade, UpgradeVisualStage::Resolve, enemy.motion.position, {},
                      source.cast_id, projectile.id.value);
}

void GameSimulation::SimulationWorld::OnRetreatShotHit(ProjectileRow projectile, EnemyRow enemy,
                                                       CastRuntime &runtime)
{
    const auto &combat = projectile.combat;
    const auto &upgrades = rules.upgrades.retreat_shot;
    const auto cast_id = combat.source.cast_id;
    const auto &tracking = upgrades.apply_bleed_and_tracking_arrow;
    if (HasUpgrade(combat.upgrade_mask, RetreatShotUpgrade::ApplyBleedAndTrackingArrow) &&
        runtime.spawn_count < tracking.maximum_triggers_per_cast)
    {
        const auto source = combat.source.Child(RetreatShotUpgrade::ApplyBleedAndTrackingArrow);
        if (enemy.status.bleed_count == 0)
            ApplyBleed(enemy, StatusAttack(source), BleedStacks(tracking.bleed_stacks), source);
        if (const auto target = NearestEnemy(enemy.motion.position, tracking.search_radius,
                                             std::span(combat.hit_ids)))
        {
            ++runtime.spawn_count;
            if (const auto arrow = FireTrackingArrow(source, enemy.motion.position, *target,
                                                     tracking.damage_multiplier,
                                                     InheritedUpgrades(source, combat.upgrade_mask)))
                EmitUpgradeSpawnVisual(source.Upgrade(), *arrow);
        }
    }
    const auto &heal = upgrades.boss_or_three_normal_hits_heal;
    if (HasUpgrade(combat.upgrade_mask, RetreatShotUpgrade::BossOrThreeNormalHitsHeal) &&
        !runtime.hit_effect_triggered &&
        (enemy.life.boss || runtime.normal_hits >= heal.minimum_normal_enemy_hits))
    {
        constexpr UpgradeRef upgrade = RetreatShotUpgrade::BossOrThreeNormalHitsHeal;
        runtime.hit_effect_triggered = true;
        RecordUpgradeEffect(upgrade, UpgradeEffectMetric::Activations);
        RecordUpgradeEffect(upgrade, UpgradeEffectMetric::Healing,
                            Heal(RoundDamage(actors.player.max_health * heal.maximum_hp_heal_fraction)));
        EmitUpgradeVisual(upgrade, UpgradeVisualStage::Resolve, actors.player.position, {},
                          cast_id, projectile.id.value);
    }
}

void GameSimulation::SimulationWorld::EmitProjectileImpact(ConstProjectileRow projectile,
                                                           ConstEnemyRow enemy, Float2 contact_position)
{
    const auto &combat = projectile.combat;
    if (const auto impact = ProjectileImpactKind(projectile); impact != DomainSignalKind::Count)
        EmitVfx(impact, contact_position, projectile.motion.velocity, 1.0f, 1.05f, 0, 0,
                ProjectileImpactGeometry(projectile));
    auto kind = DomainSignalKind::ProjectileHit;
    auto context = static_cast<std::uint8_t>(combat.source.skill);
    if (combat.source.skill == SkillKind::ChargedShot && combat.full_charge)
        kind = DomainSignalKind::HeavyHit;
    else if (combat.source.skill == SkillKind::RicochetArrow)
        kind = DomainSignalKind::RicochetArrowHit;
    else if (combat.source.skill == SkillKind::BasicAttack)
        kind = DomainSignalKind::BasicAttackImpact;
    if (kind != DomainSignalKind::ProjectileHit) context = 0;
    EmitVfx(kind, enemy.motion.position, Normalize(projectile.motion.velocity), 1.0f,
            StatusVisualHeight(enemy), context);
}

bool GameSimulation::SimulationWorld::RedirectRicochet(ProjectileRow projectile, EnemyRow enemy,
                                                       CastRuntime &runtime)
{
    auto &combat = projectile.combat;
    const auto &upgrades = rules.upgrades.ricochet_arrow;
    const auto source = combat.source;
    auto &link_signals = combat_state.domain_signals;
    if (HasUpgrade(combat.upgrade_mask, RicochetArrowUpgrade::ApplyBleedAndExtendRicochets))
    {
        constexpr UpgradeRef upgrade = RicochetArrowUpgrade::ApplyBleedAndExtendRicochets;
        const auto &extend = upgrades.apply_bleed_and_extend_ricochets;
        if (enemy.status.bleed_count == 0)
            ApplyBleed(enemy, StatusAttack(source), 1, source.WithUpgrade(upgrade));
        if (runtime.transfer_count < extend.maximum_additional_ricochets)
        {
            const auto previous_bounces = combat.bounce_remaining;
            combat.bounce_remaining = static_cast<std::uint8_t>(
                previous_bounces + extend.additional_ricochets_per_bleeding_hit);
            if (combat.bounce_remaining > previous_bounces)
                projectile.episodes.bleed_extend_ticks.push_back(tick);
            runtime.transfer_count = static_cast<std::uint8_t>(
                runtime.transfer_count + extend.additional_ricochets_per_bleeding_hit);
            RecordUpgradeEffect(upgrade, UpgradeEffectMetric::ExtraBounces);
        }
    }
    --combat.bounce_remaining;
    const auto next = FindRicochetTarget(projectile);
    if (!next)
    {
        if (source.IsOriginal()) runtime.terminal_target = enemy.id.value;
        return false;
    }
    EmitVfxLine(DomainSignalKind::RicochetLinked, enemy.motion.position, next->motion.position);
    const auto branches = CanResplit(source) && combat.hit_count == 1 &&
                          HasUpgrade(combat.upgrade_mask, RicochetArrowUpgrade::FirstRicochetBranchChain);
    if (branches)
        BindUpgradeLink(link_signals.back(), RicochetArrowUpgrade::FirstRicochetBranchChain, source.cast_id);
    else if (source.Is(RicochetArrowUpgrade::OriginalRicochetKillNewChain))
        BindUpgradeLink(link_signals.back(), source.Upgrade(), source.cast_id);
    if (source.IsOriginal() &&
        HasUpgrade(combat.upgrade_mask, RicochetArrowUpgrade::RicochetCooldownReduction))
        ReduceCooldownOnRicochet(source.cast_id, runtime);
    if (HasUpgrade(combat.upgrade_mask, RicochetArrowUpgrade::ApplyAndCopyBurnToNextTarget) &&
        upgrades.apply_and_copy_burn_to_next_target.enabled)
    {
        constexpr UpgradeRef upgrade = RicochetArrowUpgrade::ApplyAndCopyBurnToNextTarget;
        ApplyBurnIfAbsent(enemy, source.WithUpgrade(upgrade));
        EmitVfxLine(DomainSignalKind::BurnTransferred, enemy.motion.position, next->motion.position);
        BindUpgradeLink(link_signals.back(), upgrade, source.cast_id);
        combat.carried_burn_attack = enemy.status.burn->attack_snapshot;
        combat.carried_burn_expires = enemy.status.burn->expires;
    }
    if (branches)
    {
        const auto &chain = upgrades.first_ricochet_branch_chain;
        const auto branch_source = source.Child(RicochetArrowUpgrade::FirstRicochetBranchChain);
        if (auto branch = FireTrackingArrow(branch_source, projectile.motion.position, *next,
                                            chain.damage_multiplier,
                                            InheritedUpgrades(branch_source, combat.upgrade_mask)))
        {
            branch->combat.bounce_remaining = static_cast<std::uint8_t>(chain.maximum_targets - 1);
            EmitUpgradeSpawnVisual(RicochetArrowUpgrade::FirstRicochetBranchChain, *branch);
        }
    }
    combat.homing = true;
    combat.homing_target = next->id.value;
    projectile.motion.velocity = Multiply(
        Normalize(Subtract(next->motion.position, projectile.motion.position)), projectile.motion.speed);
    projectile.motion.remaining_range = Skill(SkillKind::RicochetArrow).ricochet_search_radius;
    return true;
}

std::optional<EnemyRow> GameSimulation::SimulationWorld::FindRicochetTarget(ConstProjectileRow projectile)
{
    const auto search_radius = Skill(SkillKind::RicochetArrow).ricochet_search_radius;
    std::optional<EnemyRow> next{};
    auto best_bleed = false;
    auto best_distance = search_radius * search_radius;
    CollectEnemies(projectile.motion.position, search_radius, combat_state.nearest_query);
    for (const auto row : combat_state.nearest_query.rows)
    {
        auto candidate = actors.enemies[row];
        if (candidate.life.dead || AlreadyHit(projectile, candidate.id.value)) continue;
        const auto distance = DistanceSquared(projectile.motion.position, candidate.motion.position);
        if (distance > search_radius * search_radius) continue;
        const auto bleeding = candidate.status.bleed_count > 0;
        if (!next || (bleeding && !best_bleed) || (bleeding == best_bleed && distance < best_distance))
        {
            next.emplace(candidate);
            best_bleed = bleeding;
            best_distance = distance;
        }
    }
    return next;
}

void GameSimulation::SimulationWorld::ReduceCooldownOnRicochet(std::uint64_t cast_id, CastRuntime &runtime)
{
    constexpr UpgradeRef upgrade = RicochetArrowUpgrade::RicochetCooldownReduction;
    const auto &reduction = rules.upgrades.ricochet_arrow.ricochet_cooldown_reduction;
    Tick *longest{};
    for (std::size_t index = 0; index < actors.player.cooldowns.size(); ++index)
    {
        if (index == static_cast<std::size_t>(SkillKind::RicochetArrow) - 1) continue;
        if (!longest || actors.player.cooldowns[index] > *longest)
            longest = &actors.player.cooldowns[index];
    }
    const auto available = reduction.maximum_reduction_ticks -
                           std::min(reduction.maximum_reduction_ticks, runtime.cooldown_ticks_saved);
    const auto saved = std::min({*longest, available, reduction.cooldown_reduction_per_ricochet_ticks});
    *longest -= saved;
    runtime.cooldown_ticks_saved += saved;
    RecordUpgradeEffect(upgrade, UpgradeEffectMetric::CooldownTicksSaved, saved);
    if (saved > 0)
        EmitUpgradeVisual(upgrade, UpgradeVisualStage::Resolve, actors.player.position,
                          actors.player.aim, cast_id, kPlayerRenderId);
}

void GameSimulation::SimulationWorld::BeginRicochetReturn(ProjectileRow projectile)
{
    auto &combat = projectile.combat;
    auto &motion = projectile.motion;
    const auto &rehit = rules.upgrades.ricochet_arrow.return_to_player_rehit;
    const auto to_player = Subtract(actors.player.position, motion.position);
    combat.returning = true;
    combat.homing = false;
    combat.homing_target = 0;
    projectile.episodes.return_started_tick = tick;
    projectile.episodes.return_start_position = motion.position;
    combat.source = combat.source.WithUpgrade(RicochetArrowUpgrade::ReturnToPlayerRehit);
    combat.hit_count = 0;
    combat.hit_ids.clear();
    combat.pierce_remaining = static_cast<std::uint8_t>(rehit.maximum_rehit_targets + HitStreakPierce());
    combat.damage = EffectDamage(combat.source, rehit.damage_multiplier);
    motion.remaining_range = std::max(0.1f, Length(to_player));
    motion.velocity = Multiply(Normalize(to_player), motion.speed);
}

void GameSimulation::SimulationWorld::OnProjectileRangeEnd(ProjectileRow projectile)
{
    auto &combat = projectile.combat;
    auto &motion = projectile.motion;
    if (combat.source.skill == SkillKind::PiercingShot && CanResplit(combat.source) &&
        HasUpgrade(combat.upgrade_mask, PiercingShotUpgrade::RangeEndSplit))
    {
        const auto &split = rules.upgrades.piercing_shot.range_end_split;
        const auto direction = Normalize(motion.velocity);
        const auto target = NearestEnemy(motion.position, split.search_radius);
        const auto source = combat.source.Child(PiercingShotUpgrade::RangeEndSplit);
        combat.dead = true;
        if (ProjectileBudgetSpent())
        {
            if (target) StrikeInsteadOfSplit(*target, source, split.damage_multiplier, split.projectile_count);
            return;
        }
        for (std::uint32_t index = 0; index < split.projectile_count; ++index)
            EmitUpgradeSpawnVisual(
                PiercingShotUpgrade::RangeEndSplit,
                FireProjectile(
                    {.source = source,
                     .upgrade_mask = InheritedUpgrades(source, combat.upgrade_mask),
                     .position = motion.position,
                     .direction = target ? Normalize(Subtract(target->motion.position, motion.position))
                                         : Rotate(direction, split.angles_degrees[index]),
                     .damage = EffectDamage(source, split.damage_multiplier),
                     .homing_target = target ? target->id.value : 0}));
    }
    else if (combat.source.skill == SkillKind::MultiShot && combat.hit_count == 0 &&
             HasUpgrade(combat.upgrade_mask, MultiShotUpgrade::MissedArrowRetarget))
    {
        constexpr UpgradeRef upgrade = MultiShotUpgrade::MissedArrowRetarget;
        const auto &retarget = rules.upgrades.multishot.missed_arrow_retarget;
        if (const auto target = NearestEnemy(motion.position, retarget.search_radius))
            if (const auto arrow = FireTrackingArrow(combat.source.Child(upgrade), motion.position, *target,
                                                     retarget.damage_multiplier))
                EmitUpgradeSpawnVisual(upgrade, *arrow);
        combat.dead = true;
    }
    else if (combat.source.skill == SkillKind::RicochetArrow && !combat.returning &&
             HasUpgrade(combat.upgrade_mask, RicochetArrowUpgrade::ReturnToPlayerRehit))
    {
        BeginRicochetReturn(projectile);
    }
    else if (combat.source.skill == SkillKind::BasicAttack && !combat.returning && combat.hit_count == 0 &&
             HasUpgrade(combat.upgrade_mask, BasicAttackUpgrade::MissedArrowReacquire))
    {
        const auto range = Skill(SkillKind::BasicAttack).range;
        const auto target = NearestEnemy(motion.position, range);
        if (!target)
        {
            combat.dead = true;
            return;
        }
        combat.returning = true;
        projectile.episodes.return_started_tick = tick;
        projectile.episodes.return_start_position = motion.position;
        combat.source = combat.source.WithUpgrade(BasicAttackUpgrade::MissedArrowReacquire);
        combat.damage = EffectDamage(combat.source, rules.upgrades.basic_attack.missed_arrow_reacquire.damage_multiplier);
        combat.homing = true;
        combat.homing_target = target->id.value;
        motion.remaining_range = range;
        motion.velocity = Multiply(Normalize(Subtract(target->motion.position, motion.position)), motion.speed);
        motion.radius *= rules.upgrades.basic_attack.missed_arrow_reacquire.collision_radius_multiplier;
    }
    else
    {
        ExplodeProjectile(projectile);
        combat.dead = true;
    }
}

void GameSimulation::SimulationWorld::ExplodeProjectile(ProjectileRow projectile)
{
    const auto &combat = projectile.combat;
    const auto position = projectile.motion.position;
    if (combat.explosion_radius <= 0.0f) return;
    const auto explosive_arrow = combat.source.skill == SkillKind::ExplosiveArrow;
    if (explosive_arrow && HasUpgrade(combat.upgrade_mask, ExplosiveArrowUpgrade::PreExplosionPull))
        PullIntoExplosion(projectile);
    auto source = combat.source;
    if (combat.explosion_source_upgrade < kUpgradeCount)
        source = source.WithUpgrade(combat.explosion_source_upgrade);
    RecordUpgradeEffect(source.Upgrade(), UpgradeEffectMetric::ExplosionsCreated);
    QueueAreaDamage(position, combat.explosion_radius,
                    {.amount = combat.explosion_damage != 0 ? combat.explosion_damage : combat.damage,
                     .source = source});
    auto geometry = ExplosionGeometry(combat.explosion_radius);
    if (explosive_arrow)
    {
        ApplyExplosiveArrowUpgrades(projectile);
        EmitVfx(DomainSignalKind::ExplosiveArrowMain, position, {}, combat.explosion_radius / 3.0f, 0.15f,
                0, 0, geometry);
        return;
    }
    const auto full_charge_explosion = source.Is(ChargedShotUpgrade::ExtendedFullChargeExplosion);
    if (full_charge_explosion) geometry.source_id = projectile.id.value;
    EmitVfx(DomainSignalKind::LargeExplosion, position, {}, combat.explosion_radius, 0.15f, 0, 0, geometry);
    if (full_charge_explosion)
        BindUpgradeVisual(combat_state.domain_signals.back(), source.Upgrade(), UpgradeVisualStage::Resolve,
                          source.cast_id, projectile.id.value);
}

void GameSimulation::SimulationWorld::PullIntoExplosion(ConstProjectileRow projectile)
{
    constexpr UpgradeRef upgrade = ExplosiveArrowUpgrade::PreExplosionPull;
    const auto position = projectile.motion.position;
    const auto radius = rules.upgrades.explosive_arrow.pre_explosion_pull.pull_radius;
    EmitVfx(DomainSignalKind::Pull, position, {}, radius, 0.12f);
    auto geometry = ExplosionGeometry(radius);
    geometry.source_id = projectile.id.value;
    EmitUpgradeVisual(upgrade, UpgradeVisualStage::Resolve, position, {},
                      projectile.combat.source.cast_id, projectile.id.value, geometry);
    CollectEnemiesWithin(position, radius, combat_state.explosion_query);
    for (const auto row : combat_state.explosion_query.rows)
    {
        auto enemy = actors.enemies[row];
        if (!enemy.life.dead && !enemy.life.boss &&
            DistanceSquared(position, enemy.motion.position) <= radius * radius)
            PullEnemy(enemy, position, radius, upgrade);
    }
}

void GameSimulation::SimulationWorld::ApplyExplosiveArrowUpgrades(ConstProjectileRow projectile)
{
    const auto &upgrades = rules.upgrades.explosive_arrow;
    const auto mask = projectile.combat.upgrade_mask;
    const auto &parent = projectile.combat.source;
    const auto position = projectile.motion.position;
    if (HasUpgrade(mask, ExplosiveArrowUpgrade::DelayedReexplosion))
    {
        const auto &reexplosion = upgrades.delayed_reexplosion;
        ScheduleAction({.due = tick + reexplosion.delay_ticks,
                        .kind = ScheduledKind::Explosion,
                        .source = parent.Child(ExplosiveArrowUpgrade::DelayedReexplosion),
                        .position = position,
                        .direction = {},
                        .damage_coefficient = reexplosion.damage_multiplier,
                        .radius = reexplosion.radius});
    }
    if (HasUpgrade(mask, ExplosiveArrowUpgrade::ThreeDelayedSatelliteBombs))
    {
        const auto &satellite = upgrades.three_delayed_satellite_bombs;
        for (std::uint32_t index = 0; index < satellite.bomb_count; ++index)
        {
            const auto bomb_position = Add(position, Multiply(
                Rotate({0.0f, 1.0f}, index * satellite.angular_spacing), satellite.placement_radius));
            if (!ContainsArenaPoint(rules.arena_boundary, bomb_position, 0.0f)) continue;
            ScheduleAction({.due = tick + satellite.delay_ticks,
                            .kind = ScheduledKind::Explosion,
                            .source = parent.Child(ExplosiveArrowUpgrade::ThreeDelayedSatelliteBombs),
                            .position = bomb_position,
                            .direction = {},
                            .damage_coefficient = satellite.damage_multiplier,
                            .radius = satellite.explosion_radius});
        }
    }
    if (HasUpgrade(mask, ExplosiveArrowUpgrade::EightDirectionFragments))
    {
        const auto &fragments = upgrades.eight_direction_fragments;
        const auto step = 360.0f / static_cast<float>(fragments.direction_count);
        const auto source = parent.Child(ExplosiveArrowUpgrade::EightDirectionFragments);
        const auto budget_spent = ProjectileBudgetSpent();
        if (budget_spent)
            QueueAreaDamage(position, projectile.combat.explosion_radius,
                            {.amount = EffectDamage(source, fragments.damage_multiplier), .source = source});
        for (std::uint32_t index = 0; !budget_spent && index < fragments.direction_count; ++index)
        {
            auto fragment = FireProjectile(
                {.source = source,
                 .position = position,
                 .direction = Rotate({0.0f, 1.0f}, index * step),
                 .damage = EffectDamage(parent, fragments.damage_multiplier)});
            fragment.motion.radius *= fragments.collision_radius_multiplier;
            fragment.combat.pierce_remaining = static_cast<std::uint8_t>(fragments.pierce + HitStreakPierce());
            EmitUpgradeSpawnVisual(ExplosiveArrowUpgrade::EightDirectionFragments, fragment);
        }
    }
    if (HasUpgrade(mask, ExplosiveArrowUpgrade::ExplosionLeavesBurningArea))
    {
        const auto &fire = upgrades.explosion_leaves_burning_area;
        SpawnArea({.kind = AreaKind::Damage,
                   .source = parent.Child(ExplosiveArrowUpgrade::ExplosionLeavesBurningArea),
                   .position = position,
                   .radius = fire.radius,
                   .damage = EffectDamage(parent, fire.damage_multiplier_per_tick),
                   .on_hit = {.burn = true},
                   .duration = fire.duration_ticks});
    }
    if (HasUpgrade(mask, ExplosiveArrowUpgrade::ApplyBleedAndBloodExplosions))
    {
        const auto &blood = upgrades.apply_bleed_and_blood_explosions;
        const auto source = parent.Child(ExplosiveArrowUpgrade::ApplyBleedAndBloodExplosions);
        std::uint32_t explosions{};
        CollectEnemiesWithin(position, blood.radius, combat_state.explosion_query);
        for (const auto row : combat_state.explosion_query.rows)
        {
            if (explosions >= blood.maximum_explosions_per_cast) break;
            auto enemy = actors.enemies[row];
            if (enemy.life.dead ||
                DistanceSquared(position, enemy.motion.position) > blood.radius * blood.radius)
                continue;
            if (enemy.status.bleed_count == 0)
                ApplyBleed(enemy, StatusAttack(source), BleedStacks(blood.bleed_stacks), source);
            TriggerUpgradeExplosion(source, enemy.motion.position, blood.radius, blood.damage_multiplier,
                                    DomainSignalKind::SmallExplosion, projectile.id.value);
            ++explosions;
        }
    }
}

void GameSimulation::SimulationWorld::OnSkillKill(EnemyRow enemy, CastRuntime &runtime)
{
    ++runtime.kills;
    if (runtime.skill == SkillKind::ChargedShot) OnChargedShotKill(runtime);
    if (!CanResplit(enemy.cold.last_damage)) return;
    switch (runtime.skill)
    {
    case SkillKind::RicochetArrow: OnRicochetArrowKill(enemy, runtime); break;
    case SkillKind::ArrowRain: OnArrowRainKill(enemy, runtime); break;
    case SkillKind::Trap: OnTrapKill(enemy, runtime); break;
    default: break;
    }
}

void GameSimulation::SimulationWorld::OnChargedShotKill(CastRuntime &runtime)
{
    constexpr UpgradeRef upgrade = ChargedShotUpgrade::FullChargeMultiKillCooldownRefund;
    const auto &refund = rules.upgrades.charged_shot.full_charge_multi_kill_cooldown_refund;
    if (!runtime.full_charge || runtime.kill_effect_triggered ||
        !HasUpgrade(runtime.upgrade_mask, upgrade) ||
        runtime.kills < refund.minimum_normal_enemy_kills)
        return;
    const auto saved = RefundCooldownFraction(
        actors.player.cooldowns[static_cast<std::size_t>(SkillKind::ChargedShot) - 1],
        refund.current_cooldown_refund_fraction);
    RecordUpgradeEffect(upgrade, UpgradeEffectMetric::CooldownTicksSaved, saved);
    if (saved > 0)
        EmitUpgradeVisual(upgrade, UpgradeVisualStage::Resolve, actors.player.position,
                          actors.player.aim, runtime.cast_id, kPlayerRenderId);
    runtime.kill_effect_triggered = true;
}

void GameSimulation::SimulationWorld::OnRicochetArrowKill(ConstEnemyRow enemy, CastRuntime &runtime)
{
    const auto &upgrades = rules.upgrades.ricochet_arrow;
    const auto position = enemy.motion.position;
    if (HasUpgrade(runtime.upgrade_mask, RicochetArrowUpgrade::KillSmallArrows))
    {
        const auto &small = upgrades.kill_small_arrows;
        const auto source = enemy.cold.last_damage.Child(RicochetArrowUpgrade::KillSmallArrows);
        std::array<std::uint64_t, 4> excluded{enemy.id.value};
        for (std::size_t index = 0; index < small.arrows_per_kill; ++index)
        {
            if (runtime.spawn_count >= small.maximum_arrows_per_cast) break;
            const auto target = NearestEnemy(position, small.search_radius,
                                             std::span(excluded).first(index + 1));
            if (!target) break;
            const auto arrow = FireTrackingArrow(source, position, *target, small.damage_multiplier);
            excluded[index + 1] = target->id.value;
            ++runtime.spawn_count;
            if (index == 0 && arrow) EmitUpgradeSpawnVisual(source.Upgrade(), *arrow);
        }
    }
    if (HasUpgrade(runtime.upgrade_mask, RicochetArrowUpgrade::OriginalRicochetKillNewChain) &&
        !runtime.kill_effect_triggered)
    {
        const auto &chain = upgrades.original_ricochet_kill_new_chain;
        const auto source = enemy.cold.last_damage.Child(RicochetArrowUpgrade::OriginalRicochetKillNewChain);
        if (const auto target = NearestEnemy(position, chain.search_radius))
        {
            runtime.kill_effect_triggered = true;
            if (auto arrow = FireTrackingArrow(source, position, *target, chain.damage_multiplier))
            {
                arrow->combat.bounce_remaining = static_cast<std::uint8_t>(chain.new_chain_targets - 1);
                EmitUpgradeSpawnVisual(source.Upgrade(), *arrow);
            }
        }
    }
}

void GameSimulation::SimulationWorld::OnArrowRainKill(ConstEnemyRow enemy, CastRuntime &runtime)
{
    constexpr UpgradeRef upgrade = ArrowRainUpgrade::AreaKillArrowOutside;
    const auto &outside = rules.upgrades.arrow_rain.area_kill_arrow_outside;
    if (!HasUpgrade(runtime.upgrade_mask, upgrade) ||
        runtime.transfer_count >= outside.maximum_triggers_per_cast)
        return;
    const auto area = std::ranges::find_if(actors.areas, [&](const AreaActor &value) {
        return value.source.cast_id == runtime.cast_id &&
               value.source.skill == SkillKind::ArrowRain && value.source.IsOriginal();
    });
    if (area == actors.areas.end()) return;
    std::optional<EnemyRow> target{};
    auto best = std::numeric_limits<float>::max();
    for (auto candidate : actors.enemies)
    {
        if (candidate.life.dead || candidate.life.health <= 0 ||
            DistanceSquared(area->position, candidate.motion.position) <= area->radius * area->radius)
            continue;
        const auto distance = DistanceSquared(enemy.motion.position, candidate.motion.position);
        if (distance < best)
        {
            target.emplace(candidate);
            best = distance;
        }
    }
    if (!target) return;
    ++runtime.transfer_count;
    if (const auto arrow = FireTrackingArrow(enemy.cold.last_damage.Child(upgrade), enemy.motion.position,
                                             *target, outside.damage_multiplier))
        EmitUpgradeSpawnVisual(upgrade, *arrow);
}

void GameSimulation::SimulationWorld::OnTrapKill(ConstEnemyRow enemy, CastRuntime &runtime)
{
    constexpr UpgradeRef upgrade = TrapUpgrade::TrapKillSmallTrap;
    const auto &small = rules.upgrades.trap.trap_kill_small_trap;
    if (!HasUpgrade(runtime.upgrade_mask, upgrade) ||
        runtime.spawn_count >= small.maximum_small_traps_per_cast)
        return;
    const auto target = NearestEnemy(enemy.motion.position, std::numeric_limits<float>::max());
    if (!target) return;
    const auto &trap = SpawnArea({.kind = AreaKind::Trap,
                                  .source = enemy.cold.last_damage.Child(upgrade),
                                  .position = target->motion.position,
                                  .radius = small.detection_radius,
                                  .effect_radius = small.explosion_radius,
                                  .damage = EffectDamage(enemy.cold.last_damage, small.damage_multiplier),
                                  .activation_delay = small.activation_delay_ticks,
                                  .duration = small.active_duration_ticks});
    EmitUpgradeVisual(upgrade, UpgradeVisualStage::Spawn, trap.position, {}, runtime.cast_id, trap.id.value);
    ++runtime.spawn_count;
}

}
