#pragma once

#include <hs/game_rules/simulation_rules.hpp>

#include <algorithm>
#include <array>

// Fixed rules behind the determinism checksum. They do not follow ContentSource balance edits.
namespace simulation_test
{
using namespace hs;

inline void SetSkill(SkillDefinition &skill, AbilityHandlerId handler, Tick cooldown,
              float damage, float speed, float range, float collision,
              float area, Tick duration, std::uint8_t projectiles,
              std::uint8_t pierce) noexcept
{
    skill.cooldown_ticks = cooldown;
    skill.damage_coefficient = damage;
    skill.projectile_speed = speed;
    skill.range = range;
    skill.collision_radius = collision;
    skill.area_radius = area;
    skill.duration_ticks = duration;
    skill.projectile_count = projectiles;
    skill.pierce_count = pierce;
    skill.handler = handler;
    skill.starting_level = 1;
    skill.maximum_level = 5;
}

inline SimulationRules FixedSimulationRules()
{
    SimulationRules data{};
    data.version = 8;
    data.arena_half_extent = 60.0f;
    data.arena_boundary.count = 16;
    constexpr std::array<Float2, 16> boundary{{
        {-60.0f, 5.0f}, {-54.0f, 32.0f}, {-38.0f, 49.0f}, {-16.0f, 57.0f},
        {8.0f, 59.0f}, {31.0f, 53.0f}, {49.0f, 38.0f}, {58.0f, 15.0f},
        {59.0f, -14.0f}, {52.0f, -36.0f}, {36.0f, -51.0f}, {12.0f, -58.0f},
        {-12.0f, -58.0f}, {-34.0f, -53.0f}, {-51.0f, -39.0f}, {-58.0f, -18.0f}}};
    std::copy(boundary.begin(), boundary.end(), data.arena_boundary.points.begin());

    data.stats.maximum_points_per_stat = 10;
    data.stats.base_maximum_hp = 100.0f;
    data.stats.base_current_hp = 100.0f;
    data.stats.base_attack_power = 10.0f;
    data.stats.base_basic_attack_rate_per_second = 0.8f;
    data.stats.base_movement_speed_mps = 5.0f;
    data.stats.base_magnet_radius_m = 3.0f;
    data.stats.allocations = {{{0.08f, 8.0f}, {0.1f, 0.0f}, {0.1f, 0.0f},
                               {0.2f, 0.0f}, {0.05f, 0.0f}, {1.0f, 0.0f}}};
    data.stats.combat = {1, 15, 1, 0.25f, 1'500, 64};
    data.stats.player_collision_radius = 0.4f;

    data.statuses.first_tick_delay_ticks = 6;
    data.statuses.tick_interval_ticks = 30;
    data.statuses.bleed = {5, 0, 240, 30, 0.20f};
    data.statuses.burn = {0, 1, 240, 30, 0.35f};

    data.growth = {15.0f, 0.6f, 0.01f, 0.001f, 0.25f, 1'200, 400};
    data.progression.enemy_xp = {1, 2, 2};
    data.progression.boss_xp = {100, 200, 0};
    data.progression.required_xp_base = 12.0f;
    data.progression.required_xp_linear = 3.5f;
    data.progression.required_xp_quadratic = 2.2f;
    data.progression.card_candidate_count = 3;
    data.progression.active_slot_count = static_cast<std::uint8_t>(kPlayerSkillSlotCount);
    data.progression.upgrades_selected_per_skill = 4;
    data.progression.base_stat_points_per_level = 1;
    data.progression.fallback_extra_stat_points = 1;
    data.progression.fallback_stat_point_cards = true;
    data.progression.level_initial_rerolls = 3;
    data.progression.relic_initial_rerolls = 3;
    data.progression.boss_spawn_ticks = {18'000, 36'000, 54'000};
    data.progression.stop_normal_spawns_at_final_boss = true;
    data.character_initial.starting_level = 1;
    data.character_initial.starting_basic_attack_level = 1;
    data.character_initial.starting_active_skill_ids.fill(SkillKind::Count);
    data.character_initial.starting_relic_ids.fill(RelicKind::Count);

    data.enemy_scaling = {EnemyScalingMachine::CompletedMinutes, 0.3f, 0.05f};
    data.relic_drop = {1, 0.25f, 4'200, 3, 0.01f, 360, 0.08f, true};
    data.spawn_placement = {20.0f, 30.0f, true, true, 30,
                            -10.0f, 32.0f, 24.0f, 0.70710678118f,
                            0.70710678118f};
    data.boss_common = {1.1f, 90, 90, 3, 1, 2, 24.0f, 0.25f};

    SetSkill(data.skills[0], AbilityHandlerId::BasicProjectileCadence, 0, 1.0f,
             32.0f, 18.0f, 0.36f, 0.0f, 0, 1, 0);
    data.skills[0].starting_level = 1;
    data.skills[0].maximum_level = 5;
    SetSkill(data.skills[1], AbilityHandlerId::PiercingProjectile, 240, 1.8f,
             30.0f, 24.0f, 0.60f, 0.0f, 0, 1, 255);
    data.skills[1].maximum_hits_per_target = 1;
    data.skills[1].pierce_damage_decay_fraction = 0.15f;
    data.skills[1].minimum_damage_fraction = 0.55f;
    SetSkill(data.skills[2], AbilityHandlerId::UniformFanProjectiles, 330, 1.7f,
             25.0f, 16.0f, 0.36f, 0.0f, 0, 9, 1);
    data.skills[2].fan_angle_degrees = 50.0f;
    data.skills[2].maximum_hits_per_target = 2;
    SetSkill(data.skills[3], AbilityHandlerId::HoldReleaseLinearCharge, 240, 5.0f,
             35.0f, 16.8f, 0.88f, 0.0f, 60, 1, 12);
    data.skills[3].maximum_charge_time_ticks = 60;
    data.skills[3].minimum_damage_multiplier = 2.0f;
    data.skills[3].maximum_damage_multiplier = 5.0f;
    data.skills[3].minimum_range = 4.2f;
    data.skills[3].maximum_range = 16.8f;
    data.skills[3].minimum_collision_radius = 0.4f;
    data.skills[3].maximum_collision_radius = 0.88f;
    data.skills[3].movement_speed_multiplier_while_charging = 0.7f;
    SetSkill(data.skills[4], AbilityHandlerId::ProjectileToAreaExplosion, 390, 2.8f,
             22.0f, 18.0f, 0.50f, 3.0f, 0, 1, 0);
    SetSkill(data.skills[5], AbilityHandlerId::NearestUnhitTargetRicochet, 360, 0.8f,
             28.0f, 18.0f, 0.44f, 6.0f, 0, 1, 5);
    data.skills[5].initial_range = 18.0f;
    data.skills[5].ricochet_search_radius = 6.0f;
    SetSkill(data.skills[6], AbilityHandlerId::TargetedPeriodicArea, 540, 0.7f,
             0.0f, 20.0f, 0.0f, 4.0f, 180, 1, 0);
    data.skills[6].activation_delay_ticks = 24;
    data.skills[6].tick_interval_ticks = 30;
    SetSkill(data.skills[7], AbilityHandlerId::ForwardRollLeaveTrap, 480, 1.2f,
             0.0f, 12.0f, 0.0f, 3.0f, 720, 1, 0);
    data.skills[7].forward_roll_distance = 5.0f;
    data.skills[7].forward_roll_duration_ticks = 15;
    data.skills[7].activation_delay_ticks = 36;
    data.skills[7].active_duration_ticks = 720;
    data.skills[7].detection_radius = 2.0f;
    data.skills[7].slow_fraction = 0.3f;
    data.skills[7].slow_duration_ticks = 180;
    SetSkill(data.skills[8], AbilityHandlerId::ForcedRetreatAndProjectile, 420, 3.5f,
             32.0f, 16.0f, 0.44f, 0.0f, 12, 1, 3);
    data.skills[8].forced_move_duration_ticks = 12;
    data.skills[8].forced_move_distance = 5.0f;

    data.enemies = {
        EnemyDefinition{15, 1.445f, 10, 1.0f, 21, 72, 0.0f, 0.0f, 0.45f, 0.0f,
                        0.0f, 0.0f},
        EnemyDefinition{12, 1.19f, 8, 12.0f, 30, 147, 6.875f, 18.0f, 0.45f,
                        0.25f, 0.0f, 0.0f},
        EnemyDefinition{13, 3.825f, 25, 2.2f, 48, 0, 0.0f, 3.0f, 0.45f, 0.0f,
                        2.2f, 3.0f},
    };

    data.bosses[0].health = 800;
    data.bosses[0].recovery_ticks = 108;
    data.bosses[0].phase2_pattern_interval_ticks = 0;
    data.bosses[0].phase2_cycle_recovery_ticks = 0;
    data.bosses[0].movement_speed = 2.4f;
    data.bosses[0].collision_radius = 1.1f;
    data.bosses[0].projectile_range = 24.0f;
    data.bosses[0].projectile_collision_radius = 0.25f;
    data.bosses[0].preferred_distance_near = 7.0f;
    data.bosses[0].preferred_distance_far = 7.0f;
    data.bosses[0].patterns[0] = {BossPatternLogic::LineCharge, 1, 54, 18.0f, 12.0f, 18};
    data.bosses[0].patterns[1] = {BossPatternLogic::ExpandingShockwaveWithSafeGaps, 1,
                                  81, 0.0f, 0.0f, 15, 3.0f, 9.75f, 4, 25.0f,
                                  45, 0.75f};
    data.bosses[0].pattern_count = 2;

    data.bosses[1].health = 2'500;
    data.bosses[1].recovery_ticks = 90;
    data.bosses[1].phase2_pattern_interval_ticks = 0;
    data.bosses[1].phase2_cycle_recovery_ticks = 0;
    data.bosses[1].movement_speed = 4.8f;
    data.bosses[1].collision_radius = 1.1f;
    data.bosses[1].projectile_range = 24.0f;
    data.bosses[1].projectile_collision_radius = 0.25f;
    data.bosses[1].preferred_distance_near = 12.0f;
    data.bosses[1].preferred_distance_far = 18.0f;
    data.bosses[1].patterns[0].logic = BossPatternLogic::FanProjectiles;
    data.bosses[1].patterns[0].phase = 1;
    data.bosses[1].patterns[0].telegraph_duration_ticks = 36;
    data.bosses[1].patterns[0].damage = 12;
    data.bosses[1].patterns[0].fan_angle_degrees = 70.0f;
    data.bosses[1].patterns[0].projectile_count = 7;
    data.bosses[1].patterns[0].projectile_speed = 4.5f;
    data.bosses[1].patterns[1].logic = BossPatternLogic::PredictedPositionGroundAreas;
    data.bosses[1].patterns[1].phase = 1;
    data.bosses[1].patterns[1].telegraph_duration_ticks = 60;
    data.bosses[1].patterns[1].area_count = 3;
    data.bosses[1].patterns[1].radius = 2.2f;
    data.bosses[1].patterns[1].duration_ticks = 180;
    data.bosses[1].patterns[1].tick_interval_ticks = 30;
    data.bosses[1].patterns[1].damage_per_tick = 6;
    data.bosses[1].patterns[1].prediction_lead_ticks = 45;
    data.bosses[1].patterns[1].ground_placement_radius = 2.2f;
    data.bosses[1].pattern_count = 2;

    data.bosses[2].health = 55'000;
    data.bosses[2].recovery_ticks = 72;
    data.bosses[2].phase2_pattern_interval_ticks = 72;
    data.bosses[2].phase2_cycle_recovery_ticks = 120;
    data.bosses[2].movement_speed = 2.4f;
    data.bosses[2].collision_radius = 1.1f;
    data.bosses[2].projectile_range = 24.0f;
    data.bosses[2].projectile_collision_radius = 0.25f;
    data.bosses[2].preferred_distance_near = 7.0f;
    data.bosses[2].preferred_distance_far = 14.0f;
    data.bosses[2].phase_two_preferred_distance_near = 7.0f;
    data.bosses[2].phase_two_preferred_distance_far = 14.0f;
    data.bosses[2].patterns[0] = {BossPatternLogic::LineCharge, 1, 54, 20.0f, 14.0f, 25};
    data.bosses[2].patterns[1].logic = BossPatternLogic::FanProjectiles;
    data.bosses[2].patterns[1].phase = 1;
    data.bosses[2].patterns[1].telegraph_duration_ticks = 42;
    data.bosses[2].patterns[1].damage = 14;
    data.bosses[2].patterns[1].fan_angle_degrees = 90.0f;
    data.bosses[2].patterns[1].projectile_count = 9;
    data.bosses[2].patterns[1].projectile_speed = 5.0f;
    data.bosses[2].patterns[2] = {BossPatternLogic::ExpandingShockwaveWithSafeGaps, 1,
                                  54, 0.0f, 0.0f, 20, 4.0f, 14.0f, 4, 25.0f,
                                  45, 0.75f};
    data.bosses[2].patterns[3].logic = BossPatternLogic::DoubleRetargetedCharge;
    data.bosses[2].patterns[3].phase = 2;
    data.bosses[2].patterns[3].telegraph_duration_ticks = 36;
    data.bosses[2].patterns[3].distance = 20.0f;
    data.bosses[2].patterns[3].speed = 14.0f;
    data.bosses[2].patterns[3].damage = 25;
    data.bosses[2].patterns[3].charge_count = 2;
    data.bosses[2].patterns[3].interval_ticks = 24;
    data.bosses[2].patterns[4].logic = BossPatternLogic::DoubleOffsetFanProjectiles;
    data.bosses[2].patterns[4].phase = 2;
    data.bosses[2].patterns[4].telegraph_duration_ticks = 36;
    data.bosses[2].patterns[4].damage = 14;
    data.bosses[2].patterns[4].projectile_speed = 5.0f;
    data.bosses[2].patterns[4].interval_ticks = 21;
    data.bosses[2].patterns[4].volley_count = 2;
    data.bosses[2].patterns[4].projectiles_per_volley = 11;
    data.bosses[2].patterns[4].second_volley_angle_offset_degrees = 8.0f;
    data.bosses[2].patterns[5].logic = BossPatternLogic::PredictedPositionGroundAreas;
    data.bosses[2].patterns[5].phase = 2;
    data.bosses[2].patterns[5].telegraph_duration_ticks = 48;
    data.bosses[2].patterns[5].area_count = 5;
    data.bosses[2].patterns[5].radius = 2.5f;
    data.bosses[2].patterns[5].duration_ticks = 240;
    data.bosses[2].patterns[5].tick_interval_ticks = 30;
    data.bosses[2].patterns[5].damage_per_tick = 10;
    data.bosses[2].patterns[5].ground_placement_radius = 3.0f;
    data.bosses[2].pattern_count = 6;
    data.bosses[2].phase_transition = {0.5f, 90, true, true};

    data.spawn_stages = {
        SpawnStage{0, 0.9f, {100, 0, 0}},
        SpawnStage{7'200, 1.2f, {80, 20, 0}},
        SpawnStage{14'400, 2.1f, {74, 21, 5}},
        SpawnStage{21'600, 3.3f, {65, 27, 8}},
        SpawnStage{32'400, 4.8f, {56, 34, 10}},
        SpawnStage{43'200, 4.8f, {52, 35, 13}},
        SpawnStage{50'400, 4.8f, {49, 36, 15}},
    };
    data.waves = {WaveDefinition{3, 10'800, 30, 1'200},
                  WaveDefinition{6, 21'600, 45, 1'200},
                  WaveDefinition{9, 32'400, 65, 1'200},
                  WaveDefinition{12, 43'200, 85, 1'200},
                  WaveDefinition{14, 50'400, 100, 1'200}};

    data.supply = {16, 10, 12, 20, 3.5f,
                   {SupplyStage{0, 20, 2}, {3'600, 30, 2}, {7'200, 40, 2},
                    {10'800, 80, 2}, {14'400, 110, 2}, {18'000, 140, 2},
                    {21'600, 150, 2}, {25'200, 180, 2}, {28'800, 215, 2},
                    {32'400, 250, 2}, {36'000, 300, 2}, {39'600, 350, 2},
                    {43'200, 400, 2}, {46'800, 420, 4}, {50'400, 450, 4}}};

    auto &r = data.relics;
    r.bleed_kill_heal = {0.05f, 60};
    r.burn_propagation = {5.0f, 3};
    r.kill_cooldown_surge = {10, 30, 120};
    r.bleed_burn_explosion = {4.0f, 1.0f, 1, 0};
    r.radial_basic_attack = {4, 8, 1.0f};
    r.kill_tracker = {10.0f, 0.60f};
    r.movement_echo = {6.0f, 60, 0.4f};
    r.alternating_skills = {240, 0.20f, 0.10f, 5};
    r.different_skill_tracker = {120, 3.0f};
    r.damage_knockback = {4.0f, 0.25f, 0.5f, 120, 60};
    r.once_revive = {0.5f, 60, 1};
    r.combat_hit_chain = {12, 10.0f, 4, 1.5f};
    r.projectile_cadence_reward = {40, 0.5f};
    r.pre_damage_guard = {0.20f, 360};
    r.slow_synergy = {0.40f, 1.0f};
    r.area_resonance = {0.05f, 1.0f};
    r.boss_pressure = {100, 10, 5.0f};
    r.hit_streak_reward = {50, 300, 5};
    r.pickup_reward = {0.02f, 180, 25};
    r.low_health_survival = {0.35f, 0.40f, 480};
    r.corpse_explosion = {0.15f, 2.2f, 2.0f};

    auto &u = data.upgrades;
    u.basic_attack.third_attack_delayed = {3, 5, 0.7f};
    u.basic_attack.additional_pierce = {1};
    u.basic_attack.first_hit_split = {{-30.0f, 30.0f}, 2, 0.5f};
    u.basic_attack.direct_arrow_bleed = {3, 1};
    u.basic_attack.direct_arrow_burn = {4};
    u.basic_attack.first_hit_slow_and_cooldown = {0.2f, 60, 12};
    u.basic_attack.missed_arrow_reacquire = {1.0f, 2.0f};
    u.basic_attack.post_active_three_arrow = {180, {-15.0f, 0.0f, 15.0f}, 3, 0.7f};
    u.piercing_shot.delayed_followup = {5, 5.0f};
    u.piercing_shot.range_end_split = {{-20.0f, 20.0f}, 2, 0.9f, 12.0f};
    u.piercing_shot.apply_bleed = {2};
    u.piercing_shot.damaging_slow_trail = {1.0f, 120, 30, 0.4f, 0.2f, 60};
    u.piercing_shot.per_three_pierces_perpendicular = {3, 2, 90.0f, 2.0f};
    u.piercing_shot.align_hit_normal_enemy = {3.0f};
    u.piercing_shot.apply_and_transfer_burn = {3};
    u.piercing_shot.cooldown_multiplier = {0.75f};
    u.multishot.delayed_second_fan = {15, 50.0f, 5, 1.5f};
    u.multishot.original_arrow_first_hit_split = {{-25.0f, 25.0f}, 2, 0.35f};
    u.multishot.additional_pierce_per_arrow = {1};
    u.multishot.rear_fan = {3, 1.0f, 30.0f};
    u.multishot.first_cast_hit_bleed = {1};
    u.multishot.apply_burn_and_transfer_arrow = {0.7f, 12};
    u.multishot.two_additional_outer_arrows = {2, {-31.25f, 31.25f}, 1.2f};
    u.multishot.missed_arrow_retarget = {0.55f, 12.0f};
    u.charged_shot.extended_full_charge_explosion = {84, 6.0f, 5.0f, 2.0f};
    u.charged_shot.faster_charge = {0.65f};
    u.charged_shot.increase_minimum_charge_damage = {5.0f};
    u.charged_shot.additional_pierce = {4};
    u.charged_shot.charge_bleed_full_charge_rupture = {3, 5, 1.5f};
    u.charged_shot.boss_or_fifth_pierce_split = {3, {-35, -25, -15, -5, 5, 15, 25, 35}, 8, 3.5f};
    u.charged_shot.first_hit_burn_explosion = {3.5f, 2.0f};
    u.charged_shot.full_charge_multi_kill_cooldown_refund = {3, 0.4f};
    u.explosive_arrow.delayed_reexplosion = {18, 4.5f, 3.0f};
    u.explosive_arrow.three_delayed_satellite_bombs = {3, 120.0f, 1.5f, 9, 4.5f, 1.5f};
    u.explosive_arrow.eight_direction_fragments = {8, 1.0f, 2.5f, 1};
    u.explosive_arrow.explosion_leaves_burning_area = {3.0f, 240, 30, 0.35f};
    u.explosive_arrow.apply_bleed_and_blood_explosions = {2.0f, 1.2f, 32, 1};
    u.explosive_arrow.pre_explosion_pull = {15, 2.5f};
    u.explosive_arrow.direct_hit_mark_other_active_explosion = {3.0f, 4.0f, 240};
    u.explosive_arrow.cooldown_multiplier = {0.75f};
    u.ricochet_arrow.return_to_player_rehit = {1.0f, 5};
    u.ricochet_arrow.first_ricochet_branch_chain = {1.0f, 3};
    u.ricochet_arrow.apply_bleed_and_extend_ricochets = {1, 9};
    u.ricochet_arrow.apply_and_copy_burn_to_next_target = {1};
    u.ricochet_arrow.kill_small_arrows = {1.0f, 3, 36, 12.0f};
    u.ricochet_arrow.original_ricochet_kill_new_chain = {3, 2.4f, 12.0f};
    u.ricochet_arrow.ricochet_cooldown_reduction = {12, 60};
    u.ricochet_arrow.cooldown_multiplier = {0.85f};
    u.arrow_rain.delayed_forward_secondary_area = {60, 4.0f, 3.0f, 120, 0.5f};
    u.arrow_rain.first_damage_tick_pull = {2.0f};
    u.arrow_rain.third_area_hit_bleed = {2, 3};
    u.arrow_rain.apply_burn_and_create_fire_areas = {1.5f, 120, 30, 0.3f, 12};
    u.arrow_rain.tracking_arrow_each_damage_tick = {7.0f, 1.0f};
    u.arrow_rain.area_slow = {0.3f, 60};
    u.arrow_rain.area_kill_arrow_outside = {2.0f, 24};
    u.arrow_rain.extend_area_and_leave_slow = {300, 180, 0.4f, 60};
    u.trap.roll_path_traps = {3, 0.9f, 1.5f};
    u.trap.landing_slow_area = {3.0f, 0.45f, 180};
    u.trap.single_reactivation = {120};
    u.trap.trigger_bleed = {3};
    u.trap.trigger_burn_and_fire_area = {1.5f, 120, 30, 0.7f};
    u.trap.pre_explosion_pull_and_slow = {2.0f, 0.6f, 120};
    u.trap.trigger_mark_other_active_damage = {3.0f, 4.0f, 240};
    u.trap.trap_kill_small_trap = {1.5f, 2.0f, 36, 720, 5.0f, 12};
    u.retreat_shot.replace_with_three_arrows = {3, 0.9f, {-12.0f, 0.0f, 12.0f}};
    u.retreat_shot.small_trap_at_start = {3.0f, 2.5f, 2.5f, 36, 720};
    u.retreat_shot.slow_trail = {120, 0.35f, 2.5f, 60};
    u.retreat_shot.apply_bleed_and_tracking_arrow = {1.5f, 12, 8.0f, 1};
    u.retreat_shot.landing_damage_and_push = {5.0f, 3.0f, 4.0f};
    u.retreat_shot.next_other_active_cooldown_refund = {180, 0.3f};
    u.retreat_shot.boss_or_three_normal_hits_heal = {3, 0.05f};
    u.retreat_shot.delayed_second_retreat_and_arrow = {15, 2.5f, 2.0f};
    return data;
}
}
