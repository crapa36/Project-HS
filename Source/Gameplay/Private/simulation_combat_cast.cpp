#include "simulation_combat_helpers.hpp"

#include <algorithm>
#include <span>

namespace hs
{

using namespace gameplay_detail;

namespace
{

template <typename Action>
void SortByDueTick(std::vector<Action> &actions, bool &dirty)
{
    if (!dirty) return;
    std::ranges::sort(actions, [](const Action &a, const Action &b) {
        return a.due != b.due ? a.due < b.due : a.schedule_sequence < b.schedule_sequence;
    });
    dirty = false;
}

float WidestAngle(std::span<const float> angles) noexcept
{
    float widest{};
    for (const auto angle : angles) widest = std::max(widest, std::abs(angle));
    return widest;
}

float FanHalfAngle(const UpgradeRules &upgrades, UpgradeRef fan) noexcept
{
    if (fan == BasicAttackUpgrade::PostActiveThreeArrow)
        return WidestAngle(upgrades.basic_attack.post_active_three_arrow.angles_degrees);
    if (fan == RetreatShotUpgrade::ReplaceWithThreeArrows)
        return WidestAngle(upgrades.retreat_shot.replace_with_three_arrows.angles_degrees);
    if (fan == MultiShotUpgrade::RearFan)
        return std::abs(upgrades.multishot.rear_fan.fan_angle_degrees) * 0.5f;
    const auto &outer = upgrades.multishot.two_additional_outer_arrows;
    return WidestAngle(std::span(outer.outer_angles_degrees).first(outer.additional_projectiles));
}

DomainSignalGeometry FanGeometry(float range, float half_angle, Tick tick, std::uint64_t source_id) noexcept
{
    DomainSignalGeometry geometry{};
    geometry.kind = DomainSignalGeometryKind::Cone;
    geometry.range = range;
    geometry.half_angle_degrees = half_angle;
    geometry.start_tick = geometry.end_tick = tick;
    geometry.source_id = source_id;
    return geometry;
}

}

void GameSimulation::SimulationWorld::CastBasicAttack()
{
    if (!current_input.held.basic_attack_held || actors.player.charging ||
        actors.player.active_cast_tick > tick || tick < actors.player.next_basic_attack)
    {
        return;
    }
    const auto &definition = Skill(SkillKind::BasicAttack);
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
    ScheduledAction arrow{.due = tick + release_ticks,
                          .kind = ScheduledKind::Projectile,
                          .source = EffectSource::Cast(SkillKind::BasicAttack, cast_id),
                          .upgrade_mask = mask,
                          .position = actors.player.position,
                          .direction = actors.player.aim,
                          .damage_coefficient = definition.damage_coefficient};
    if (HasUpgrade(mask, BasicAttackUpgrade::PostActiveThreeArrow) &&
        tick <= actors.player.active_basic_empower_until)
    {
        const auto &post_active = upgrades.post_active_three_arrow;
        for (std::uint32_t index = 0; index < post_active.projectile_count; ++index)
        {
            const auto angle = post_active.angles_degrees[index];
            auto empowered = arrow;
            if (angle != 0.0f)
                empowered.source = arrow.source.WithUpgrade(BasicAttackUpgrade::PostActiveThreeArrow);
            empowered.damage_coefficient = post_active.damage_multiplier_per_arrow;
            ScheduleFanArrow(empowered, BasicAttackUpgrade::PostActiveThreeArrow, index,
                             actors.player.aim, angle);
        }
        actors.player.active_basic_empower_until = 0;
    }
    else
    {
        ScheduleAction(arrow);
    }
    const auto &third_attack = upgrades.third_attack_delayed;
    if (HasUpgrade(mask, BasicAttackUpgrade::ThirdAttackDelayed) &&
        actors.player.basic_sequence % third_attack.cadence_interval == 0)
    {
        auto delayed = arrow;
        delayed.due += third_attack.delay_ticks;
        delayed.source = arrow.source.WithUpgrade(BasicAttackUpgrade::ThirdAttackDelayed);
        delayed.upgrade_mask &= ~UpgradeRef(BasicAttackUpgrade::ThirdAttackDelayed).Bit();
        delayed.damage_coefficient = third_attack.damage_multiplier;
        ScheduleAction(delayed);
    }
    DispatchBasicAttackRules(release_ticks, cast_id);
}

bool GameSimulation::SimulationWorld::CastSkill(SkillKind skill)
{
    const auto skill_index = static_cast<std::size_t>(skill);
    const auto cooldown_index = skill_index - 1;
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
    actors.player.facing = actors.player.aim;
    const auto marker = skill == SkillKind::RetreatShot ? kRetreatArrowReleaseTicks : kSkillArrowReleaseTicks;
    auto source = EffectSource::Cast(skill, cast_id);
    source.power = AdvanceSkillLinks(skill);
    LaunchSkill({.source = source,
                 .upgrades = actors.player.upgrades[skill_index],
                 .release_tick = tick + AnimationMarkerTicks(marker, recovery_ticks[skill_index]),
                 .origin = actors.player.position});
    CompleteActiveSkill(skill, cooldown_index, cast_id);
    return true;
}

Float2 GameSimulation::SimulationWorld::SkillTarget(SkillKind skill, Float2 origin) const noexcept
{
    const auto delta = Float2{current_input.held.aim_world.x - origin.x,
                              current_input.held.aim_world.z - origin.y};
    return Add(origin, Multiply(Normalize(delta, actors.player.aim),
                                std::min(Length(delta), Skill(skill).range)));
}

void GameSimulation::SimulationWorld::LaunchSkill(const SkillCast &cast)
{
    const auto skill = cast.source.skill;
    FindOrCreateCastRuntime(cast.source.cast_id, skill).upgrade_mask = cast.upgrades;
    switch (Skill(skill).handler)
    {
    case AbilityHandlerId::PiercingProjectile: CastPiercingShot(cast); break;
    case AbilityHandlerId::UniformFanProjectiles: CastMultiShot(cast); break;
    case AbilityHandlerId::HoldReleaseLinearCharge: LaunchChargedShot(cast, 1.0f); break;
    case AbilityHandlerId::ProjectileToAreaExplosion:
    case AbilityHandlerId::NearestUnhitTargetRicochet: ScheduleSkillProjectile(cast); break;
    case AbilityHandlerId::TargetedPeriodicArea: CastArrowRain(cast); break;
    case AbilityHandlerId::ForwardRollLeaveTrap: CastTrap(cast); break;
    case AbilityHandlerId::ForcedRetreatAndProjectile: CastRetreatShot(cast); break;
    case AbilityHandlerId::BasicProjectileCadence: break;
    }
}

void GameSimulation::SimulationWorld::QueueCastEcho(SkillKind skill, RelicKind relic, Float2 position,
                                                    float power)
{
    combat_state.cast_echoes.push_back({skill, relic, position, power});
}

void GameSimulation::SimulationWorld::ExecuteCastEchoes()
{
    for (const auto &echo : combat_state.cast_echoes)
        LaunchSkill({.source = EffectSource::Echo(echo.skill, echo.relic, echo.power,
                                                  TakeSimulationIdentity(next_cast_id)),
                     .upgrades = actors.player.upgrades[static_cast<std::size_t>(echo.skill)],
                     .release_tick = tick,
                     .origin = echo.position});
    combat_state.cast_echoes.clear();
}

void GameSimulation::SimulationWorld::ScheduleSkillProjectile(const SkillCast &cast)
{
    ScheduleAction({.due = cast.release_tick,
                    .kind = ScheduledKind::Projectile,
                    .source = cast.source,
                    .upgrade_mask = cast.upgrades,
                    .position = cast.origin,
                    .direction = actors.player.aim,
                    .damage_coefficient = Skill(cast.source.skill).damage_coefficient});
}

void GameSimulation::SimulationWorld::CastPiercingShot(const SkillCast &cast)
{
    const auto &upgrades = rules.upgrades.piercing_shot;
    ScheduleSkillProjectile(cast);
    if (HasUpgrade(cast.upgrades, PiercingShotUpgrade::DelayedFollowup))
    {
        const auto &followup = upgrades.delayed_followup;
        ScheduleAction({.due = cast.release_tick + followup.delay_ticks,
                        .kind = ScheduledKind::Projectile,
                        .source = cast.source.Child(PiercingShotUpgrade::DelayedFollowup),
                        .position = cast.origin,
                        .direction = actors.player.aim,
                        .damage_coefficient = followup.damage_multiplier});
    }
    if (HasUpgrade(cast.upgrades, PiercingShotUpgrade::DamagingSlowTrail))
    {
        const auto &trail = upgrades.damaging_slow_trail;
        const auto half_length = Skill(SkillKind::PiercingShot).range * 0.5f;
        SpawnArea({.kind = AreaKind::Damage,
                   .source = cast.source.Child(PiercingShotUpgrade::DamagingSlowTrail),
                   .position = Add(cast.origin, Multiply(actors.player.aim, half_length)),
                   .direction = actors.player.aim,
                   .radius = trail.width * 0.5f,
                   .half_length = half_length,
                   .damage = EffectDamage(cast.source, trail.damage_multiplier_per_tick),
                   .on_hit = {.slow_reduction = trail.slow_fraction,
                              .slow_duration = trail.slow_duration_ticks},
                   .duration = trail.duration_ticks,
                   .interval = trail.tick_interval_ticks});
    }
}

void GameSimulation::SimulationWorld::CastMultiShot(const SkillCast &cast)
{
    const auto &definition = Skill(SkillKind::MultiShot);
    const auto &upgrades = rules.upgrades.multishot;
    const auto derived_upgrades = InheritedUpgrades(cast.source.Child(MultiShotUpgrade::RearFan), cast.upgrades);
    ScheduleAction({.due = cast.release_tick,
                    .kind = ScheduledKind::Volley,
                    .source = cast.source,
                    .upgrade_mask = cast.upgrades,
                    .position = cast.origin,
                    .direction = actors.player.aim,
                    .damage_coefficient = definition.damage_coefficient,
                    .projectile_count = definition.projectile_count});
    if (HasUpgrade(cast.upgrades, MultiShotUpgrade::DelayedSecondFan))
    {
        const auto &second_fan = upgrades.delayed_second_fan;
        ScheduleAction({.due = cast.release_tick + second_fan.delay_ticks,
                        .kind = ScheduledKind::Volley,
                        .source = cast.source.Child(MultiShotUpgrade::DelayedSecondFan),
                        .upgrade_mask = derived_upgrades,
                        .position = cast.origin,
                        .direction = actors.player.aim,
                        .damage_coefficient = second_fan.damage_multiplier_per_arrow,
                        .projectile_count = static_cast<std::uint8_t>(second_fan.projectile_count)});
    }
    if (HasUpgrade(cast.upgrades, MultiShotUpgrade::RearFan))
    {
        const auto &rear_fan = upgrades.rear_fan;
        const auto step = rear_fan.projectile_count > 1
                              ? rear_fan.fan_angle_degrees /
                                    static_cast<float>(rear_fan.projectile_count - 1)
                              : 0.0f;
        ScheduledAction arrow{.due = cast.release_tick,
                              .kind = ScheduledKind::Projectile,
                              .source = cast.source.Child(MultiShotUpgrade::RearFan),
                              .upgrade_mask = derived_upgrades,
                              .position = cast.origin,
                              .damage_coefficient = rear_fan.damage_multiplier};
        for (std::uint32_t index = 0; index < rear_fan.projectile_count; ++index)
            ScheduleFanArrow(arrow, MultiShotUpgrade::RearFan, index, Multiply(actors.player.aim, -1.0f),
                             -rear_fan.fan_angle_degrees * 0.5f + step * static_cast<float>(index));
    }
    if (HasUpgrade(cast.upgrades, MultiShotUpgrade::TwoAdditionalOuterArrows))
    {
        const auto &outer = upgrades.two_additional_outer_arrows;
        ScheduledAction arrow{.due = cast.release_tick,
                              .kind = ScheduledKind::Projectile,
                              .source = cast.source
                                            .WithUpgrade(MultiShotUpgrade::TwoAdditionalOuterArrows),
                              .upgrade_mask = cast.upgrades,
                              .position = cast.origin,
                              .damage_coefficient = outer.damage_multiplier};
        for (std::uint32_t index = 0; index < outer.additional_projectiles; ++index)
            ScheduleFanArrow(arrow, MultiShotUpgrade::TwoAdditionalOuterArrows, index, actors.player.aim,
                             outer.outer_angles_degrees[index]);
    }
}

void GameSimulation::SimulationWorld::ScheduleFanArrow(ScheduledAction arrow, UpgradeRef fan,
                                                       std::uint32_t index, Float2 forward, float angle)
{
    arrow.direction = Rotate(forward, angle);
    arrow.visual.fan_angle = angle;
    if (index == 0) arrow.visual.leads_fan = fan;
    ScheduleAction(arrow);
}

void GameSimulation::SimulationWorld::CastArrowRain(const SkillCast &cast)
{
    const auto target = SkillTarget(SkillKind::ArrowRain, cast.origin);
    const auto &definition = Skill(SkillKind::ArrowRain);
    const auto &upgrades = rules.upgrades.arrow_rain;
    StatusPayload on_hit{};
    if (HasUpgrade(cast.upgrades, ArrowRainUpgrade::AreaSlow))
    {
        on_hit.slow_reduction = upgrades.area_slow.slow_fraction;
        on_hit.slow_duration = upgrades.area_slow.slow_duration_ticks;
    }
    SpawnArea({.kind = AreaKind::Damage,
               .source = cast.source,
               .upgrade_mask = cast.upgrades,
               .position = target,
               .radius = definition.area_radius,
               .damage = EffectDamage(cast.source, definition.damage_coefficient),
               .on_hit = on_hit,
               .activation_delay = definition.activation_delay_ticks,
               .duration = HasUpgrade(cast.upgrades, ArrowRainUpgrade::ExtendAreaAndLeaveSlow)
                               ? upgrades.extend_area_and_leave_slow.area_duration_ticks
                               : definition.duration_ticks,
               .interval = definition.tick_interval_ticks});
    EmitVfx(DomainSignalKind::ArrowRainCast, target, actors.player.aim, 1.0f, 0.1f);
    if (HasUpgrade(cast.upgrades, ArrowRainUpgrade::DelayedForwardSecondaryArea))
    {
        const auto &secondary = upgrades.delayed_forward_secondary_area;
        ScheduleAction({.due = tick + secondary.delay_ticks,
                        .kind = ScheduledKind::Area,
                        .source = cast.source.Child(ArrowRainUpgrade::DelayedForwardSecondaryArea),
                        .position = Add(target, Multiply(actors.player.aim, secondary.forward_offset)),
                        .direction = actors.player.aim,
                        .damage_coefficient = secondary.damage_multiplier_per_tick,
                        .radius = secondary.radius,
                        .duration = static_cast<float>(secondary.duration_ticks) / 60.0f});
    }
}

void GameSimulation::SimulationWorld::CastTrap(const SkillCast &cast)
{
    const auto &definition = Skill(SkillKind::Trap);
    AreaSpec trap{.kind = AreaKind::Trap,
                  .source = cast.source,
                  .upgrade_mask = cast.upgrades,
                  .position = cast.origin,
                  .radius = definition.detection_radius,
                  .effect_radius = definition.area_radius,
                  .damage = EffectDamage(cast.source, definition.damage_coefficient),
                  .on_hit = {.slow_reduction = definition.slow_fraction,
                             .slow_duration = definition.slow_duration_ticks},
                  .activation_delay = definition.activation_delay_ticks,
                  .duration = definition.active_duration_ticks};
    if (HasUpgrade(cast.upgrades, TrapUpgrade::RollPathTraps))
    {
        const auto &roll = rules.upgrades.trap.roll_path_traps;
        trap.source = trap.source.WithUpgrade(TrapUpgrade::RollPathTraps);
        trap.damage = EffectDamage(cast.source, roll.damage_multiplier_per_trap);
        for (std::uint32_t index = 0; index < roll.trap_count; ++index)
        {
            trap.position = Add(cast.origin, Multiply(actors.player.aim, roll.spacing * static_cast<float>(index)));
            const auto &area = SpawnArea(trap);
            if (index == 0)
            {
                EmitVfx(DomainSignalKind::TrapCast, area.position, actors.player.aim, 0.8f, 1.05f);
                BindUpgradeVisual(combat_state.domain_signals.back(), TrapUpgrade::RollPathTraps,
                                  UpgradeVisualStage::Spawn, cast.source.cast_id, area.id.value);
            }
            else
            {
                EmitUpgradeVisual(TrapUpgrade::RollPathTraps, UpgradeVisualStage::Spawn,
                                  area.position, actors.player.aim, cast.source.cast_id, area.id.value);
                combat_state.domain_signals.back().scale = 0.8f;
            }
        }
    }
    else
    {
        SpawnArea(trap);
        EmitVfx(DomainSignalKind::TrapCast, cast.origin);
    }
    if (cast.IsEcho()) return;
    BeginForcedMove(SkillKind::Trap, cast, definition.forward_roll_distance,
                    definition.forward_roll_duration_ticks);
}

void GameSimulation::SimulationWorld::CastRetreatShot(const SkillCast &cast)
{
    const auto &definition = Skill(SkillKind::RetreatShot);
    const auto &upgrades = rules.upgrades.retreat_shot;
    if (!cast.IsEcho())
        EmitVfx(DomainSignalKind::RetreatMoved, cast.origin, Multiply(actors.player.aim, -1.0f), 1.0f, 0.1f);
    if (HasUpgrade(cast.upgrades, RetreatShotUpgrade::ReplaceWithThreeArrows))
    {
        const auto &fan = upgrades.replace_with_three_arrows;
        ScheduledAction arrow{.due = cast.release_tick,
                              .kind = ScheduledKind::Projectile,
                              .source = cast.source
                                            .WithUpgrade(RetreatShotUpgrade::ReplaceWithThreeArrows),
                              .upgrade_mask = cast.upgrades,
                              .position = cast.origin,
                              .damage_coefficient = fan.damage_multiplier_per_arrow};
        for (std::uint32_t index = 0; index < fan.projectile_count; ++index)
            ScheduleFanArrow(arrow, RetreatShotUpgrade::ReplaceWithThreeArrows, index, actors.player.aim,
                             fan.angles_degrees[index]);
    }
    else
    {
        ScheduleSkillProjectile(cast);
    }
    if (HasUpgrade(cast.upgrades, RetreatShotUpgrade::SmallTrapAtStart))
    {
        const auto &small_trap = upgrades.small_trap_at_start;
        SpawnArea({.kind = AreaKind::Trap,
                   .source = cast.source.Child(RetreatShotUpgrade::SmallTrapAtStart),
                   .position = cast.origin,
                   .radius = small_trap.detection_radius,
                   .effect_radius = small_trap.explosion_radius,
                   .damage = EffectDamage(cast.source, small_trap.damage_multiplier),
                   .activation_delay = small_trap.activation_delay_ticks,
                   .duration = small_trap.active_duration_ticks});
    }
    if (cast.IsEcho()) return;
    BeginForcedMove(SkillKind::RetreatShot, cast, -definition.forced_move_distance,
                    definition.forced_move_duration_ticks);
    if (HasUpgrade(cast.upgrades, RetreatShotUpgrade::SlowTrail))
    {
        const auto &slow = upgrades.slow_trail;
        SpawnArea({.kind = AreaKind::Slow,
                   .source = cast.source.Child(RetreatShotUpgrade::SlowTrail),
                   .position = Add(cast.origin,
                                   Multiply(actors.player.retreat_velocity,
                                            static_cast<float>(definition.forced_move_duration_ticks) *
                                                kTickSeconds * 0.5f)),
                   .direction = Normalize(actors.player.retreat_velocity),
                   .radius = slow.radius,
                   .half_length = definition.forced_move_distance * 0.5f,
                   .on_hit = {.slow_reduction = slow.slow_fraction,
                              .slow_duration = slow.slow_duration_ticks},
                   .duration = slow.duration_ticks});
    }
    if (HasUpgrade(cast.upgrades, RetreatShotUpgrade::NextOtherActiveCooldownRefund))
    {
        actors.player.next_active_refund_until =
            tick + upgrades.next_other_active_cooldown_refund.activation_window_ticks;
        actors.player.next_active_refund_source = SkillKind::RetreatShot;
    }
    if (HasUpgrade(cast.upgrades, RetreatShotUpgrade::DelayedSecondRetreatAndArrow))
    {
        actors.player.retreat_followup_tick =
            tick + upgrades.delayed_second_retreat_and_arrow.delay_after_first_move_ticks;
        actors.player.retreat_followup_direction = actors.player.aim;
    }
}

void GameSimulation::SimulationWorld::BeginForcedMove(SkillKind skill, const SkillCast &cast,
                                                      float forward_distance, Tick duration)
{
    auto &player = actors.player;
    player.retreat_until = tick + duration + 1;
    player.retreat_velocity = Multiply(
        player.aim, forward_distance / (static_cast<float>(duration) * kTickSeconds));
    player.retreat_followup_cast = cast.source.cast_id;
    player.retreat_power = cast.source.power;
    player.retreat_upgrade_mask = cast.upgrades;
    player.retreat_landing_pending = true;
    player.forced_move_skill = skill;
}

void GameSimulation::SimulationWorld::CompleteActiveSkill(SkillKind skill, std::size_t cooldown_index, std::uint64_t cast_id)
{
    actors.player.active_basic_empower_until =
        tick + rules.upgrades.basic_attack.post_active_three_arrow.activation_window_ticks;
    if (actors.player.next_active_refund_until >= tick &&
        actors.player.next_active_refund_source != SkillKind::Count &&
        actors.player.next_active_refund_source != skill)
    {
        const auto saved = RefundCooldownFraction(
            actors.player.cooldowns[cooldown_index],
            rules.upgrades.retreat_shot.next_other_active_cooldown_refund.cooldown_refund_fraction);
        RecordUpgradeEffect(RetreatShotUpgrade::NextOtherActiveCooldownRefund,
                            UpgradeEffectMetric::CooldownTicksSaved, saved);
        if (saved > 0)
            EmitUpgradeVisual(RetreatShotUpgrade::NextOtherActiveCooldownRefund,
                              UpgradeVisualStage::Resolve, actors.player.position,
                              actors.player.aim, cast_id, kPlayerRenderId);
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
    if (Skill(skill).handler ==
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
            actors.player.upgrades[static_cast<std::size_t>(skill)], ChargedShotUpgrade::FasterCharge)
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
    const auto maximum = HasUpgrade(mask, ChargedShotUpgrade::ExtendedFullChargeExplosion)
        ? rules.upgrades.charged_shot.extended_full_charge_explosion.maximum_charge_time_ticks
        : Skill(SkillKind::ChargedShot).maximum_charge_time_ticks;
    const auto unaccelerated = std::min(tick - actors.player.charge_start, maximum);
    const auto elapsed = HasUpgrade(mask, ChargedShotUpgrade::FasterCharge)
        ? std::min(maximum, static_cast<Tick>(
              unaccelerated / rules.upgrades.charged_shot.faster_charge.charge_time_multiplier))
        : unaccelerated;
    return {maximum, unaccelerated, elapsed};
}

void GameSimulation::SimulationWorld::ReleaseChargedShot()
{
    const auto mask = actors.player.upgrades[static_cast<std::size_t>(SkillKind::ChargedShot)];
    const auto charge = ChargeTicks();
    if (HasUpgrade(mask, ChargedShotUpgrade::FasterCharge))
    {
        RecordUpgradeEffect(ChargedShotUpgrade::FasterCharge,
                            UpgradeEffectMetric::ChargeTicksSaved,
                            charge.elapsed - charge.unaccelerated);
    }
    const auto ratio = static_cast<float>(charge.elapsed) / static_cast<float>(charge.maximum);
    const auto cast_id = actors.player.charge_cast_id != 0
        ? actors.player.charge_cast_id : TakeSimulationIdentity(next_cast_id);
    actors.player.facing = actors.player.aim;
    auto source = EffectSource::Cast(SkillKind::ChargedShot, cast_id);
    source.power = AdvanceSkillLinks(SkillKind::ChargedShot);
    LaunchChargedShot({.source = source, .upgrades = mask, .release_tick = tick, .origin = actors.player.position},
                      ratio);
    StartSkillCooldown(SkillKind::ChargedShot);
    actors.player.active_animation_start = tick;
    actors.player.basic_attack_animation_until = tick;
    actors.player.active_cast_tick = tick + 9;
    actors.player.active_animation_until = actors.player.active_cast_tick + kAnimationBlendOutTicks;
    CancelChargedShot(true);
    CompleteActiveSkill(SkillKind::ChargedShot, static_cast<std::size_t>(SkillKind::ChargedShot) - 1, cast_id);
}

void GameSimulation::SimulationWorld::LaunchChargedShot(const SkillCast &cast, float ratio)
{
    const auto &definition = Skill(SkillKind::ChargedShot);
    const auto &upgrades = rules.upgrades.charged_shot;
    const auto mask = cast.upgrades;
    const auto minimum = HasUpgrade(mask, ChargedShotUpgrade::IncreaseMinimumChargeDamage)
                             ? upgrades.increase_minimum_charge_damage.minimum_damage_multiplier
                             : definition.minimum_damage_multiplier;
    const auto maximum = HasUpgrade(mask, ChargedShotUpgrade::ExtendedFullChargeExplosion)
                             ? upgrades.extended_full_charge_explosion.maximum_damage_multiplier
                             : definition.maximum_damage_multiplier;
    const auto coefficient = std::lerp(minimum, maximum, ratio);
    auto &runtime = FindOrCreateCastRuntime(cast.source.cast_id, SkillKind::ChargedShot);
    runtime.upgrade_mask = mask;
    runtime.full_charge = ratio >= 0.999f;
    auto projectile = FireProjectile({.source = cast.source,
                                      .upgrade_mask = mask,
                                      .position = cast.origin,
                                      .direction = actors.player.aim,
                                      .damage = EffectDamage(cast.source, coefficient)});
    projectile.motion.remaining_range = std::lerp(
        definition.minimum_range, definition.maximum_range,
        ratio);
    projectile.motion.radius = std::lerp(definition.minimum_collision_radius,
                                   definition.maximum_collision_radius, ratio);
    if (HasUpgrade(mask, ChargedShotUpgrade::AdditionalPierce))
    {
        projectile.combat.pierce_remaining +=
            static_cast<std::uint16_t>(upgrades.additional_pierce.additional_pierce);
    }
    if (HasUpgrade(mask, ChargedShotUpgrade::ChargeBleedFullChargeRupture))
    {
        projectile.combat.bleed_stacks = static_cast<std::uint8_t>(
            upgrades.charge_bleed_full_charge_rupture.bleed_stacks);
    }
    if (HasUpgrade(mask, ChargedShotUpgrade::ExtendedFullChargeExplosion) && runtime.full_charge)
    {
        projectile.combat.explosion_radius = upgrades.extended_full_charge_explosion.explosion_radius;
        projectile.combat.explosion_damage = EffectDamage(
            cast.source, upgrades.extended_full_charge_explosion.full_charge_end_explosion_damage_multiplier);
        projectile.combat.explosion_source_upgrade =
            UpgradeRef(ChargedShotUpgrade::ExtendedFullChargeExplosion).index;
    }
    projectile.combat.full_charge = runtime.full_charge;
    projectile.combat.charge_ratio = ratio;
}

void GameSimulation::SimulationWorld::CastAttackPhase()
{
    ReleaseDeferredExplosions();
    CastBasicAttack();
    ExecuteBossActions();
    ExecuteCastEchoes();
    ExecuteScheduledActions();
}

void GameSimulation::SimulationWorld::ExecuteBossActions()
{
    auto &actions = combat_state.boss_actions;
    SortByDueTick(actions, combat_state.boss_actions_dirty);
    std::size_t executed{};
    while (executed < actions.size() && actions[executed].due <= tick)
    {
        const auto action = actions[executed++];
        if (const auto boss = FindEnemy(action.boss_id); boss && !boss->life.dead)
            ExecuteBossAction(action, *boss);
    }
    actions.erase(actions.begin(), actions.begin() + executed);
    if (actions.empty()) combat_state.next_boss_schedule_sequence = 0;
}

void GameSimulation::SimulationWorld::ExecuteBossAction(const BossAction &action, EnemyRow boss)
{
    boss.action.attack_cast_id = action.cast_id;
    boss.action.boss_action_started = action.animation_started;
    boss.action.boss_action_until = action.due;
    boss.action.boss_action_recoil = action.kind == BossActionKind::Area ||
                                     action.kind == BossActionKind::Shockwave;
    const auto retargeted = LengthSquared(action.direction) <= 0.0001f;
    const auto direction = retargeted
        ? Normalize(Subtract(actors.player.position, boss.motion.position)) : action.direction;
    DomainSignalGeometry geometry{};
    geometry.source_id = action.cast_id;
    geometry.start_tick = geometry.end_tick = tick;
    AreaSpec area{.kind = AreaKind::EnemyDamage,
                  .source = EnemyAttackSource(boss),
                  .position = action.position,
                  .radius = action.radius,
                  .damage = action.damage,
                  .duration = Seconds(action.duration),
                  .interval = std::max<Tick>(1, action.interval)};
    switch (action.kind)
    {
    case BossActionKind::Dash:
        if (retargeted)
            EmitVfx(DomainSignalKind::BossDashRetargeted, boss.motion.position,
                    direction, 1.0f, 1.0f, 0, boss.id.value, geometry);
        EmitVfx(DomainSignalKind::BossDashStarted, boss.motion.position, direction, 1.0f, 0.12f);
        boss.motion.velocity = Multiply(direction, action.speed);
        boss.action.dash_started = tick;
        boss.action.dash_origin = boss.motion.position;
        boss.action.dash_until = tick + Seconds(action.distance / action.speed);
        boss.action.dash_damage = action.damage;
        boss.action.dash_hit = false;
        break;
    case BossActionKind::Volley:
    {
        geometry.kind = DomainSignalGeometryKind::Cone;
        geometry.range = BossProjectileRange();
        geometry.half_angle_degrees = action.arc_degrees * 0.5f;
        EmitVfx(DomainSignalKind::BossVolleyReleased, boss.motion.position,
                Rotate(direction, action.angle_offset), 1.0f, 1.0f, 0, 0, geometry);
        const auto source = EffectSource::EnemyProjectile(
            static_cast<std::uint8_t>(EnemyTelemetryIndex(boss)), action.cast_id);
        for (std::uint32_t index = 0; index < action.projectile_count; ++index)
        {
            const auto angle = action.projectile_count == 1 ? action.angle_offset :
                -action.arc_degrees * 0.5f +
                action.arc_degrees * index /
                    static_cast<float>(action.projectile_count - 1) +
                action.angle_offset;
            auto shot = FireProjectile({.source = source,
                                        .position = boss.motion.position,
                                        .direction = Rotate(direction, angle),
                                        .damage = action.damage,
                                        .player_owned = false});
            shot.motion.speed = action.speed;
            shot.motion.velocity = Multiply(Normalize(shot.motion.velocity), shot.motion.speed);
            shot.motion.remaining_range = BossProjectileRange();
            shot.motion.radius = rules.boss_common.projectile_collision_radius;
        }
        break;
    }
    case BossActionKind::Area:
        geometry.kind = DomainSignalGeometryKind::Circle;
        geometry.radius = action.radius;
        geometry.end_tick = tick + Seconds(action.duration);
        EmitVfx(DomainSignalKind::BossAreaActivated, action.position, {},
                action.radius / 2.2f, 0.12f, 0, 0, geometry);
        SpawnArea(area);
        break;
    case BossActionKind::Shockwave:
    {
        geometry.kind = DomainSignalGeometryKind::RingGaps;
        geometry.inner_radius = std::max(0.0f, action.distance - action.half_width);
        geometry.outer_radius = action.distance + action.half_width;
        geometry.gap_count = action.safe_gap_count;
        geometry.gap_offset_degrees = static_cast<float>(action.cast_id % 360);
        geometry.gap_half_width_degrees = action.safe_gap_degrees * 0.5f;
        geometry.end_tick = tick + Seconds(action.duration);
        EmitVfx(DomainSignalKind::BossShockwaveReleased, action.position, {},
                action.radius / 9.75f, 0.15f, 0, 0, geometry);
        auto &ring = SpawnArea(area);
        ring.ring_inner_radius = action.distance;
        ring.ring_outer_radius = action.radius;
        ring.ring_half_width = action.half_width;
        ring.safe_gap_count = action.safe_gap_count;
        ring.safe_gap_degrees = action.safe_gap_degrees;
        break;
    }
    }
}

void GameSimulation::SimulationWorld::ExecuteScheduledActions()
{
    auto &actions = combat_state.scheduled_actions;
    SortByDueTick(actions, combat_state.scheduled_actions_dirty);
    std::size_t executed{};
    while (executed < actions.size() && actions[executed].due <= tick)
    {
        const auto action = actions[executed++];
        switch (action.kind)
        {
        case ScheduledKind::Projectile:
            ReleaseScheduledProjectile(action);
            break;
        case ScheduledKind::Volley:
            ReleaseMultiShotVolley(action);
            break;
        case ScheduledKind::Explosion:
            ReleaseScheduledExplosion(action);
            break;
        case ScheduledKind::Area:
            SpawnArea({.kind = AreaKind::Damage,
                       .source = action.source,
                       .upgrade_mask = action.upgrade_mask,
                       .position = action.position,
                       .radius = action.radius,
                       .damage = EffectDamage(action.source, action.damage_coefficient),
                       .duration = Seconds(action.duration),
                       .interval = Skill(action.source.skill).tick_interval_ticks});
            break;
        }
    }
    actions.erase(actions.begin(), actions.begin() + executed);
    if (actions.empty()) combat_state.next_scheduled_sequence = 0;
}

void GameSimulation::SimulationWorld::StrikeInsteadOfRelease(const ScheduledAction &action, std::uint32_t arrows)
{
    if (const auto target = NearestEnemy(action.position, Skill(action.source.skill).range))
        StrikeInsteadOfSplit(*target, action.source, action.damage_coefficient, arrows);
}

void GameSimulation::SimulationWorld::ReleaseScheduledProjectile(const ScheduledAction &action)
{
    const auto &source = action.source;
    if (source.generation > 0 && ProjectileBudgetSpent())
    {
        StrikeInsteadOfRelease(action, 1);
        return;
    }
    auto projectile = FireProjectile({.source = source,
                                      .upgrade_mask = action.upgrade_mask,
                                      .position = action.position,
                                      .direction = action.direction,
                                      .damage = EffectDamage(action.source, action.damage_coefficient)});
    if (const auto fan = action.visual.leads_fan; fan.Valid())
        EmitUpgradeVisual(fan, UpgradeVisualStage::Spawn, projectile.motion.position,
                          Rotate(action.direction, -action.visual.fan_angle),
                          source.cast_id, projectile.id.value,
                          FanGeometry(Skill(fan.skill).range, FanHalfAngle(rules.upgrades, fan),
                                      tick, projectile.id.value));
    if (source.skill == SkillKind::BasicAttack && source.IsOriginal())
    {
        const auto &upgrades = rules.upgrades.basic_attack;
        if (source.Is(BasicAttackUpgrade::ThirdAttackDelayed))
            EmitUpgradeSpawnVisual(source.Upgrade(), projectile);
        const auto sequence = ++actors.player.basic_arrow_sequence;
        if (HasUpgrade(action.upgrade_mask, BasicAttackUpgrade::DirectArrowBleed) &&
            sequence % upgrades.direct_arrow_bleed.direct_arrow_interval == 0)
            projectile.combat.bleed_stacks = static_cast<std::uint8_t>(
                upgrades.direct_arrow_bleed.bleed_stacks);
        if (HasUpgrade(action.upgrade_mask, BasicAttackUpgrade::DirectArrowBurn) &&
            sequence % upgrades.direct_arrow_burn.direct_arrow_interval == 0)
            projectile.combat.burn = true;
    }
    else if (source.Is(PiercingShotUpgrade::DelayedFollowup))
    {
        if (const auto target = NearestEnemy(action.position, Skill(SkillKind::PiercingShot).range))
        {
            projectile.combat.homing = true;
            projectile.combat.homing_target = target->id.value;
        }
        EmitUpgradeSpawnVisual(source.Upgrade(), projectile);
    }
    else if (source.skill == SkillKind::RicochetArrow && source.IsOriginal())
    {
        projectile.combat.homing = true;
        if (const auto target = NearestEnemy(action.position, Skill(SkillKind::RicochetArrow).initial_range))
            projectile.combat.homing_target = target->id.value;
    }
}

void GameSimulation::SimulationWorld::ReleaseMultiShotVolley(const ScheduledAction &action)
{
    if (action.source.generation > 0 && ProjectileBudgetSpent())
    {
        StrikeInsteadOfRelease(action, action.projectile_count);
        return;
    }
    const auto &definition = Skill(SkillKind::MultiShot);
    const auto second_fan = action.source.Is(MultiShotUpgrade::DelayedSecondFan);
    const auto fan_angle = second_fan ? rules.upgrades.multishot.delayed_second_fan.fan_angle_degrees
                                      : definition.fan_angle_degrees;
    if (!second_fan)
    {
        auto half_angle = std::abs(fan_angle) * 0.5f;
        if (HasUpgrade(action.upgrade_mask, MultiShotUpgrade::TwoAdditionalOuterArrows))
            half_angle = std::max(half_angle, FanHalfAngle(rules.upgrades,
                                                           MultiShotUpgrade::TwoAdditionalOuterArrows));
        EmitSignal(DomainSignalKind::ArrowReleased, action.position,
                   static_cast<std::uint8_t>(SkillKind::MultiShot));
        EmitVfx(DomainSignalKind::MultiShotCast, action.position, action.direction, 1.0f, 1.1f, 0, 0,
                FanGeometry(definition.range, half_angle, tick, action.source.cast_id));
    }
    const auto fan_step = action.projectile_count > 1
                              ? fan_angle / static_cast<float>(action.projectile_count - 1)
                              : 0.0f;
    std::uint64_t first_arrow_id{};
    for (std::uint32_t index = 0; index < action.projectile_count; ++index)
    {
        const auto arrow = FireProjectile({.source = action.source,
                                           .upgrade_mask = action.upgrade_mask,
                                           .position = action.position,
                                           .direction = Rotate(action.direction,
                                                               -fan_angle * 0.5f + fan_step * index),
                                           .damage = EffectDamage(action.source, action.damage_coefficient)});
        if (index == 0) first_arrow_id = arrow.id.value;
    }
    if (second_fan && first_arrow_id != 0)
        EmitUpgradeVisual(MultiShotUpgrade::DelayedSecondFan, UpgradeVisualStage::Spawn,
                          action.position, action.direction, action.source.cast_id, first_arrow_id,
                          FanGeometry(definition.range, std::abs(fan_angle) * 0.5f, tick, first_arrow_id));
}

void GameSimulation::SimulationWorld::ReleaseScheduledExplosion(const ScheduledAction &action)
{
    const auto upgrade = action.source.Upgrade();
    RecordUpgradeEffect(upgrade, UpgradeEffectMetric::ExplosionsCreated);
    QueueAreaDamage(action.position, action.radius,
                    {.amount = EffectDamage(action.source, action.damage_coefficient), .source = action.source});
    const auto geometry = ExplosionGeometry(action.radius);
    if (upgrade == ExplosiveArrowUpgrade::DelayedReexplosion)
        EmitVfx(DomainSignalKind::ExplosiveArrowSecondary, action.position, {},
                action.radius / 3.0f, 0.15f, 0, 0, geometry);
    else
        EmitVfx(DomainSignalKind::SmallExplosion, action.position, {}, action.radius, 0.15f, 0, 0, geometry);
    auto &signal = combat_state.domain_signals.back();
    BindUpgradeVisual(signal, upgrade, UpgradeVisualStage::Resolve, action.source.cast_id,
                      action.visual.owner_id != 0 ? action.visual.owner_id : signal.sequence);
    signal.geometry.source_id = signal.upgrade_owner_id;
    signal.geometry.start_tick = signal.geometry.end_tick = tick;
}

void GameSimulation::SimulationWorld::CancelPendingBasicAttack()
{
    if (actors.player.basic_attack_cast_id == 0 ||
        tick >= actors.player.basic_attack_release_tick)
        return;
    const auto basic_cast = actors.player.basic_attack_cast_id;
    std::erase_if(combat_state.scheduled_actions, [basic_cast](const auto &action) {
        return action.source.cast_id == basic_cast;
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

}
