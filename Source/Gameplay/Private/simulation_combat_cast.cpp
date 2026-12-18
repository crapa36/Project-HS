#include "simulation_combat_helpers.hpp"

#include <algorithm>
#include <set>
#include <tuple>

namespace hs
{

using namespace gameplay_detail;

void GameSimulation::SimulationWorld::CastBasicAttack()
{
    if (!current_input.held.basic_attack_held || actors.player.charging ||
        actors.player.active_cast_tick > tick || tick < actors.player.next_basic_attack)
    {
        return;
    }
    const auto &definition = rules.skills[static_cast<std::size_t>(SkillKind::BasicAttack)];
    const auto &upgrades = rules.upgrades.basic_attack;
    actors.player.has_move_target = false;
    EmitSignal(DomainSignalKind::BasicAttackStarted, actors.player.position,
               static_cast<std::uint8_t>(SkillKind::BasicAttack));
    const auto attack_interval = std::max<Tick>(1, static_cast<Tick>(
        std::floor(60.0f / EffectiveAttackSpeed() + 0.5f)));
    const auto animation_ticks = std::max<Tick>(
        1, attack_interval > kAnimationBlendOutTicks
               ? attack_interval - kAnimationBlendOutTicks
               : 1);
    const auto release_ticks = AnimationMarkerTicks(kBasicArrowReleaseTicks,
                                                    animation_ticks);
    actors.player.next_basic_attack = tick + attack_interval;
    if (Metrics().CapturesAttackCounts())
        ++Metrics().skill_uses[static_cast<std::size_t>(SkillKind::BasicAttack)];
    if (Metrics().detailed_balance_captured)
    {
        const auto base_interval = std::max<Tick>(
            1, static_cast<Tick>(std::floor(
                   60.0f / rules.stats.base_basic_attack_rate_per_second + 0.5f)));
        Metrics().stat_utility[static_cast<std::size_t>(StatKind::AttackSpeed)] +=
            base_interval - std::min(base_interval, attack_interval);
    }
    actors.player.basic_attack_animation_start = tick;
    actors.player.basic_attack_animation_until = actors.player.next_basic_attack;
    ++actors.player.basic_sequence;
    actors.player.facing = actors.player.aim;
    const auto cast_id = TakeSimulationIdentity(next_cast_id);
    actors.player.basic_attack_cast_id = cast_id;
    actors.player.basic_attack_release_tick = tick + release_ticks;
    const auto mask = actors.player.upgrades[0];
    FindOrCreateCastRuntime(cast_id, SkillKind::BasicAttack).upgrade_mask = mask;
    const auto fire = [&](Float2 direction, float coefficient,
                          std::uint8_t source_upgrade = kNoSource,
                          bool empowered = false, float fan_angle = 0.0f) {
        auto arrow = ScheduledAction{tick + release_ticks, ScheduledKind::Projectile,
                  SkillKind::BasicAttack, actors.player.position, direction, coefficient,
                  0.0f, 0.0f, 1, mask, EffectOrigin::Original, cast_id,
                  source_upgrade};
        if (empowered)
        {
            arrow.visual_owner_id = cast_id;
            arrow.visual_fan_angle = fan_angle;
        }
        ScheduleAction(arrow);
    };

    if (HasUpgrade(mask, 8) && tick <= actors.player.active_basic_empower_until)
    {
        const auto &post_active = upgrades.post_active_three_arrow;
        for (std::uint32_t index = 0; index < post_active.projectile_count; ++index)
        {
            const auto angle = post_active.angles_degrees[index];
            fire(Rotate(actors.player.aim, angle), post_active.damage_multiplier_per_arrow,
                 angle == 0.0f ? kNoSource : 7, true, angle);
        }
        actors.player.active_basic_empower_until = 0;
    }
    else
    {
        fire(actors.player.aim, definition.damage_coefficient);
    }
    const auto &third_attack = upgrades.third_attack_delayed;
    if (HasUpgrade(mask, 1) &&
        actors.player.basic_sequence % third_attack.cadence_interval == 0)
    {
        ScheduleAction({tick + release_ticks + third_attack.delay_ticks, ScheduledKind::Projectile,
                  SkillKind::BasicAttack,
                  actors.player.position, actors.player.aim, third_attack.damage_multiplier, 0.0f, 0.0f, 1,
                  static_cast<std::uint8_t>(mask & ~std::uint8_t{1}),
                  EffectOrigin::Original, cast_id, 0});
    }
    DispatchBasicAttackRules(release_ticks, cast_id);
}

bool GameSimulation::SimulationWorld::CastSkill(SkillKind skill)
{
    const auto skill_index = static_cast<std::size_t>(skill);
    const auto cooldown_index = skill_index - 1;
    const auto &definition = rules.skills[skill_index];
    if (skill_index == 0 || skill_index >= kCombatSkillCount ||
        actors.player.cooldowns[cooldown_index] != 0 || actors.player.charging ||
        actors.player.active_cast_tick > tick || tick < actors.player.retreat_until)
    {
        return false;
    }
    StartSkillCooldown(skill);
    actors.player.active_animation_start = tick;
    actors.player.basic_attack_animation_until = tick;
    CancelPendingBasicAttack();
    constexpr std::array<Tick, kCombatSkillCount> recovery_ticks{
        0, 15, 18, 9, 18, 15, 15, 15, 13};
    actors.player.active_cast_tick = tick + recovery_ticks[skill_index];
    actors.player.active_animation_until = actors.player.active_cast_tick + kAnimationBlendOutTicks;
    const auto cast_id = TakeSimulationIdentity(next_cast_id);
    const auto mask = actors.player.upgrades[skill_index];
    FindOrCreateCastRuntime(cast_id, skill).upgrade_mask = mask;
    const auto skill_release_ticks = AnimationMarkerTicks(
        kSkillArrowReleaseTicks, recovery_ticks[skill_index]);
    actors.player.facing = actors.player.aim;
    const auto target_delta = Float2{current_input.held.aim_world.x - actors.player.position.x,
                                     current_input.held.aim_world.z - actors.player.position.y};
    const auto target_distance = Length(target_delta);
    const auto target = Add(actors.player.position,
                            Multiply(Normalize(target_delta, actors.player.aim),
                                     std::min(target_distance, rules.skills[skill_index].range)));

    switch (rules.skills[skill_index].handler)
    {
    case AbilityHandlerId::PiercingProjectile:
        ScheduleAction({tick + skill_release_ticks, ScheduledKind::Projectile, skill,
                  actors.player.position, actors.player.aim,
                  definition.damage_coefficient,
                  0.0f, 0.0f, 1, mask,
                  EffectOrigin::Original, cast_id});
        if (HasUpgrade(mask, 1))
        {
            const auto &followup = rules.upgrades.piercing_shot.delayed_followup;
            ScheduleAction({tick + skill_release_ticks + followup.delay_ticks, ScheduledKind::Projectile,
                      skill, actors.player.position,
                      actors.player.aim, followup.damage_multiplier, 0.0f, 0.0f, 1, 0,
                      EffectOrigin::Derived, cast_id, 0});
        }
        if (HasUpgrade(mask, 4))
        {
            const auto &trail = rules.upgrades.piercing_shot.damaging_slow_trail;
            const auto half_length = definition.range * 0.5f;
            auto &area = SpawnArea(
                AreaKind::Damage, skill,
                Add(actors.player.position, Multiply(actors.player.aim, half_length)), trail.width * 0.5f,
                trail.damage_multiplier_per_tick, static_cast<float>(trail.duration_ticks) /
                    60.0f, 0.0f, EffectOrigin::Derived, cast_id, 0,
                trail.slow_fraction, static_cast<float>(trail.slow_duration_ticks) / 60.0f);
            area.interval = trail.tick_interval_ticks;
            area.direction = actors.player.aim;
            area.half_length = half_length;
            area.source_upgrade = 3;
        }
        break;
    case AbilityHandlerId::UniformFanProjectiles:
    {
        const auto &multishot = rules.upgrades.multishot;
        const auto miss_retarget_mask = static_cast<std::uint8_t>(
            mask & (std::uint8_t{1} << 7));
        ScheduleAction({tick + skill_release_ticks, ScheduledKind::Volley, skill,
                  actors.player.position, actors.player.aim,
                  definition.damage_coefficient,
                  0.0f, 0.0f, rules.skills[skill_index].projectile_count, mask,
                  EffectOrigin::Original, cast_id});
        if (HasUpgrade(mask, 1))
        {
            const auto &second_fan = multishot.delayed_second_fan;
            ScheduleAction({tick + skill_release_ticks + second_fan.delay_ticks, ScheduledKind::Volley,
                      skill, actors.player.position, actors.player.aim,
                      second_fan.damage_multiplier_per_arrow, 0.0f, 0.0f,
                      static_cast<std::uint8_t>(second_fan.projectile_count),
                      miss_retarget_mask,
                      EffectOrigin::Derived, cast_id, 0});
        }
        if (HasUpgrade(mask, 4))
        {
            const auto &rear_fan = multishot.rear_fan;
            const auto count = rear_fan.projectile_count;
            const auto step = count > 1
                                  ? rear_fan.fan_angle_degrees /
                                        static_cast<float>(count - 1)
                                  : 0.0f;
            for (std::uint32_t index = 0; index < count; ++index)
            {
                const auto angle = -rear_fan.fan_angle_degrees * 0.5f +
                                   step * static_cast<float>(index);
                auto rear_arrow = ScheduledAction{tick + skill_release_ticks, ScheduledKind::Projectile,
                          skill, actors.player.position,
                          Rotate(Multiply(actors.player.aim, -1.0f), angle),
                          rear_fan.damage_multiplier,
                          0.0f, 0.0f, 1, miss_retarget_mask,
                          EffectOrigin::Derived, cast_id, 3};
                rear_arrow.visual_fan_angle = angle;
                ScheduleAction(rear_arrow);
            }
        }
        if (HasUpgrade(mask, 7))
        {
            const auto &outer = multishot.two_additional_outer_arrows;
            for (std::uint32_t index = 0; index < outer.additional_projectiles; ++index)
            {
                const auto angle = outer.outer_angles_degrees[index];
                auto outer_arrow = ScheduledAction{tick + skill_release_ticks, ScheduledKind::Projectile,
                          skill, actors.player.position, Rotate(actors.player.aim, angle),
                          outer.damage_multiplier,
                          0.0f, 0.0f, 1, mask, EffectOrigin::Original, cast_id, 6};
                outer_arrow.visual_fan_angle = angle;
                ScheduleAction(outer_arrow);
            }
        }
        break;
    }
    case AbilityHandlerId::ProjectileToAreaExplosion:
        ScheduleAction({tick + skill_release_ticks, ScheduledKind::Projectile, skill,
                  actors.player.position, actors.player.aim,
                  definition.damage_coefficient,
                  0.0f, 0.0f, 1, mask,
                  EffectOrigin::Original, cast_id});
        break;
    case AbilityHandlerId::NearestUnhitTargetRicochet:
        ScheduleAction({tick + skill_release_ticks, ScheduledKind::Projectile, skill,
                  actors.player.position, actors.player.aim,
                  definition.damage_coefficient,
                  0.0f, 0.0f, 1, mask,
                  EffectOrigin::Original, cast_id});
        break;
    case AbilityHandlerId::TargetedPeriodicArea:
    {
        const auto &arrow_rain = rules.upgrades.arrow_rain;
        auto &area = SpawnArea(AreaKind::Damage, skill, target, definition.area_radius,
                  definition.damage_coefficient,
                  HasUpgrade(mask, 8)
                      ? static_cast<float>(arrow_rain.extend_area_and_leave_slow.area_duration_ticks) / 60.0f
                      : static_cast<float>(definition.duration_ticks) / 60.0f,
                  static_cast<float>(definition.activation_delay_ticks) / 60.0f,
                  EffectOrigin::Original, cast_id, mask,
                  HasUpgrade(mask, 6) ? arrow_rain.area_slow.slow_fraction : 0.0f,
                  HasUpgrade(mask, 6)
                      ? static_cast<float>(arrow_rain.area_slow.slow_duration_ticks) / 60.0f
                      : 0.0f);
        area.interval = definition.tick_interval_ticks;
        EmitVfx(DomainSignalKind::ArrowRainCast, target, actors.player.aim, 1.0f, 0.1f);
        if (HasUpgrade(mask, 1))
        {
            const auto &secondary = arrow_rain.delayed_forward_secondary_area;
            ScheduleAction({tick + secondary.delay_ticks, ScheduledKind::Area, skill,
                      Add(target, Multiply(actors.player.aim, secondary.forward_offset)), actors.player.aim,
                      secondary.damage_multiplier_per_tick, secondary.radius,
                      static_cast<float>(secondary.duration_ticks) / 60.0f, 1, 0,
                      EffectOrigin::Derived, cast_id, 0});
        }
        break;
    }
    case AbilityHandlerId::ForwardRollLeaveTrap:
    {
        const auto &trap = rules.upgrades.trap;
        const auto &trap_definition = definition;
        const auto origin = actors.player.position;
        if (HasUpgrade(mask, 1))
        {
            const auto &roll = trap.roll_path_traps;
            bool cast_cue_emitted = false;
            for (std::uint32_t index = 0; index < roll.trap_count; ++index)
            {
                auto &area = SpawnArea(AreaKind::Trap, skill,
                          Add(origin, Multiply(actors.player.aim,
                               roll.spacing * static_cast<float>(index))),
                          trap_definition.detection_radius,
                          roll.damage_multiplier_per_trap,
                          static_cast<float>(trap_definition.active_duration_ticks) / 60.0f,
                          static_cast<float>(trap_definition.activation_delay_ticks) / 60.0f,
                          EffectOrigin::Original, cast_id, mask,
                          trap_definition.slow_fraction,
                          static_cast<float>(trap_definition.slow_duration_ticks) / 60.0f,
                          trap_definition.area_radius,
                          false, 0);
                if (!cast_cue_emitted)
                {
                    EmitVfx(DomainSignalKind::TrapCast, area.position,
                            actors.player.aim, 0.8f, 1.05f);
                    cast_cue_emitted = true;
                    auto &signal = combat_state.domain_signals.back();
                    signal.upgrade_skill = static_cast<std::uint8_t>(skill);
                    signal.upgrade_index = 0;
                    signal.upgrade_stage = UpgradeVisualStage::Spawn;
                    signal.upgrade_cast_id = area.cast_id;
                    signal.upgrade_owner_id = area.id.value;
                }
                else
                {
                    EmitUpgradeVisual(skill, 1, UpgradeVisualStage::Spawn,
                                      area.position, actors.player.aim,
                                      area.cast_id, area.id.value);
                    combat_state.domain_signals.back().scale = 0.8f;
                }
            }
        }
        else
        {
            SpawnArea(AreaKind::Trap, skill, origin, trap_definition.detection_radius,
                      definition.damage_coefficient,
                      static_cast<float>(trap_definition.active_duration_ticks) / 60.0f,
                      static_cast<float>(trap_definition.activation_delay_ticks) / 60.0f,
                      EffectOrigin::Original, cast_id, mask,
                      trap_definition.slow_fraction,
                      static_cast<float>(trap_definition.slow_duration_ticks) / 60.0f,
                      trap_definition.area_radius);
            EmitVfx(DomainSignalKind::TrapCast, origin);
        }
        actors.player.retreat_until = tick + trap_definition.forward_roll_duration_ticks + 1;
        actors.player.retreat_velocity = Multiply(
            actors.player.aim, trap_definition.forward_roll_distance /
                            (static_cast<float>(trap_definition.forward_roll_duration_ticks) *
                             kTickSeconds));
        actors.player.retreat_followup_cast = cast_id;
        actors.player.retreat_upgrade_mask = mask;
        actors.player.retreat_landing_pending = true;
        actors.player.forced_move_skill = SkillKind::Trap;
        break;
    }
    case AbilityHandlerId::ForcedRetreatAndProjectile:
    {
        const auto &retreat = rules.upgrades.retreat_shot;
        EmitVfx(DomainSignalKind::RetreatMoved, actors.player.position,
                Multiply(actors.player.aim, -1.0f), 1.0f, 0.1f);
        const auto retreat_release_ticks = AnimationMarkerTicks(
            4, recovery_ticks[skill_index]);
        auto first_arrow = ScheduledAction{tick + retreat_release_ticks, ScheduledKind::Projectile, skill,
                   actors.player.position,
                   HasUpgrade(mask, 1)
                       ? Rotate(actors.player.aim,
                                retreat.replace_with_three_arrows.angles_degrees[0])
                       : actors.player.aim,
                   HasUpgrade(mask, 1)
                       ? retreat.replace_with_three_arrows.damage_multiplier_per_arrow
                       : definition.damage_coefficient,
                   0.0f, 0.0f, 1, mask,
                   EffectOrigin::Original, cast_id,
                   static_cast<std::uint8_t>(HasUpgrade(mask, 1)
                                                 ? 0
                                                 : kNoSource)};
        first_arrow.visual_fan_angle = HasUpgrade(mask, 1)
                                           ? retreat.replace_with_three_arrows.angles_degrees[0]
                                           : 0.0f;
        ScheduleAction(first_arrow);
        if (HasUpgrade(mask, 1))
        {
            const auto count = retreat.replace_with_three_arrows.projectile_count;
            for (std::uint32_t index = 1; index < count; ++index)
            {
                const auto angle = retreat.replace_with_three_arrows.angles_degrees[index];
                auto extra_arrow = ScheduledAction{tick + retreat_release_ticks,
                          ScheduledKind::Projectile, skill, actors.player.position,
                          Rotate(actors.player.aim, angle),
                          retreat.replace_with_three_arrows.damage_multiplier_per_arrow,
                          0.0f, 0.0f, 1,
                           mask, EffectOrigin::Original, cast_id, 0};
                extra_arrow.visual_fan_angle = angle;
                ScheduleAction(extra_arrow);
            }
        }
        actors.player.retreat_until = tick + definition.forced_move_duration_ticks + 1;
        actors.player.retreat_velocity = Multiply(
            actors.player.aim, -definition.forced_move_distance /
                            (static_cast<float>(definition.forced_move_duration_ticks) *
                             kTickSeconds));
        actors.player.retreat_followup_cast = cast_id;
        actors.player.retreat_upgrade_mask = mask;
        actors.player.retreat_landing_pending = true;
        actors.player.forced_move_skill = SkillKind::RetreatShot;
        if (HasUpgrade(mask, 2))
        {
            const auto &small_trap = retreat.small_trap_at_start;
            SpawnArea(AreaKind::Trap, skill, actors.player.position,
                      small_trap.detection_radius,
                      small_trap.damage_multiplier,
                       static_cast<float>(small_trap.active_duration_ticks) / 60.0f,
                       static_cast<float>(small_trap.activation_delay_ticks) / 60.0f,
                      EffectOrigin::Derived, cast_id, 0, 0.0f, 0.0f,
                       small_trap.explosion_radius,
                      false, 1);
        }
        if (HasUpgrade(mask, 3))
        {
            const auto &slow = retreat.slow_trail;
            const auto trail_radius = slow.radius;
            auto &trail = SpawnArea(AreaKind::Slow, skill,
                       Add(actors.player.position, Multiply(actors.player.retreat_velocity,
                           static_cast<float>(definition.forced_move_duration_ticks) *
                           kTickSeconds * 0.5f)), trail_radius,
                       0.0f, static_cast<float>(slow.duration_ticks) / 60.0f, 0.0f,
                      EffectOrigin::Derived, cast_id, 0, slow.slow_fraction,
                       static_cast<float>(slow.slow_duration_ticks) / 60.0f,
                       0.0f, false, 2);
            trail.direction = Normalize(actors.player.retreat_velocity);
            trail.half_length = definition.forced_move_distance * 0.5f;
        }
        if (HasUpgrade(mask, 6))
        {
            actors.player.next_active_refund_until =
                tick + retreat.next_other_active_cooldown_refund.activation_window_ticks;
            actors.player.next_active_refund_source = skill;
        }
        if (HasUpgrade(mask, 8))
        {
            actors.player.retreat_followup_tick =
                tick + retreat.delayed_second_retreat_and_arrow.delay_after_first_move_ticks;
            actors.player.retreat_followup_direction = actors.player.aim;
        }
        break;
    }
    case AbilityHandlerId::BasicProjectileCadence:
    case AbilityHandlerId::HoldReleaseLinearCharge:
        return false;
    }

    CompleteActiveSkill(skill, cooldown_index, cast_id);
    return true;
}

void GameSimulation::SimulationWorld::CompleteActiveSkill(SkillKind skill, std::size_t cooldown_index, std::uint64_t cast_id)
{
    actors.player.active_basic_empower_until =
        tick + rules.upgrades.basic_attack.post_active_three_arrow.activation_window_ticks;
    if (actors.player.next_active_refund_until >= tick &&
        actors.player.next_active_refund_source != SkillKind::Count &&
        actors.player.next_active_refund_source != skill)
    {
        const auto before = actors.player.cooldowns[cooldown_index];
        actors.player.cooldowns[cooldown_index] -= static_cast<Tick>(
            actors.player.cooldowns[cooldown_index] *
            rules.upgrades.retreat_shot.next_other_active_cooldown_refund
                .cooldown_refund_fraction);
        const auto saved = before - actors.player.cooldowns[cooldown_index];
        RecordUpgradeEffect(actors.player.next_active_refund_source, 5,
                            UpgradeEffectMetric::CooldownTicksSaved,
                            saved);
        if (saved > 0)
        {
            EmitUpgradeVisual(actors.player.next_active_refund_source, 6,
                              UpgradeVisualStage::Resolve, actors.player.position,
                              actors.player.aim, cast_id, kPlayerRenderId);
        }
        actors.player.next_active_refund_until = 0;
        actors.player.next_active_refund_source = SkillKind::Count;
    }
    DispatchAbilityRules(skill, cooldown_index);
    actors.player.last_active = skill;
    actors.player.last_active_tick = tick;
    EmitSignal(DomainSignalKind::AbilityUsed, actors.player.position,
               static_cast<std::uint8_t>(skill));
}

bool GameSimulation::SimulationWorld::TryBeginSkill(SkillKind skill)
{
    if (rules.skills[static_cast<std::size_t>(skill)].handler ==
        AbilityHandlerId::HoldReleaseLinearCharge)
    {
        const auto cooldown = static_cast<std::size_t>(skill) - 1;
        if (actors.player.cooldowns[cooldown] != 0 || actors.player.charging ||
            actors.player.active_cast_tick > tick || tick < actors.player.retreat_until)
        {
            return false;
        }
        CancelPendingBasicAttack();
        actors.player.basic_attack_animation_until = tick;
        actors.player.charging = true;
        actors.player.charging_skill = skill;
        actors.player.charge_start = tick;
        actors.player.charge_cast_id = HasUpgrade(
            actors.player.upgrades[static_cast<std::size_t>(skill)], 2)
            ? TakeSimulationIdentity(next_cast_id) : 0;
        EmitSignal(DomainSignalKind::ChargedShotStarted, actors.player.position,
                   static_cast<std::uint8_t>(skill));
        return true;
    }
    return CastSkill(skill);
}

void GameSimulation::SimulationWorld::ConsumeBufferedSkill()
{
    if (session_phase != SessionPhase::Playing ||
        actors.player.buffered_skill == SkillKind::Count)
    {
        return;
    }
    if (tick > actors.player.buffered_skill_expires)
    {
        actors.player.ClearBufferedSkill();
        return;
    }
    const auto buffered = actors.player.buffered_skill;
    const auto buffered_slot = actors.player.buffered_skill_slot;
    if (TryBeginSkill(buffered))
    {
        if (buffered == SkillKind::ChargedShot)
            actors.player.charging_slot = buffered_slot;
        actors.player.ClearBufferedSkill();
    }
}

GameSimulation::SimulationWorld::ChargeTickState
GameSimulation::SimulationWorld::ChargeTicks() const noexcept
{
    const auto mask = actors.player.upgrades[static_cast<std::size_t>(SkillKind::ChargedShot)];
    const auto maximum = HasUpgrade(mask, 1)
        ? rules.upgrades.charged_shot.extended_full_charge_explosion.maximum_charge_time_ticks
        : rules.skills[static_cast<std::size_t>(SkillKind::ChargedShot)].maximum_charge_time_ticks;
    const auto unaccelerated = std::min(tick - actors.player.charge_start, maximum);
    const auto elapsed = HasUpgrade(mask, 2)
        ? std::min(maximum, static_cast<Tick>(
              unaccelerated / rules.upgrades.charged_shot.faster_charge.charge_time_multiplier))
        : unaccelerated;
    return {maximum, unaccelerated, elapsed};
}

void GameSimulation::SimulationWorld::ReleaseChargedShot()
{
    const auto mask = actors.player.upgrades[static_cast<std::size_t>(SkillKind::ChargedShot)];
    const auto &definition = rules.skills[static_cast<std::size_t>(SkillKind::ChargedShot)];
    const auto &upgrades = rules.upgrades.charged_shot;
    const auto charge = ChargeTicks();
    if (HasUpgrade(mask, 2))
    {
        RecordUpgradeEffect(SkillKind::ChargedShot, 1,
                            UpgradeEffectMetric::ChargeTicksSaved,
                            charge.elapsed - charge.unaccelerated);
    }
    const auto ratio = static_cast<float>(charge.elapsed) / static_cast<float>(charge.maximum);
    const auto minimum = HasUpgrade(mask, 3)
                             ? upgrades.increase_minimum_charge_damage.minimum_damage_multiplier
                             : definition.minimum_damage_multiplier;
    const auto maximum = HasUpgrade(mask, 1)
                             ? upgrades.extended_full_charge_explosion.maximum_damage_multiplier
                             : definition.maximum_damage_multiplier;
    const auto coefficient = std::lerp(minimum, maximum, ratio);
    const auto cast_id = actors.player.charge_cast_id != 0
        ? actors.player.charge_cast_id : TakeSimulationIdentity(next_cast_id);
    actors.player.facing = actors.player.aim;
    auto &runtime = FindOrCreateCastRuntime(cast_id, SkillKind::ChargedShot);
    runtime.upgrade_mask = mask;
    runtime.full_charge = ratio >= 0.999f;
    {
        auto projectile = FireProjectile(SkillKind::ChargedShot, actors.player.position,
                                              actors.player.aim, coefficient,
                                              EffectOrigin::Original, cast_id, mask);
        projectile.motion.remaining_range = std::lerp(
            definition.minimum_range, definition.maximum_range,
            ratio);
        projectile.motion.radius = std::lerp(definition.minimum_collision_radius,
                                       definition.maximum_collision_radius, ratio);
        if (HasUpgrade(mask, 4))
        {
            projectile.combat.pierce_remaining +=
                static_cast<std::uint16_t>(upgrades.additional_pierce.additional_pierce);
        }
        if (HasUpgrade(mask, 5))
        {
            projectile.combat.bleed_stacks = static_cast<std::uint8_t>(
                upgrades.charge_bleed_full_charge_rupture.bleed_stacks);
        }
        if (HasUpgrade(mask, 1) && ratio >= 0.999f)
        {
            projectile.combat.explosion_radius = upgrades.extended_full_charge_explosion.explosion_radius;
            projectile.combat.explosion_damage = RoundFinalDamage(
                EffectiveAttack() *
                upgrades.extended_full_charge_explosion
                    .full_charge_end_explosion_damage_multiplier, rules);
            projectile.combat.explosion_source_upgrade = 0;
        }
        projectile.combat.full_charge = ratio >= 0.999f;
        projectile.combat.charge_ratio = ratio;
    }
    StartSkillCooldown(SkillKind::ChargedShot);
    actors.player.active_animation_start = tick;
    actors.player.basic_attack_animation_until = tick;
    actors.player.active_cast_tick = tick + 9;
    actors.player.active_animation_until = actors.player.active_cast_tick + kAnimationBlendOutTicks;
    CancelChargedShot(true);
    CompleteActiveSkill(SkillKind::ChargedShot, static_cast<std::size_t>(SkillKind::ChargedShot) - 1, cast_id);
}

void GameSimulation::SimulationWorld::CastAttackPhase()
{
    CastBasicAttack();
    if(combat_state.boss_actions_dirty)
    {
        std::ranges::sort(combat_state.boss_actions,[](const BossAction &a,const BossAction &b) {
            return a.due!=b.due?a.due<b.due:a.schedule_sequence<b.schedule_sequence;
        });
        combat_state.boss_actions_dirty=false;
    }
    std::size_t boss_actions_executed{};
    while (boss_actions_executed < combat_state.boss_actions.size() &&
           combat_state.boss_actions[boss_actions_executed].due <= tick)
    {
        const auto action = combat_state.boss_actions[boss_actions_executed++];
        auto boss = FindEnemy(action.boss_id);
        if (!boss || boss->life.dead) continue;
        boss->action.attack_cast_id = action.cast_id;
        boss->action.boss_action_started = action.animation_started;
        boss->action.boss_action_until = action.due;
        boss->action.boss_action_recoil = action.kind == BossActionKind::Area ||
                                   action.kind == BossActionKind::Shockwave;
        auto direction = action.direction;
        if (LengthSquared(direction) <= 0.0001f)
            direction = Normalize(Subtract(actors.player.position, boss->motion.position));
        if (action.kind == BossActionKind::Dash)
        {
            if (LengthSquared(action.direction) <= 0.0001f)
            {
                DomainSignalGeometry retarget{};
                retarget.source_id = action.cast_id;
                retarget.start_tick = retarget.end_tick = tick;
                EmitVfx(DomainSignalKind::BossDashRetargeted, boss->motion.position,
                        direction, 1.0f, 1.0f, 0, boss->id.value, retarget);
            }
            EmitVfx(DomainSignalKind::BossDashStarted, boss->motion.position,
                    direction, 1.0f, 0.12f);
            boss->motion.velocity = Multiply(direction, action.speed);
            boss->action.dash_started = tick;
            boss->action.dash_origin = boss->motion.position;
            boss->action.dash_until = tick + Seconds(action.distance / action.speed);
            boss->action.dash_damage = action.damage;
            boss->action.dash_hit = false;
        }
        else if (action.kind == BossActionKind::Volley)
        {
            DomainSignalGeometry geometry{};
            geometry.kind = DomainSignalGeometryKind::Cone;
            geometry.range = rules.boss_common.projectile_range;
            geometry.half_angle_degrees = action.arc_degrees * 0.5f;
            geometry.start_tick = tick;
            geometry.end_tick = tick;
            geometry.source_id = action.cast_id;
            EmitVfx(DomainSignalKind::BossVolleyReleased, boss->motion.position,
                    Rotate(direction, action.angle_offset), 1.0f, 1.0f, 0, 0, geometry);
            for (std::uint32_t index = 0; index < action.projectile_count; ++index)
            {
                const auto angle = action.projectile_count == 1 ? action.angle_offset :
                    -action.arc_degrees * 0.5f +
                    action.arc_degrees * index /
                        static_cast<float>(action.projectile_count - 1) +
                    action.angle_offset;
                {
                    auto shot = FireProjectile(
                            SkillKind::BasicAttack, boss->motion.position,
                             Rotate(direction, angle), static_cast<float>(action.damage),
                             EffectOrigin::Original, action.cast_id, 0, false,
                             kNoSource, kNoSource,
                             static_cast<std::uint8_t>(EnemyTelemetryIndex(*boss)));
                    shot.motion.speed = action.speed;
                    shot.motion.velocity = Multiply(Normalize(shot.motion.velocity), shot.motion.speed);
                    shot.motion.remaining_range = rules.boss_common.projectile_range;
                    shot.motion.radius = rules.boss_common.projectile_collision_radius;
                }
            }
        }
        else if (action.kind == BossActionKind::Area)
        {
            DomainSignalGeometry geometry{};
            geometry.kind = DomainSignalGeometryKind::Circle;
            geometry.radius = action.radius;
            geometry.start_tick = tick;
            geometry.end_tick = tick + Seconds(action.duration);
            geometry.source_id = action.cast_id;
            EmitVfx(DomainSignalKind::BossAreaActivated, action.position, {},
                    action.radius / 2.2f, 0.12f, 0, 0, geometry);
            auto &area = SpawnArea(AreaKind::EnemyDamage, SkillKind::Count, action.position,
                      action.radius,
                      static_cast<float>(action.damage) /
                          std::max(EffectiveAttack(), 1.0f),
                       action.duration, 0.0f, EffectOrigin::Original,
                       action.cast_id, 0, 0.0f, 0.0f, 0.0f, false,
                       kNoSource, kNoSource,
                       static_cast<std::uint8_t>(EnemyTelemetryIndex(*boss)));
            area.interval = std::max<Tick>(1, action.interval);
        }
        else
        {
            DomainSignalGeometry geometry{};
            geometry.kind = DomainSignalGeometryKind::RingGaps;
            geometry.inner_radius = std::max(0.0f, action.distance - action.half_width);
            geometry.outer_radius = action.distance + action.half_width;
            geometry.gap_count = action.safe_gap_count;
            geometry.gap_offset_degrees = static_cast<float>(action.cast_id % 360);
            geometry.gap_half_width_degrees = action.safe_gap_degrees * 0.5f;
            geometry.start_tick = tick;
            geometry.end_tick = tick + Seconds(action.duration);
            geometry.source_id = action.cast_id;
            EmitVfx(DomainSignalKind::BossShockwaveReleased, action.position, {},
                    action.radius / 9.75f, 0.15f, 0, 0, geometry);
            auto &area = SpawnArea(
                AreaKind::EnemyDamage, SkillKind::Count, action.position,
                action.radius,
                static_cast<float>(action.damage) /
                    std::max(EffectiveAttack(), 1.0f),
                action.duration, 0.0f, EffectOrigin::Original,
                action.cast_id, 0, 0.0f, 0.0f, 0.0f, false,
                kNoSource, kNoSource,
                static_cast<std::uint8_t>(EnemyTelemetryIndex(*boss)));
            area.ring_inner_radius = action.distance;
            area.ring_outer_radius = action.radius;
            area.ring_half_width = action.half_width;
            area.safe_gap_count = action.safe_gap_count;
            area.safe_gap_degrees = action.safe_gap_degrees;
            area.interval = std::max<Tick>(1, action.interval);
        }
    }
    combat_state.boss_actions.erase(combat_state.boss_actions.begin(),
                       combat_state.boss_actions.begin() + boss_actions_executed);
    if(combat_state.boss_actions.empty()) combat_state.next_boss_schedule_sequence=0;
    if(combat_state.scheduled_actions_dirty)
    {
        std::ranges::sort(combat_state.scheduled_actions,[](const ScheduledAction &a,const ScheduledAction &b) {
            return a.due!=b.due?a.due<b.due:a.schedule_sequence<b.schedule_sequence;
        });
        combat_state.scheduled_actions_dirty=false;
    }
    std::size_t executed{};
    std::set<std::tuple<std::uint64_t, SkillKind, std::uint8_t>> emitted_fan_casts;
    while (executed < combat_state.scheduled_actions.size() && combat_state.scheduled_actions[executed].due <= tick)
    {
        const auto action = combat_state.scheduled_actions[executed++];
        if (action.kind == ScheduledKind::Projectile)
        {
            auto projectile = FireProjectile(
                action.skill, action.position, action.direction,
                action.damage_coefficient, action.origin, action.cast_id,
                action.upgrade_mask, true,
                action.source_upgrade, action.source_relic);
            const auto rear_fan = action.skill == SkillKind::MultiShot &&
                                  action.origin == EffectOrigin::Derived &&
                                  action.source_upgrade == 3;
            const auto triple_release = action.skill == SkillKind::RetreatShot &&
                                        action.origin == EffectOrigin::Original &&
                                        action.source_upgrade == 0 &&
                                        HasUpgrade(action.upgrade_mask, 1);
            const auto outer_fan = action.skill == SkillKind::MultiShot &&
                                   action.origin == EffectOrigin::Original &&
                                   action.source_upgrade == 6;
            const auto basic_triple = action.skill == SkillKind::BasicAttack &&
                                      action.origin == EffectOrigin::Original &&
                                      HasUpgrade(action.upgrade_mask, 8) &&
                                      action.visual_owner_id == action.cast_id;
            if ((rear_fan || triple_release || outer_fan || basic_triple) &&
                emitted_fan_casts.emplace(action.cast_id, action.skill,
                                          basic_triple ? std::uint8_t{7}
                                                       : action.source_upgrade).second)
            {
                DomainSignalGeometry geometry{};
                geometry.kind = DomainSignalGeometryKind::Cone;
                geometry.range = rules.skills[static_cast<std::size_t>(action.skill)].range;
                if (rear_fan)
                    geometry.half_angle_degrees =
                        std::abs(rules.upgrades.multishot.rear_fan.fan_angle_degrees) * 0.5f;
                else if (triple_release)
                    for (const auto angle :
                         rules.upgrades.retreat_shot.replace_with_three_arrows.angles_degrees)
                        geometry.half_angle_degrees =
                            std::max(geometry.half_angle_degrees, std::abs(angle));
                else if (basic_triple)
                    for (const auto angle :
                         rules.upgrades.basic_attack.post_active_three_arrow.angles_degrees)
                        geometry.half_angle_degrees =
                            std::max(geometry.half_angle_degrees, std::abs(angle));
                else
                {
                    const auto &outer = rules.upgrades.multishot.two_additional_outer_arrows;
                    for (std::uint32_t index = 0; index < outer.additional_projectiles; ++index)
                        geometry.half_angle_degrees =
                            std::max(geometry.half_angle_degrees,
                                     std::abs(outer.outer_angles_degrees[index]));
                }
                geometry.start_tick = tick;
                geometry.end_tick = tick;
                geometry.source_id = projectile.id.value;
                EmitUpgradeVisual(action.skill,
                                  rear_fan ? 4 : triple_release ? 1 : outer_fan ? 7 : 8,
                                  UpgradeVisualStage::Spawn, projectile.motion.position,
                                  Rotate(action.direction, -action.visual_fan_angle),
                                  projectile.combat.cast_id, projectile.id.value, geometry);
            }
            if (action.skill == SkillKind::BasicAttack &&
                action.origin == EffectOrigin::Original)
            {
                if (action.source_upgrade == 0 && !HasUpgrade(action.upgrade_mask, 1))
                    EmitUpgradeVisual(SkillKind::BasicAttack, 1,
                                      UpgradeVisualStage::Spawn, projectile.motion.position,
                                      Normalize(projectile.motion.velocity), projectile.combat.cast_id,
                                      projectile.id.value);
                // The cast already counted this attack; the delayed third arrow is a follow-up,
                // not another cast, so it must not advance the cadence counter again.
                ++actors.player.basic_arrow_sequence;
                if (HasUpgrade(action.upgrade_mask, 4) &&
                    actors.player.basic_arrow_sequence %
                            rules.upgrades.basic_attack.direct_arrow_bleed.direct_arrow_interval ==
                        0)
                {
                    projectile.combat.bleed_stacks = static_cast<std::uint8_t>(
                        rules.upgrades.basic_attack.direct_arrow_bleed.bleed_stacks);
                }
                if (HasUpgrade(action.upgrade_mask, 5) &&
                    actors.player.basic_arrow_sequence %
                            rules.upgrades.basic_attack.direct_arrow_burn.direct_arrow_interval ==
                        0)
                {
                    projectile.combat.burn = true;
                }
            }
            if (action.skill == SkillKind::PiercingShot &&
                action.source_upgrade == 0)
            {
                if (const auto target = NearestEnemy(
                        action.position,
                        rules.skills[static_cast<std::size_t>(SkillKind::PiercingShot)].range))
                {
                    projectile.combat.homing = true;
                    projectile.combat.homing_target = target->id.value;
                }
                if (action.origin == EffectOrigin::Derived)
                    EmitUpgradeVisual(SkillKind::PiercingShot, 1,
                                      UpgradeVisualStage::Spawn,
                                      projectile.motion.position,
                                      Normalize(projectile.motion.velocity),
                                      projectile.combat.cast_id, projectile.id.value);
            }
            if (action.skill == SkillKind::RicochetArrow &&
                action.origin == EffectOrigin::Original)
            {
                projectile.combat.homing = true;
                if (const auto target = NearestEnemy(
                        action.position,
                        rules.skills[static_cast<std::size_t>(SkillKind::RicochetArrow)].initial_range))
                    projectile.combat.homing_target = target->id.value;
            }
        }
        else if (action.kind == ScheduledKind::Volley)
        {
            if (action.skill == SkillKind::MultiShot &&
                action.origin == EffectOrigin::Original)
            {
                const auto &skill_rules = rules.skills[static_cast<std::size_t>(
                    SkillKind::MultiShot)];
                auto effective_half_angle = std::abs(skill_rules.fan_angle_degrees) * 0.5f;
                if (HasUpgrade(action.upgrade_mask, 7))
                {
                    const auto &outer = rules.upgrades.multishot.two_additional_outer_arrows;
                    for (std::uint32_t index = 0; index < outer.additional_projectiles; ++index)
                        effective_half_angle = std::max(
                            effective_half_angle, std::abs(outer.outer_angles_degrees[index]));
                }
                DomainSignalGeometry geometry{};
                geometry.kind = DomainSignalGeometryKind::Cone;
                geometry.range = skill_rules.range;
                geometry.half_angle_degrees = effective_half_angle;
                geometry.start_tick = tick;
                geometry.end_tick = tick;
                geometry.source_id = action.cast_id;
                EmitSignal(DomainSignalKind::ArrowReleased, action.position,
                           static_cast<std::uint8_t>(action.skill));
                EmitVfx(DomainSignalKind::MultiShotCast, action.position,
                        action.direction, 1.0f, 1.1f, 0, 0, geometry);
            }
            const auto fan_angle =
                action.skill != SkillKind::MultiShot ? 0.0f
                : action.origin == EffectOrigin::Derived && action.source_upgrade == 0
                    ? rules.upgrades.multishot.delayed_second_fan.fan_angle_degrees
                    : rules.skills[static_cast<std::size_t>(SkillKind::MultiShot)].fan_angle_degrees;
            const auto fan_step = action.projectile_count > 1
                                       ? fan_angle /
                                             static_cast<float>(action.projectile_count - 1)
                                       : 0.0f;
            std::uint64_t visual_owner_id{};
            bool spawned_projectile{};
            for (std::uint32_t index = 0; index < action.projectile_count; ++index)
            {
                {
                    auto projectile = FireProjectile(
                            action.skill, action.position,
                            Rotate(action.direction,
                                   -fan_angle * 0.5f + fan_step * index),
                            action.damage_coefficient, action.origin, action.cast_id,
                            action.upgrade_mask, true, action.source_upgrade,
                            action.source_relic);
                    if (!spawned_projectile)
                    {
                        visual_owner_id = projectile.id.value;
                        spawned_projectile = true;
                    }
                }
            }
            if (spawned_projectile && action.skill == SkillKind::MultiShot &&
                action.origin == EffectOrigin::Derived && action.source_upgrade == 0)
            {
                const auto &skill_rules = rules.skills[static_cast<std::size_t>(
                    SkillKind::MultiShot)];
                const auto &second_fan = rules.upgrades.multishot.delayed_second_fan;
                DomainSignalGeometry geometry{};
                geometry.kind = DomainSignalGeometryKind::Cone;
                geometry.range = skill_rules.range;
                geometry.half_angle_degrees = std::abs(second_fan.fan_angle_degrees) * 0.5f;
                geometry.start_tick = tick;
                geometry.end_tick = tick;
                geometry.source_id = visual_owner_id;
                EmitUpgradeVisual(SkillKind::MultiShot, 1, UpgradeVisualStage::Spawn,
                                  action.position, action.direction, action.cast_id,
                                  visual_owner_id, geometry);
            }
        }
        else if (action.kind == ScheduledKind::Explosion)
        {
            RecordUpgradeEffect(action.skill, action.source_upgrade,
                                UpgradeEffectMetric::ExplosionsCreated);
            QueueAreaDamage(action.position, action.radius,
                       RoundFinalDamage(EffectiveAttack() * action.damage_coefficient, rules),
                       action.skill, action.origin, action.cast_id, 0, false, 0.0f, 0,
                       action.source_upgrade, action.source_relic);
            if (action.skill == SkillKind::ExplosiveArrow && action.source_upgrade == 0)
                EmitVfx(DomainSignalKind::ExplosiveArrowSecondary,
                        action.position, {}, action.radius / 3.0f, 0.15f, 0, 0, ExplosionGeometry(action.radius));
            else
                EmitVfx(DomainSignalKind::SmallExplosion,
                        action.position, {}, action.radius, 0.15f, 0, 0, ExplosionGeometry(action.radius));
            if (action.skill == SkillKind::ExplosiveArrow && action.source_upgrade <= 1)
            {
                auto &signal = combat_state.domain_signals.back();
                signal.upgrade_skill = static_cast<std::uint8_t>(action.skill);
                signal.upgrade_index = action.source_upgrade; signal.upgrade_stage = UpgradeVisualStage::Resolve;
                signal.upgrade_cast_id = action.cast_id;
                signal.upgrade_owner_id = action.visual_owner_id != 0 ? action.visual_owner_id : signal.sequence;
                signal.geometry.source_id = signal.upgrade_owner_id;
                signal.geometry.start_tick = signal.geometry.end_tick = tick;
            }
        }
        else
        {
            auto &area = SpawnArea(AreaKind::Damage, action.skill, action.position,
                                   action.radius, action.damage_coefficient,
                                   action.duration, 0.0f, action.origin,
                                   action.cast_id, action.upgrade_mask,
                                   0.0f, 0.0f, 0.0f, false,
                                   action.source_upgrade, action.source_relic);
            if (action.skill == SkillKind::ArrowRain)
                area.interval = rules.skills[static_cast<std::size_t>(
                    SkillKind::ArrowRain)].tick_interval_ticks;
            else if (action.skill == SkillKind::ExplosiveArrow &&
                     action.source_upgrade == 3)
                area.interval = rules.upgrades.explosive_arrow
                                     .explosion_leaves_burning_area.tick_interval_ticks;
            else if (action.skill == SkillKind::Trap && action.source_upgrade == 4)
                area.interval = rules.upgrades.trap.trigger_burn_and_fire_area
                                     .tick_interval_ticks;
        }
    }
    combat_state.scheduled_actions.erase(combat_state.scheduled_actions.begin(), combat_state.scheduled_actions.begin() + executed);
    if(combat_state.scheduled_actions.empty()) combat_state.next_scheduled_sequence=0;
}

void GameSimulation::SimulationWorld::CancelPendingBasicAttack()
{
    if (actors.player.basic_attack_cast_id == 0 ||
        tick >= actors.player.basic_attack_release_tick)
        return;
    const auto basic_cast = actors.player.basic_attack_cast_id;
    std::erase_if(combat_state.scheduled_actions, [basic_cast](const auto &action) {
        return action.cast_id == basic_cast;
    });
    if (combat_state.scheduled_actions.empty())
        combat_state.next_scheduled_sequence = 0;
    actors.player.basic_attack_cast_id = 0;
    actors.player.basic_attack_release_tick = 0;
    actors.player.basic_attack_animation_until = tick;
    actors.player.next_basic_attack = tick;
    --actors.player.basic_sequence;
}

void GameSimulation::SimulationWorld::CancelChargedShot(bool released) noexcept
{
    if (actors.player.charging)
    {
        EmitSignal(DomainSignalKind::ChargedShotEnded, actors.player.position,
                   static_cast<std::uint8_t>(SkillKind::ChargedShot));
        if (!released)
        {
            DomainSignalGeometry attachment{};
            attachment.kind = DomainSignalGeometryKind::EntityAttachment;
            attachment.radius = rules.stats.player_collision_radius;
            attachment.source_id = kPlayerRenderId;
            attachment.start_tick = actors.player.charge_start;
            attachment.end_tick = tick;
            EmitVfx(DomainSignalKind::ChargedShotCancelled, actors.player.position,
                    actors.player.aim, 1.0f, 1.05f,
                    static_cast<std::uint8_t>(SkillKind::ChargedShot),
                    kPlayerRenderId, attachment);
        }
    }
    actors.player.charging = false;
    actors.player.charging_skill = SkillKind::Count;
    actors.player.charging_slot = 0xFF;
    actors.player.charge_cast_id = 0;
}

} // namespace hs
