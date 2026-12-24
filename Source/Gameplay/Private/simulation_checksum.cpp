#include "simulation_combat_helpers.hpp"

namespace hs
{

using namespace gameplay_detail;

GameplayChecksum GameSimulation::SimulationWorld::CalculateChecksum() const
{
    GameplayChecksum hash = 14695981039346656037ull;
    const auto value = [&]<typename T>(const T &item) {
        static_assert(std::is_arithmetic_v<T> || std::is_enum_v<T>);
        HashBytes(hash, &item, sizeof(item));
    };
    // Later additions are hashed only when set, so sessions that never use them keep their recorded checksums.
    const auto value_if_set = [&](const auto &item) {
        if (item != 0) value(item);
    };
    const auto vector2 = [&](Float2 item) {
        value(item.x);
        value(item.y);
    };
    const auto count = [&](std::size_t size) {
        value(static_cast<std::uint64_t>(size));
    };

    value(config.seed);
    value(config.scenario.player_stationary);
    value(config.scenario.player_invulnerable);
    value(config.scenario.progression_enabled);
    value(config.scenario.auto_collect_progression);
    if (!config.scenario.automatic_spawning)
    {
        constexpr std::uint32_t kManualSpawningTag = 0x53504157;
        value(kManualSpawningTag);
        value(config.scenario.automatic_spawning);
    }
    value(tick);
    value(growth_ticks);
    value(boss_fight_ticks);
    value(session_phase);
    value(selection_input_guard_frames);
    value(selection_waiting_for_release);
    value(next_entity_id);
    value(next_enemy_random_key);
    value(next_cast_id);
    value(next_enemy_attack_id);
    value(damage_sequence);
    value(spawn_accumulator);
    vector2(progression.pack.anchor);
    value(progression.pack.remaining);
    value(progression.next_relic_box_growth_tick);
    value(progression.next_heal_pickup_tick);
    value(progression.next_magnet_pickup_tick);
    value(progression.magnet_pickup_misses);
    value(progression.level_reroll_sequence);
    value(progression.relic_reroll_sequence);
    value(final_boss_spawned);

    vector2(actors.player.position);
    vector2(actors.player.previous_position);
    vector2(actors.player.aim);
    vector2(actors.player.facing);
    vector2(actors.player.move_target);
    value(actors.player.has_move_target);
    value(actors.player.health);
    value(actors.player.max_health);
    value(actors.player.level);
    value(actors.player.experience);
    value(actors.player.pending_levels);
    value(actors.player.pending_stat_points);
    value(actors.player.level_rerolls);
    value(actors.player.relic_rerolls);
    for (const auto item : actors.player.stats) value(item);
    for (const auto item : actors.player.loadout) value(item);
    for (const auto item : actors.player.skill_levels) value(item);
    for (const auto item : actors.player.upgrades) value(item);
    for (const auto item : actors.player.cooldowns) value(item);
    value(actors.player.relic_mask);
    value(actors.player.next_basic_attack);
    value(actors.player.basic_attack_cast_id);
    value(actors.player.basic_attack_release_tick);
    value(actors.player.basic_sequence);
    value(actors.player.basic_arrow_sequence);
    value(actors.player.active_basic_empower_until);
    value(actors.player.movement_since_echo);
    count(actors.player_position_history.size());
    for (const auto position : actors.player_position_history) vector2(position);
    value(actors.player.last_active);
    value(actors.player.last_active_tick);
    value(actors.player.damage_relic_ready);
    value(actors.player.bleed_heal_ready);
    value(actors.player.revives_used);
    value(actors.player.revive_invulnerable_until);
    value(actors.player.kill_cooldown_progress);
    value(actors.player.kill_cooldown_window_start);
    value(actors.player.kill_cooldown_window_saved);
    value(actors.player.combat_hit_progress);
    value(actors.player.projectile_cadence_progress);
    value(actors.player.hit_streak_progress);
    value(actors.player.hit_streak_stacks);
    value(actors.player.hit_streak_until);
    value(actors.player.boss_pressure_kills);
    value(actors.player.boss_pressure_charges);
    value(actors.player.skill_links);
    value(actors.player.pre_damage_guard_ready);
    value(actors.player.pickup_reward_until);
    value(actors.player.pickup_reward_stacks);
    value(actors.player.low_health_survival_ready);
    value(actors.player.charging);
    value(actors.player.charging_skill);
    value(actors.player.charging_slot);
    value(actors.player.charge_start);
    value_if_set(actors.player.charge_cast_id);
    value(actors.player.retreat_until);
    vector2(actors.player.retreat_velocity);
    value(actors.player.active_cast_tick);
    value(actors.player.active_animation_start);
    value(actors.player.active_animation_until);
    value(actors.player.retreat_followup_tick);
    vector2(actors.player.retreat_followup_direction);
    value(actors.player.retreat_followup_cast);
    value(actors.player.retreat_upgrade_mask);
    value(actors.player.retreat_power);
    value(actors.player.retreat_landing_pending);
    value(actors.player.forced_move_skill);
    value(actors.player.next_active_refund_until);
    value(actors.player.next_active_refund_source);
    value(actors.player.buffered_skill);
    value(actors.player.buffered_skill_slot);
    value(actors.player.buffered_skill_expires);

    count(actors.enemies.size());
    for (const auto &enemy : actors.enemies)
    {
        value(enemy.id.value);
        value(enemy.cold.random_key);
        value(enemy.life.kind);
        value(enemy.life.boss.has_value());
        if (enemy.life.boss) value(*enemy.life.boss);
        vector2(enemy.motion.position);
        vector2(enemy.motion.previous_position);
        vector2(enemy.motion.velocity);
        vector2(enemy.motion.displacement_per_tick);
        value(enemy.motion.displacement_ticks);
        vector2(enemy.motion.crowd_steering);
        value(enemy.life.health);
        value(enemy.life.max_health);
        value(enemy.cold.damage);
        value(enemy.cold.move_speed);
        value(enemy.cold.attack_range);
        value(enemy.action.warning_ticks);
        value(enemy.cold.attack_cooldown_ticks);
        value(enemy.action.next_attack);
        value(enemy.action.attack_resolve);
        value(enemy.action.attack_cast_id);
        vector2(enemy.action.locked_aim);
        vector2(enemy.action.facing);
        value(enemy.life.spawned_tick);
        value(enemy.action.pattern_ready);
        value(enemy.action.last_pattern);
        value(enemy.action.repeat_count);
        value(enemy.action.final_phase);
        value(enemy.action.invulnerable_until);
        value(enemy.action.dash_until);
        value(enemy.action.dash_damage);
        value(enemy.action.dash_hit);
        value(enemy.action.phase_pattern_count);
        value(enemy.status.bleed_count);
        for (std::size_t index = 0; index < enemy.status.bleed_count; ++index)
        {
            const auto &bleed = enemy.status.bleeds[index];
            value(bleed.attack_snapshot);
            value(bleed.expires);
            value(bleed.next_tick);
            value(bleed.source.skill);
            value(bleed.source.upgrade);
            value(bleed.source.relic);
            value(bleed.source.origin);
            value(bleed.source.cast_id);
            value(bleed.source.generation);
            value(bleed.source.power);
        }
        value(enemy.status.burn.has_value());
        if (enemy.status.burn)
        {
            value(enemy.status.burn->attack_snapshot);
            value(enemy.status.burn->expires);
            value(enemy.status.burn->next_tick);
            value(enemy.status.burn->source.skill);
            value(enemy.status.burn->source.upgrade);
            value(enemy.status.burn->source.relic);
            value(enemy.status.burn->source.origin);
            value(enemy.status.burn->source.cast_id);
            value(enemy.status.burn->source.generation);
            value(enemy.status.burn->source.power);
        }
        count(enemy.status.slows.size());
        for (const auto &slow : enemy.status.slows)
        {
            value(slow.reduction);
            value(slow.expires);
            value(slow.source.skill);
            value(slow.source.upgrade);
            value(slow.source.relic);
            value(slow.source.origin);
            value(slow.source.cast_id);
            value(slow.source.generation);
            value(slow.source.power);
        }
        value(enemy.cold.last_damage.skill);
        value(enemy.cold.last_damage.origin);
        value(enemy.cold.last_damage.cast_id);
        value(enemy.cold.last_damage.upgrade);
        value(enemy.cold.last_damage.relic);
        value(enemy.cold.last_damage.generation);
        value(enemy.cold.last_damage.power);
        value(enemy.cold.marked_by_skill);
        value(enemy.cold.marked_damage_coefficient);
        value(enemy.cold.mark_expires);
        value(enemy.cold.last_active_hit);
        value(enemy.cold.last_active_hit_tick);
        value(enemy.action.attacking);
        value(enemy.life.dead);
    }


    count(actors.projectiles.size());
    for (const auto &projectile : actors.projectiles)
    {
        value(projectile.id.value);
        value(projectile.combat.player_owned);
        vector2(projectile.motion.position);
        vector2(projectile.motion.previous_position);
        vector2(projectile.motion.velocity);
        value(projectile.motion.speed);
        value(projectile.combat.spawned_tick);
        value(projectile.motion.remaining_range);
        value(projectile.motion.radius);
        value(projectile.combat.damage);
        value(projectile.combat.source.skill);
        value(projectile.combat.upgrade_mask);
        value(projectile.combat.source.origin);
        value(projectile.combat.source.cast_id);
        value(projectile.combat.source.upgrade);
        value(projectile.combat.source.relic);
        value(projectile.combat.source.generation);
        value(projectile.combat.source.power);
        value(projectile.combat.source.enemy);
        value(projectile.combat.pierce_remaining);
        value(projectile.combat.bounce_remaining);
        value(projectile.combat.hit_count);
        count(projectile.combat.hit_ids.size());
        for (const auto id : projectile.combat.hit_ids) value(id);
        value(projectile.combat.explosion_radius);
        value(projectile.combat.explosion_damage);
        value(projectile.combat.explosion_source_upgrade);
        value(projectile.combat.bleed_stacks);
        value(projectile.combat.burn);
        value(projectile.combat.slow);
        value(projectile.combat.returning);
        value(projectile.combat.homing);
        value(projectile.combat.homing_target);
        value(projectile.combat.full_charge);
        value(projectile.combat.charge_ratio);
        value(projectile.combat.carried_burn_attack);
        value(projectile.combat.carried_burn_expires);
        value(projectile.combat.dead);
    }

    count(actors.areas.size());
    for (const auto &area : actors.areas)
    {
        value(area.id.value);
        value(area.kind);
        vector2(area.position);
        vector2(area.direction);
        value(area.radius);
        value(area.half_length);
        value(area.effect_radius);
        value(area.damage);
        value(area.active_tick);
        value(area.next_tick);
        value(area.expires);
        value(area.interval);
        value(area.source.skill);
        value(area.upgrade_mask);
        value(area.source.origin);
        value(area.source.cast_id);
        value(area.source.upgrade);
        value(area.source.relic);
        value(area.source.generation);
        value(area.source.power);
        value(area.source.enemy);
        value(area.on_hit.slow_reduction);
        value(area.on_hit.slow_duration);
        value(area.trigger_count);
        value(area.ring_inner_radius);
        value(area.ring_outer_radius);
        value(area.safe_gap_degrees);
        value(area.safe_gap_count);
        value(area.on_hit.burn);
        value(area.dead);
    }

    count(actors.pickups.size());
    for (const auto &pickup : actors.pickups)
    {
        value(pickup.id.value);
        value(pickup.kind);
        vector2(pickup.position);
        value(pickup.value);
        value(pickup.spawned_tick);
        value(pickup.attracted_by_magnet_stat);
        value(pickup.globally_attracted);
        value(pickup.dead);
    }

    count(combat_state.combat.commands.size());
    for (const auto &event : combat_state.combat.commands)
    {
        value(event.sequence);
        value(event.target);
        value(event.amount);
        value(event.source.skill);
        value(event.source.origin);
        value(event.source.cast_id);
        value(event.source.upgrade);
        value(event.source.relic);
        value(event.source.generation);
        value(event.source.power);
        value(event.source.enemy);
        value(event.status.bleed_stacks);
        value(event.status.burn);
        value(event.status.slow_reduction);
        value(event.status.slow_duration);
        value(event.area_resonance);
        value(event.amplification.count);
        for (std::size_t index = 0; index < event.amplification.count; ++index)
        {
            value(event.amplification.upgrades[index]);
            value(event.amplification.damage[index]);
        }
    }
    value(combat_state.derived_explosions);
    count(combat_state.deferred_explosions.size());
    for (const auto &explosion : combat_state.deferred_explosions)
    {
        vector2(explosion.position);
        value(explosion.radius);
        value(explosion.damage.amount);
        value(explosion.damage.source.skill);
        value(explosion.damage.source.origin);
        value(explosion.damage.source.upgrade);
        value(explosion.damage.source.power);
        value(explosion.damage.source.relic);
        value(explosion.damage.source.generation);
        value(explosion.damage.source.cast_id);
    }
    count(combat_state.cast_echoes.size());
    for (const auto &echo : combat_state.cast_echoes)
    {
        value(echo.skill);
        value(echo.relic);
        vector2(echo.position);
        value(echo.power);
    }
    count(combat_state.scheduled_actions.size());
    for (const auto &action : combat_state.scheduled_actions)
    {
        value(action.due);
        value(action.kind);
        value(action.source.skill);
        vector2(action.position);
        vector2(action.direction);
        value(action.damage_coefficient);
        value(action.radius);
        value(action.duration);
        value(action.projectile_count);
        value(action.upgrade_mask);
        value(action.source.origin);
        value(action.source.cast_id);
        value(action.source.upgrade);
        value(action.source.relic);
        value(action.source.generation);
        value(action.source.power);
    }
    count(combat_state.boss_actions.size());
    for (const auto &action : combat_state.boss_actions)
    {
        value(action.due);
        value(action.kind);
        value(action.boss_id);
        vector2(action.position);
        vector2(action.direction);
        value(action.speed);
        value(action.distance);
        value(action.damage);
        value(action.projectile_count);
        value(action.arc_degrees);
        value(action.angle_offset);
        value(action.radius);
        value(action.duration);
        value(action.interval);
        value(action.safe_gap_count);
        value(action.safe_gap_degrees);
        value(action.cast_id);
    }
    count(combat_state.cast_hits.size());
    for (const auto &record : combat_state.cast_hits)
    {
        value(record.cast_id);
        value(record.target);
        value(record.count);
    }
    count(combat_state.area_hits.size());
    for (const auto &record : combat_state.area_hits)
    {
        value(record.area_id);
        value(record.target);
        value(record.count);
    }
    count(combat_state.cast_runtimes.size());
    for (const auto &runtime : combat_state.cast_runtimes)
    {
        value(runtime.cast_id);
        value(runtime.skill);
        value(runtime.upgrade_mask);
        value(runtime.normal_hits);
        value(runtime.kills);
        value(runtime.transfer_count);
        value(runtime.spawn_count);
        value_if_set(runtime.cooldown_ticks_saved);
        value(runtime.hit_effect_triggered);
        value(runtime.kill_effect_triggered);
        value(runtime.full_charge);
        value(runtime.stored_burn_attack);
        value(runtime.stored_burn_remaining);
        value(runtime.has_stored_burn);
        value(runtime.terminal_target);
    }
    count(progression.waves.size());
    for (const auto &wave : progression.waves)
    {
        value(wave.start);
        value(wave.total);
        value(wave.emitted);
    }
    if (!progression.pending_boss_spawns.empty())
    {
        count(progression.pending_boss_spawns.size());
        for (const auto &pending : progression.pending_boss_spawns)
        {
            value(pending.kind);
            vector2(pending.position);
            value(pending.due);
        }
    }
    if (!progression.pending_enemy_spawns_delayed.empty())
    {
        count(progression.pending_enemy_spawns_delayed.size());
        for (const auto &pending : progression.pending_enemy_spawns_delayed)
        {
            value(pending.kind);
            vector2(pending.position);
            value(pending.random_key);
            value(pending.due);
        }
    }
    value(progression.card_count);
    for (std::size_t index = 0; index < progression.card_count; ++index)
    {
        value(progression.cards[index].kind);
        value(progression.cards[index].subject);
        value(progression.cards[index].upgrade);
    }
    return hash;
}

}
