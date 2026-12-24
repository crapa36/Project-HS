#pragma once

#include <hs/gameplay/game_simulation.hpp>
#include "navigation_grid.hpp"
#include <hs/core/cooked_format.hpp>

#include "cast_runtime.hpp"
#include "balance_observer.hpp"
#include "damage_command_buffer.hpp"
#include "simulation_pipeline.hpp"
#include "spatial_grid.hpp"
#include "status_state.hpp"
#include "actor_storage.hpp"
#include "pickup_work.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <iterator>
#include <memory>
#include <numbers>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace hs::gameplay_detail
{

constexpr Tick Seconds(float value) noexcept
{
    return static_cast<Tick>(value * 60.0f + 0.5f);
}

constexpr float kTickSeconds = 1.0f / 60.0f;
constexpr Tick kInputBufferTicks = 9;
constexpr Tick kBasicArrowReleaseTicks = 14;
constexpr Tick kSkillArrowReleaseTicks = 6;
constexpr Tick kRetreatArrowReleaseTicks = 4;
constexpr Tick kRecoilClipTicks = 41;
constexpr Tick kAnimationBlendOutTicks = 6;
constexpr float kBasicAttackRate = 60.0f /
                                   static_cast<float>(kRecoilClipTicks +
                                                      kAnimationBlendOutTicks);

constexpr Tick AnimationMarkerTicks(Tick source_marker, Tick playback_ticks) noexcept
{
    return std::max<Tick>(
        1, (source_marker * playback_ticks + kRecoilClipTicks / 2) /
               kRecoilClipTicks);
}

constexpr float kPi = std::numbers::pi_v<float>;
constexpr std::uint8_t kBossTelemetryBase = 3;
constexpr std::uint8_t kUnlimitedPierce = 255;
constexpr float kVisibleDisplacementSquared = 0.000001f;
constexpr std::uint64_t kPlayerRenderId = 1ull << 60;
constexpr std::uint64_t kEnemyRenderId = 2ull << 60;
constexpr std::uint64_t kProjectileRenderId = 3ull << 60;
constexpr std::uint64_t kAreaRenderId = 4ull << 60;
constexpr std::uint64_t kPickupRenderId = 5ull << 60;

inline std::uint64_t TakeSimulationIdentity(std::uint64_t &next)
{
    if (next == std::numeric_limits<std::uint64_t>::max())
        throw std::overflow_error("Simulation identity exhausted.");
    return next++;
}

inline std::uint64_t NextSimulationSequence(std::uint64_t &value)
{
    if (value == std::numeric_limits<std::uint64_t>::max())
        throw std::overflow_error("Simulation sequence exhausted.");
    return ++value;
}

inline std::uint64_t PendingSimulationSequence(std::uint64_t value)
{
    if (value == std::numeric_limits<std::uint64_t>::max())
        throw std::overflow_error("Simulation sequence exhausted.");
    return value + 1;
}


struct PlayerState
{
    Float2 position{};
    Float2 previous_position{};
    DiscMotion2D tick_motion;
    Float2 aim{0.0f, 1.0f};
    Float2 facing{0.0f, 1.0f};
    Float2 move_target{};
    bool has_move_target{};
    bool move_steering{};
    std::int32_t health{100};
    std::int32_t max_health{100};
    std::uint32_t level{1};
    std::uint32_t experience{};
    std::uint32_t pending_levels{};
    std::uint8_t pending_stat_points{};
    std::uint8_t level_rerolls{3};
    std::uint8_t relic_rerolls{3};
    std::array<std::uint8_t, kStatCount> stats{};
    std::array<SkillKind, kPlayerSkillSlotCount> loadout{SkillKind::Count, SkillKind::Count,
                                     SkillKind::Count, SkillKind::Count};
    std::array<std::uint8_t, kCombatSkillCount> skill_levels{};
    std::array<std::uint8_t, kCombatSkillCount> upgrades{};
    std::array<Tick, kActiveSkillCount> cooldowns{};
    RelicMask relic_mask{};
    Tick next_basic_attack{};
    Tick basic_attack_animation_start{};
    Tick basic_attack_animation_until{};
    std::uint64_t basic_attack_cast_id{};
    Tick basic_attack_release_tick{};
    std::uint64_t basic_sequence{};
    std::uint64_t basic_arrow_sequence{};
    Tick active_basic_empower_until{};
    float movement_since_echo{};
    SkillKind last_active{SkillKind::Count};
    Tick last_active_tick{};
    Tick damage_relic_ready{};
    Tick bleed_heal_ready{};
    std::uint32_t revives_used{};
    Tick revive_invulnerable_until{};
    Tick revive_invulnerable_started{};
    std::uint32_t kill_cooldown_progress{};
    Tick kill_cooldown_window_start{};
    Tick kill_cooldown_window_saved{};
    std::uint32_t combat_hit_progress{};
    std::uint32_t projectile_cadence_progress{};
    std::uint32_t hit_streak_progress{};
    std::uint32_t hit_streak_stacks{};
    Tick hit_streak_until{};
    std::uint32_t boss_pressure_kills{};
    std::uint32_t boss_pressure_charges{};
    std::uint32_t skill_links{};
    Tick pre_damage_guard_ready{};
    Tick pickup_reward_until{};
    std::uint32_t pickup_reward_stacks{};
    Tick low_health_survival_ready{};
    bool charging{};
    SkillKind charging_skill{SkillKind::Count};
    std::uint8_t charging_slot{0xFF};
    Tick charge_start{};
    std::uint64_t charge_cast_id{};
    Tick retreat_until{};
    Float2 retreat_velocity{};
    Tick active_cast_tick{};
    Tick active_animation_start{};
    Tick active_animation_until{};
    float locomotion_blend{};
    Tick movement_stopped_tick{};
    bool locomotion_moving{};
    Tick retreat_followup_tick{};
    Float2 retreat_followup_direction{};
    std::uint64_t retreat_followup_cast{};
    float retreat_power{1.0f};
    std::uint8_t retreat_upgrade_mask{};
    bool retreat_landing_pending{};
    SkillKind forced_move_skill{SkillKind::Count};
    Tick next_active_refund_until{};
    SkillKind next_active_refund_source{SkillKind::Count};
    SkillKind buffered_skill{SkillKind::Count};
    Tick buffered_skill_expires{};
    std::uint8_t buffered_skill_slot{0xFF};

    [[nodiscard]] bool HasBufferedSkillState() const noexcept
    {
        return buffered_skill != SkillKind::Count || buffered_skill_expires != 0 ||
            buffered_skill_slot != 0xFF;
    }
    void ClearBufferedSkill() noexcept
    {
        buffered_skill = SkillKind::Count;
        buffered_skill_expires = 0;
        buffered_skill_slot = 0xFF;
    }
};

enum class AreaKind : std::uint8_t
{
    Damage,
    Slow,
    Trap,
    EnemyDamage,
};

struct AreaActor
{
    EntityId id{};
    AreaKind kind{AreaKind::Damage};
    EffectSource source{};
    std::uint8_t upgrade_mask{};
    Float2 position{};
    Float2 direction{0.0f, 1.0f};
    float radius{};
    float half_length{};
    float effect_radius{};
    std::int32_t damage{};
    StatusPayload on_hit{};
    Tick active_tick{};
    Tick next_tick{};
    Tick expires{};
    Tick interval{};
    std::uint8_t trigger_count{};
    float ring_inner_radius{};
    float ring_outer_radius{};
    float ring_half_width{};
    float safe_gap_degrees{};
    std::uint8_t safe_gap_count{};
    bool dead{};
    Tick pending_start_tick{};
};

struct AreaSpec
{
    AreaKind kind{AreaKind::Damage};
    EffectSource source{};
    std::uint8_t upgrade_mask{};
    Float2 position{};
    Float2 direction{0.0f, 1.0f};
    float radius{};
    float half_length{};
    float effect_radius{};
    std::int32_t damage{};
    StatusPayload on_hit{};
    Tick activation_delay{};
    Tick duration{};
    Tick interval{30};
};

struct ProjectileSpec
{
    EffectSource source{};
    std::uint8_t upgrade_mask{};
    Float2 position{};
    Float2 direction{};
    std::int32_t damage{};
    bool player_owned{true};
    std::uint64_t homing_target{};
    std::uint64_t source_entity_id{};
};

struct SkillCast
{
    EffectSource source{};
    std::uint8_t upgrades{};
    Tick release_tick{};
    Float2 origin{};

    [[nodiscard]] bool IsEcho() const noexcept { return source.FromRelic(); }
};

struct CastEcho
{
    SkillKind skill{SkillKind::Count};
    RelicKind relic{RelicKind::Count};
    Float2 position{};
    float power{};
};

struct DeferredExplosion
{
    Float2 position{};
    float radius{};
    DamageSpec damage{};
};

struct EnemyPack
{
    Float2 anchor{};
    std::uint32_t remaining{};
};

struct EnemyCensus
{
    std::uint32_t total{};
    std::uint32_t ranged{};
    std::uint32_t suicide{};

    void Add(EnemyKind kind) noexcept
    {
        ++total;
        ranged += kind == EnemyKind::Ranged;
        suicide += kind == EnemyKind::Suicide;
    }
};

enum class ScheduledKind : std::uint8_t
{
    Projectile,
    Explosion,
    Area,
    Volley,
};

struct ChecksumExcludedVisual
{
    std::uint64_t owner_id{};
    Tick started{};
    float fan_angle{};
    UpgradeRef leads_fan{SkillKind::Count, kNoSource};
};

struct ScheduledAction
{
    Tick due{};
    ScheduledKind kind{};
    EffectSource source{};
    std::uint8_t upgrade_mask{};
    Float2 position{};
    Float2 direction{0.0f, 1.0f};
    float damage_coefficient{};
    float radius{};
    float duration{};
    std::uint8_t projectile_count{1};
    ChecksumExcludedVisual visual{};
    std::uint64_t schedule_sequence{};
};

enum class BossActionKind : std::uint8_t
{
    Dash,
    Volley,
    Area,
    Shockwave,
};

struct BossAction
{
    Tick due{};
    Tick animation_started{};
    BossActionKind kind{};
    std::uint64_t boss_id{};
    Float2 position{};
    Float2 direction{};
    float speed{};
    float distance{};
    std::int32_t damage{};
    std::uint8_t projectile_count{};
    float arc_degrees{};
    float angle_offset{};
    float radius{};
    float duration{};
    Tick interval{};
    std::uint8_t safe_gap_count{};
    float safe_gap_degrees{};
    std::uint64_t cast_id{};
    float half_width{};
    Sequence warning_sequence{};
    Tick warning_started{};
    std::uint64_t schedule_sequence{};
};

struct CastHitRecord
{
    std::uint64_t cast_id{};
    std::uint64_t target{};
    std::uint8_t count{};
};

struct AreaHitRecord
{
    std::uint64_t area_id{};
    std::uint64_t target{};
    std::uint8_t count{};
};

struct ActiveWave
{
    Tick start{};
    Tick duration{};
    std::uint16_t total{};
    std::uint16_t emitted{};
};

struct PendingBossSpawn
{
    BossKind kind{};
    Float2 position{};
    Tick due{};
    Sequence warning_sequence{};
    Tick warning_started{};
};

struct PendingEnemySpawn
{
    EnemyKind kind{};
    Float2 position{};
    std::uint64_t random_key{};
    Tick due{};
    Sequence warning_sequence{};
    Tick warning_started{};
};

inline float LengthSquared(Float2 value) noexcept
{
    return value.x * value.x + value.y * value.y;
}

inline float Length(Float2 value) noexcept
{
    return std::sqrt(LengthSquared(value));
}

inline Float2 Normalize(Float2 value, Float2 fallback = {0.0f, 1.0f}) noexcept
{
    const auto length = Length(value);
    if (length <= 0.00001f)
    {
        return fallback;
    }
    return {value.x / length, value.y / length};
}

inline Float2 Add(Float2 left, Float2 right) noexcept
{
    return {left.x + right.x, left.y + right.y};
}

inline Float2 Subtract(Float2 left, Float2 right) noexcept
{
    return {left.x - right.x, left.y - right.y};
}

inline Float2 Multiply(Float2 value, float scalar) noexcept
{
    return {value.x * scalar, value.y * scalar};
}

inline Float2 Rotate(Float2 value, float degrees) noexcept
{
    const auto radians = degrees * kPi / 180.0f;
    const auto sine = std::sin(radians);
    const auto cosine = std::cos(radians);
    return {value.x * cosine + value.y * sine,
            -value.x * sine + value.y * cosine};
}

inline float DistanceSquared(Float2 left, Float2 right) noexcept
{
    return LengthSquared(Subtract(left, right));
}

constexpr RelicMask RelicBit(RelicKind relic) noexcept
{
    return RelicMask{1} << static_cast<unsigned>(relic);
}

inline bool HasRelic(RelicMask mask, RelicKind relic) noexcept
{
    return (mask & RelicBit(relic)) != 0;
}

inline std::int32_t RoundDamage(float value) noexcept
{
    return std::max(1, static_cast<std::int32_t>(std::floor(value + 0.5f)));
}

inline std::int32_t RoundFinalDamage(float value, const SimulationRules &rules) noexcept
{
    return std::max(rules.stats.combat.minimum_final_damage,
                    static_cast<std::int32_t>(std::floor(value + 0.5f)));
}

inline std::uint32_t ExperienceForLevel(const SimulationRules &rules,
                                        std::uint32_t level) noexcept
{
    const auto offset = level > 0 ? static_cast<double>(level - 1u) : 0.0;
    const auto required = static_cast<double>(rules.progression.required_xp_base) +
                          std::floor(static_cast<double>(rules.progression.required_xp_linear) * offset +
                                     static_cast<double>(rules.progression.required_xp_quadratic) *
                                         offset * offset);
    return required <= 0.0
               ? 0u
               : required >= static_cast<double>((std::numeric_limits<std::uint32_t>::max)())
                     ? (std::numeric_limits<std::uint32_t>::max)()
                     : static_cast<std::uint32_t>(required);
}

inline std::uint64_t Mix(std::uint64_t value) noexcept
{
    value += 0x9E3779B97F4A7C15ull;
    value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ull;
    value = (value ^ (value >> 27)) * 0x94D049BB133111EBull;
    return value ^ (value >> 31);
}

inline void HashBytes(GameplayChecksum &hash, const void *data, std::size_t size) noexcept
{
    const auto *bytes = static_cast<const std::byte *>(data);
    for (std::size_t index = 0; index < size; ++index)
    {
        hash ^= std::to_integer<std::uint8_t>(bytes[index]);
        hash *= 1099511628211ull;
    }
}

inline bool SegmentCircle(Float2 from, Float2 to, Float2 center, float radius) noexcept
{
    const auto segment = Subtract(to, from);
    const auto to_center = Subtract(center, from);
    const auto length_squared = LengthSquared(segment);
    const auto interpolation = length_squared > 0.0f
                                   ? std::clamp((to_center.x * segment.x +
                                                 to_center.y * segment.y) /
                                                    length_squared,
                                                0.0f, 1.0f)
                                   : 0.0f;
    return DistanceSquared(Add(from, Multiply(segment, interpolation)), center) <=
           radius * radius;
}

}

#include "simulation_state.hpp"

namespace hs
{

using namespace gameplay_detail;

struct GameSimulation::SimulationWorld
{
    struct ChargeTickState
    {
        Tick maximum{};
        Tick unaccelerated{};
        Tick elapsed{};
    };
    SimulationRules rules{};
    SimulationConfig config{};
    ActorState actors{};
    CombatState combat_state{};
    NavigationState navigation{};
    ProgressionState progression{};
    TelemetryState telemetry{};
    InputFrame current_input{};
    Tick tick{};
    std::uint64_t session_id{};
    Tick growth_ticks{};
    Tick boss_fight_ticks{};
    Sequence event_sequence{};
    std::uint64_t next_entity_id{1};
    std::uint64_t next_enemy_random_key{1};
    std::uint64_t next_cast_id{1};
    std::uint64_t next_enemy_attack_id{1};
    std::uint64_t damage_sequence{};
    float spawn_accumulator{};
    GameplayChecksum checksum{};
    SessionPhase session_phase{SessionPhase::Playing};
    bool initialized{};
    bool final_boss_spawned{};
    std::uint8_t selection_input_guard_frames{};
    bool selection_waiting_for_release{};
    SimulationPhaseId pipeline_phase{SimulationPhaseId::GameplayHash};

    struct ObservationState
    {
        bool small_facts_dirty{true}, checksum_dirty{true};
    };
    mutable ObservationState observation;
    struct SmallReadFacts
    {
        SessionProbe session;
        PlayerView player;
        float effective_attack{}, effective_attack_speed{}, effective_move_speed{}, effective_magnet_radius{};
        float charge_range{}, charge_radius{}, charge_ratio{};
        Tick charge_normal_ready_tick{};
        std::array<SkillRuntimeView, kCombatSkillCount> skills{};
        std::array<WaveView, 5> waves{};
        std::size_t enemies{}, projectiles{}, areas{}, pickups{}, mini_bombs{}, spawn_warnings{}, deliveries{};
    };
    mutable SmallReadFacts read_facts;
    void InitializeContentReadFacts();
    void RefreshSmallReadFacts() const;
    SessionProbe BuildSessionProbe() const;
    TickReadView MakeTickReadView() const;

    SimulationWorld();
    void UpdateChecksum()
    {
        if (config.capture_checksums && observation.checksum_dirty) checksum = CalculateChecksum();
        if (!config.capture_checksums) checksum = 0;
        observation.checksum_dirty = false;
    }
    BalanceTelemetry &Metrics() noexcept { return telemetry.Metrics(); }
    const BalanceTelemetry &Metrics() const noexcept { return telemetry.Metrics(); }
    void InitializePlayerState();
    bool ApplyUiAction(const UiAction &action);
    void RebuildNavigation();
    std::span<const ArenaObstacle2D> ArenaObstacles() const noexcept
    {
        return {rules.arena_obstacles.data(), rules.arena_obstacle_count};
    }
    std::span<const ArenaObstacle2D> EnemyObstacles(ConstEnemyRow enemy) const noexcept
    {
        if (enemy.life.boss && tick < enemy.action.dash_until) return {};
        return ArenaObstacles();
    }
    std::uint64_t Random(std::uint64_t entity, std::uint64_t purpose) const noexcept;
    float RandomUnit(std::uint64_t entity, std::uint64_t purpose) const noexcept;
    EntityId AllocateEntityId();
    float EffectiveAttack() const noexcept;
    [[nodiscard]] float StatusAttack(const EffectSource &source) const noexcept
    {
        return EffectiveAttack() * source.power;
    }
    float EffectiveMoveSpeed() const noexcept;
    float EffectiveAttackSpeed() const noexcept;
    [[nodiscard]] const SkillDefinition &Skill(SkillKind skill) const noexcept
    {
        return rules.skills[static_cast<std::size_t>(skill)];
    }
    [[nodiscard]] bool OwnsRelic(RelicKind relic) const noexcept
    {
        return HasRelic(actors.player.relic_mask, relic);
    }
    [[nodiscard]] std::int32_t AttackDamage(float coefficient) const noexcept
    {
        return RoundFinalDamage(EffectiveAttack() * coefficient, rules);
    }
    [[nodiscard]] std::int32_t EffectDamage(const EffectSource &source, float coefficient) const noexcept
    {
        return AttackDamage(coefficient * source.power);
    }
    [[nodiscard]] bool CanResplit(const EffectSource &source) const noexcept
    {
        return source.IsHit() && source.generation <= rules.stats.combat.resplit_generations;
    }
    [[nodiscard]] std::uint8_t InheritedUpgrades(const EffectSource &child, std::uint8_t mask) const noexcept
    {
        if (!CanResplit(child)) return 0;
        const auto inherited = mask & ResplitUpgrades(child.skill);
        return static_cast<std::uint8_t>(child.Upgrade().Valid() ? inherited & ~child.Upgrade().Bit() : inherited);
    }
    [[nodiscard]] bool ProjectileBudgetSpent() const noexcept
    {
        return actors.projectiles.size() + actors.pending_projectile_spawns.size() >=
               rules.stats.combat.projectile_limit;
    }
    [[nodiscard]] float PickupRewardBonus() const noexcept
    {
        return tick < actors.player.pickup_reward_until
                   ? rules.relics.pickup_reward.attack_power_fraction_per_stack *
                         static_cast<float>(actors.player.pickup_reward_stacks)
                   : 0.0f;
    }
    void RecordUpgradeEffect(UpgradeRef upgrade, UpgradeEffectMetric metric,
                             std::uint64_t amount = 1) noexcept;
    void RecordRelicEffect(RelicKind relic, UpgradeEffectMetric metric,
                           std::uint64_t amount = 1) noexcept;
    void RecordUpgradeRelicSynergy(UpgradeRef upgrade, RelicKind relic,
                                   UpgradeRelicSynergyMetric metric,
                                   std::uint64_t amount = 1) noexcept;
    void RecordBleedRelicSynergy(ConstEnemyRow enemy, RelicKind relic,
                                 UpgradeRelicSynergyMetric metric,
                                 std::uint64_t amount = 1) noexcept;
    void RecordUpgradeDamage(UpgradeRef upgrade, std::uint64_t amount) noexcept;
    void RecordUpgradeDisplacement(UpgradeRef upgrade, Float2 before, Float2 after) noexcept;
    void QueueEnemyDisplacement(EnemyRow enemy, Float2 displacement) noexcept;
    static bool HoldsSelfDestructWindup(ConstEnemyRow enemy) noexcept;
    float EffectiveMagnetRadius() const noexcept;
    static std::size_t EnemyTelemetryIndex(ConstEnemyRow enemy) noexcept;
    float CooldownReduction() const noexcept;
    Tick EffectiveCooldownTicks(SkillKind skill, float reduction) const noexcept;
    void StartSkillCooldown(SkillKind skill) noexcept;
    std::optional<EnemyRow> FindEnemy(std::uint64_t id) noexcept;
    std::optional<ConstEnemyRow> FindEnemy(std::uint64_t id) const noexcept;
    void EmitSignal(DomainSignalKind kind, Float2 position,
                    std::uint8_t context = 0);
    void EmitVfx(DomainSignalKind effect, Float2 position,
                 Float2 direction = {0.0f, 1.0f}, float scale = 1.0f,
                 float height = 0.3f, std::uint8_t context = 0,
                 std::uint64_t source_entity_id = 0,
                 DomainSignalGeometry geometry = {});
    void EmitVfxLine(DomainSignalKind effect, Float2 start, Float2 end,
                     float height = 0.75f);
    void EmitUpgradeVisual(UpgradeRef upgrade, UpgradeVisualStage stage,
                           Float2 position, Float2 direction,
                           std::uint64_t cast_id, std::uint64_t owner_id,
                           DomainSignalGeometry geometry = {});
    void EmitUpgradeSpawnVisual(UpgradeRef upgrade, ConstProjectileRow projectile);
    void SpawnEnemy(EnemyKind kind, Float2 position,
                    std::uint64_t random_key = 0);
    void QueueEnemySpawn(EnemyKind kind, std::uint64_t random_key);
    void SpawnBoss(BossKind kind, Tick warning_ticks);
    void CommitBossSpawns();
    void CommitDelayedEnemySpawns();
    void SpawnPickup(PickupKind kind, Float2 position, std::uint32_t value);
    [[nodiscard]] static EffectSource EnemyAttackSource(ConstEnemyRow enemy) noexcept
    {
        return EffectSource::Enemy(static_cast<std::uint8_t>(EnemyTelemetryIndex(enemy)),
                                   enemy.action.attack_cast_id);
    }
    ProjectileRow FireProjectile(const ProjectileSpec &spec);
    std::optional<ProjectileRow> FireTrackingArrow(const EffectSource &source, Float2 position,
                                                   ConstEnemyRow target, float damage_coefficient,
                                                   std::uint8_t upgrade_mask = 0);
    AreaActor &SpawnArea(const AreaSpec &spec);
    void ScheduleAction(const ScheduledAction &action);
    void QueueDamage(std::uint64_t target, const DamageSpec &spec);
    void QueueAreaDamage(Float2 position, float radius, const DamageSpec &spec);
    void ReleaseDeferredExplosions();
    [[nodiscard]] float AreaResonanceBonus(std::size_t enemies) const noexcept;
    [[nodiscard]] std::size_t CountEnemiesInArea(const AreaActor &area);
    void QueuePlayerDamage(const PlayerDamageSpec &spec);
    void StartSession();
    bool ProcessInput();
    void CastBasicAttack();
    bool CastSkill(SkillKind skill);
    void LaunchSkill(const SkillCast &cast);
    void LaunchChargedShot(const SkillCast &cast, float charge_ratio);
    void QueueCastEcho(SkillKind skill, RelicKind relic, Float2 position, float power);
    void ExecuteCastEchoes();
    [[nodiscard]] Float2 SkillTarget(SkillKind skill, Float2 origin) const noexcept;
    void ScheduleSkillProjectile(const SkillCast &cast);
    void ScheduleFanArrow(ScheduledAction arrow, UpgradeRef fan, std::uint32_t index,
                          Float2 forward, float angle);
    void CastPiercingShot(const SkillCast &cast);
    void CastMultiShot(const SkillCast &cast);
    void CastArrowRain(const SkillCast &cast);
    void CastTrap(const SkillCast &cast);
    void CastRetreatShot(const SkillCast &cast);
    void BeginForcedMove(SkillKind skill, const SkillCast &cast,
                         float forward_distance, Tick duration);
    void CompleteActiveSkill(SkillKind skill, std::size_t cooldown_index, std::uint64_t cast_id);
    bool TryBeginSkill(SkillKind skill);
    void ConsumeBufferedSkill();
    void ReleaseChargedShot();
    void CollectEnemies(Float2 position, float radius, EnemyQuery &query) const;
    void CollectEnemies(Float2 minimum, Float2 maximum, EnemyQuery &query,
                        bool canonical_order = true) const;
    void CollectEnemiesWithin(Float2 position, float radius, EnemyQuery &query) const;
    std::optional<EnemyRow> NearestEnemy(Float2 position, float radius,
                            std::span<const std::uint64_t> excluded = {});
    std::optional<ConstEnemyRow> NearestEnemy(Float2 position, float radius) const;
    void RunPipeline();
    void CastAttackPhase();
    void ExecuteBossActions();
    void ExecuteBossAction(const BossAction &action, EnemyRow boss);
    void ExecuteScheduledActions();
    void ReleaseScheduledProjectile(const ScheduledAction &action);
    void ReleaseMultiShotVolley(const ScheduledAction &action);
    void ReleaseScheduledExplosion(const ScheduledAction &action);
    void MovementPhase();
    void SpatialGridPhase();
    bool AlreadyHit(ConstProjectileRow projectile, std::uint64_t target) const noexcept;
    void RecordHit(ProjectileRow projectile, std::uint64_t target);
    std::uint8_t IncrementCastHit(std::uint64_t cast, std::uint64_t target);
    std::uint8_t IncrementAreaHit(std::uint64_t area, std::uint64_t target);
    CastRuntime &FindOrCreateCastRuntime(std::uint64_t cast, SkillKind skill);
    CastRuntime *FindCastRuntime(std::uint64_t cast) noexcept;
    bool OnProjectileHit(ProjectileRow projectile, EnemyRow enemy,
                         Float2 contact_position);
    void QueueProjectileHitDamage(ProjectileRow projectile, EnemyRow enemy,
                                  std::uint8_t cast_hit, Float2 contact_position);
    void ApplyProjectileHitUpgrades(ProjectileRow projectile, EnemyRow enemy, CastRuntime &runtime);
    void OnBasicAttackHit(ProjectileRow projectile, EnemyRow enemy);
    void OnPiercingShotHit(ProjectileRow projectile, EnemyRow enemy, CastRuntime &runtime);
    void OnMultiShotHit(ProjectileRow projectile, EnemyRow enemy, CastRuntime &runtime);
    void OnChargedShotHit(ProjectileRow projectile, EnemyRow enemy, CastRuntime &runtime);
    void OnExplosiveArrowHit(ProjectileRow projectile, EnemyRow enemy);
    void OnRetreatShotHit(ProjectileRow projectile, EnemyRow enemy, CastRuntime &runtime);
    void StrikeInsteadOfSplit(ConstEnemyRow enemy, const EffectSource &source, float damage_coefficient,
                              std::uint32_t arrows);
    void StrikeInsteadOfRelease(const ScheduledAction &action, std::uint32_t arrows);
    void TriggerUpgradeExplosion(const EffectSource &source, Float2 position, float radius,
                                 float damage_coefficient, DomainSignalKind visual, std::uint64_t owner_id);
    void EmitProjectileImpact(ConstProjectileRow projectile, ConstEnemyRow enemy, Float2 contact_position);
    [[nodiscard]] bool RedirectRicochet(ProjectileRow projectile, EnemyRow enemy, CastRuntime &runtime);
    std::optional<EnemyRow> FindRicochetTarget(ConstProjectileRow projectile);
    void ReduceCooldownOnRicochet(std::uint64_t cast_id, CastRuntime &runtime);
    void BeginRicochetReturn(ProjectileRow projectile);
    void OnProjectileRangeEnd(ProjectileRow projectile);
    void ExplodeProjectile(ProjectileRow projectile);
    void PullIntoExplosion(ConstProjectileRow projectile);
    void ApplyExplosiveArrowUpgrades(ConstProjectileRow projectile);
    void OnSkillKill(EnemyRow enemy, CastRuntime &runtime);
    void OnChargedShotKill(CastRuntime &runtime);
    void OnRicochetArrowKill(ConstEnemyRow enemy, CastRuntime &runtime);
    void OnArrowRainKill(ConstEnemyRow enemy, CastRuntime &runtime);
    void OnTrapKill(ConstEnemyRow enemy, CastRuntime &runtime);
    void SweepProjectile(ProjectileRow projectile, float largest_enemy_radius);
    void HitPlayer(ProjectileRow projectile, Float2 contact_position);
    void AreaTickPhase();
    void TickEnemyArea(const AreaActor &area);
    void TickTrap(AreaActor &area);
    void TickSlowArea(const AreaActor &area);
    void TickArrowRain(const AreaActor &area);
    void TickDamageArea(const AreaActor &area);
    void SpawnPendingFireAreas();
    template <typename Visitor>
    void ForEachEnemyInArea(const AreaActor &area, Visitor &&visitor);
    Float2 PullEnemy(EnemyRow enemy, Float2 center, float maximum_distance, UpgradeRef upgrade);
    void EmitSelfDestructFuse(DomainSignalKind kind, ConstEnemyRow enemy);
    [[nodiscard]] bool AdvanceSelfDestructFuse(EnemyRow enemy, float player_distance);
    void CollisionHitPhase();
    void ApplyBleed(EnemyRow enemy, float attack, std::uint32_t stacks, const EffectSource &source);
    void ApplyBurn(EnemyRow enemy, float attack, Tick duration, const EffectSource &source);
    void ApplyBurnIfAbsent(EnemyRow enemy, const EffectSource &source);
    void ApplySlow(EnemyRow enemy, float reduction, Tick duration, const EffectSource &source);
    void ApplyMark(EnemyRow enemy, UpgradeRef upgrade, float damage_coefficient, Tick duration);
    void DamageStatusPhase();
    void TickStatusDamage();
    void ResolvePlayerDamage(DamageCommand event);
    void ResolveEnemyDamage(EnemyRow enemy, const DamageCommand &event);
    [[nodiscard]] std::int32_t AmplifyEnemyDamage(EnemyRow enemy, const DamageCommand &event);
    [[nodiscard]] bool RecordPickupAmplification(const DamageCommand &event, std::int32_t health_before,
                                                 std::int32_t applied_damage);
    void RecordEnemyDamage(ConstEnemyRow enemy, const DamageCommand &event, std::int32_t applied_damage);
    void ApplyHitStatuses(EnemyRow enemy, const DamageCommand &event);
    void DetonateMark(EnemyRow enemy, const DamageCommand &event);
    std::uint64_t Heal(std::int32_t amount, bool emit_signal = true);
    void CancelChargedShot(bool released = false) noexcept;
    void CancelPendingBasicAttack();
    [[nodiscard]] ChargeTickState ChargeTicks() const noexcept;
    std::uint32_t EnemyExperience(ConstEnemyRow enemy) const noexcept;
    void HandleEnemyDeath(EnemyRow enemy);
    void EmitEnemyDeath(EnemyRow enemy);
    void RecordEnemyKill(ConstEnemyRow enemy);
    void DropMidBossRewards(ConstEnemyRow enemy);
    void DropNormalEnemyRewards(ConstEnemyRow enemy);
    void BeginFinalBossPhaseTwo(EnemyRow enemy);
    void DeathDropPhase();
    void CollectPickup(PickupActor &pickup);
    SkillTagMask BuildTags() const;
    void WeightedShuffle(std::vector<CardView> &candidates,
                         std::uint64_t sequence, std::uint64_t purpose);
    void GenerateLevelCards(bool exclude_current = false);
    void GuardSelectionInput();
    void ContinueLevelProgression();
    void GenerateRelicCards(bool exclude_current = false);
    bool SelectCard(std::size_t index, bool continue_progression = true);
    bool AssignStat(StatKind stat, bool continue_progression = true);
    void AssignAutomaticStats(bool continue_progression = true);
    void XpCardPhase();
    void CommitSpawnBarrier();
    void CommitAbilitySpawnBarrier();
    void CommitCleanupBarrier();
    void RetireBalanceHitCauses();
    GameplayChecksum CalculateChecksum() const;
    [[nodiscard]] EnemyView EnemyReadView(ConstEnemyRow enemy) const;
    [[nodiscard]] float BossProjectileRange() const { return rules.boss_common.projectile_range; }
    [[nodiscard]] BossActionView BossActionReadView(const BossAction &action) const;
    std::uint64_t ReduceActiveCooldowns(Tick reduction) noexcept;
    void EmitRelicCue(RelicKind relic, Float2 position);
    void HandleRadialBasicAttack(Tick release_ticks, std::uint64_t cast_id);
    void HandleMovementEcho(SkillKind skill);
    [[nodiscard]] float AdvanceSkillLinks(SkillKind skill) noexcept;
    void HandleAlternatingSkills(std::size_t cooldown_index);
    void HandleDamageKnockback();
    void HandleCombatHitChain(Float2 center, const DamageCommand &event);
    void HandleProjectileCadenceReward(const EffectSource &source);
    std::int32_t ApplyIncomingDamageRelics(std::int32_t amount);
    void HandleHitStreakReward(const DamageCommand &event);
    [[nodiscard]] std::uint32_t HitStreakPierce() const noexcept;
    void HandleBossPressureKill();
    void HandlePickupReward();
    void HandleBleedBurnExplosion(EnemyRow enemy, const EffectSource &burn);
    void FireRelicTrackingArrow(const EffectSource &source, Float2 position, ConstEnemyRow target,
                                float damage_multiplier, std::uint8_t upgrade_mask = 0);
    void HandleDifferentSkillTracker(EnemyRow enemy,
                                     const DamageCommand &event);
    void HandleKillCooldownSurge();
    void HandleKillTracker(EnemyRow enemy);
    void HandleCorpseExplosion(ConstEnemyRow enemy);
    void HandleBleedKillHeal(ConstEnemyRow enemy);
    void HandleBurnPropagation(ConstEnemyRow enemy);
    bool HandleOnceRevive();
    void DispatchBasicAttackRules(Tick release_ticks, std::uint64_t cast_id);
    void DispatchAbilityRules(SkillKind skill, std::size_t cooldown_index);
    void DispatchPlayerDamagedRules();
    void DispatchAfterDamageRules(EnemyRow enemy, const DamageCommand &event);
    void DispatchEnemyBurnedRules(EnemyRow enemy, const EffectSource &burn);
    void DispatchEnemyKilledRules(EnemyRow enemy);
    bool DispatchPlayerDeathRules();
    void SessionTimerPhase();
    const SpawnStage &CurrentSpawnStage() const noexcept;
    Float2 SpawnPosition(std::uint64_t salt, float spawn_radius, bool &used_fallback) const noexcept;
    [[nodiscard]] bool SpawnPointAllowed(Float2 position, float spawn_radius) const noexcept;
    [[nodiscard]] EnemyCensus CountNormalEnemies() const noexcept;
    EnemyKind ChooseEnemyKind(std::uint64_t salt, const SpawnStage &stage, EnemyCensus &census) const noexcept;
    void ReplenishEnemies(const SpawnStage &stage, EnemyCensus &census);
    void SpawnPackMember(const SpawnStage &stage, EnemyCensus &census);
    void SpawnPhase();
    float SlowMultiplier(ConstEnemyRow enemy) const;
    void BossAi(EnemyRow boss);
    void AiIntentPhase();
};

}
