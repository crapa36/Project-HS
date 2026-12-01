#pragma once

#include <span>
#include <unordered_map>

namespace hs
{

using namespace gameplay_detail;

struct ActorState
{
    PlayerState player{};
    // Tick-indexed ring, including tick zero; bounded by the authored echo age.
    std::vector<Float2> player_position_history;
    EnemyStore enemies;
    ProjectileStore projectiles;
    std::vector<AreaActor> areas;
    std::vector<PickupActor> pickups;
    EnemyStore pending_enemy_spawns;
    ProjectileStore pending_projectile_spawns;
    std::vector<AreaActor> pending_area_spawns;
};

struct CombatState
{
    struct HitKeyHash
    {
        std::size_t operator()(const std::pair<std::uint64_t, std::uint64_t> &key) const noexcept
        {
            const auto mix = [](std::uint64_t value) {
                value += 0x9e3779b97f4a7c15ull;
                value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
                value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
                return value ^ (value >> 31);
            };
            return static_cast<std::size_t>(mix(key.first ^ mix(key.second)));
        }
    };
    using HitIndex = std::unordered_map<std::pair<std::uint64_t, std::uint64_t>,
                                       std::size_t, HitKeyHash>;
    DamageCommandBuffer combat;
    std::vector<ScheduledAction> scheduled_actions;
    std::uint64_t next_scheduled_sequence{};
    bool scheduled_actions_dirty{};
    std::vector<BossAction> boss_actions;
    std::uint64_t next_boss_schedule_sequence{};
    bool boss_actions_dirty{};
    std::vector<CastHitRecord> cast_hits;
    std::vector<AreaHitRecord> area_hits;
    // Derived lookup only; authoritative traversal and checksums use the vectors above.
    HitIndex cast_hit_index, area_hit_index;
    std::vector<std::uint64_t> live_area_ids;
    std::vector<CastRuntime> cast_runtimes;
    std::unordered_map<std::uint64_t, std::size_t> cast_runtime_index;
    CastCleanupMembership cast_cleanup;
    std::vector<DomainSignal> domain_signals;
    // Derived lookup only: rows of domain_signals pushed during `tick` whose
    // kind matches. Kind and tick never change after a push, so these rows are
    // a superset of every same-tick signal of that kind; callers recheck the
    // full predicate on the signal itself.
    struct TickSignalRows
    {
        Tick tick{};
        std::vector<std::size_t> rows;
        std::span<const std::size_t> For(Tick current) const noexcept
        {
            return tick == current ? std::span<const std::size_t>(rows) : std::span<const std::size_t>{};
        }
    };
    TickSignalRows trap_damaged_signal_rows, upgrade_visual_signal_rows;
    void PushDomainSignal(const DomainSignal &signal)
    {
        const auto row = domain_signals.size();
        domain_signals.push_back(signal);
        auto *index = signal.kind == DomainSignalKind::TrapDamaged ? &trap_damaged_signal_rows
                    : signal.kind == DomainSignalKind::UpgradeVisual ? &upgrade_visual_signal_rows
                    : nullptr;
        if (!index) return;
        if (index->tick != signal.tick)
        {
            index->rows.clear();
            index->tick = signal.tick;
        }
        index->rows.push_back(row);
    }
    void ClearDomainSignals() noexcept
    {
        domain_signals.clear();
        trap_damaged_signal_rows.rows.clear();
        upgrade_visual_signal_rows.rows.clear();
    }
    // Presentation metadata only; intentionally excluded from the checksum.
    // Fixed backing avoids allocation/order changes in the death phase. No
    // visual TTL enters Gameplay; Runtime uses the cooked death source clock.
    std::array<BossDeathVisualView, kCosmeticOwnerCapacity> boss_death_visuals{};
    std::size_t boss_death_visual_count{};
    EnemySpatialGrid enemy_grid;
    // Reused as scratch by the const NearestEnemy read overload.
    mutable EnemyQuery nearest_query;
    EnemyQuery area_query, chain_query, collision_query, explosion_query, knockback_query;
    struct ChainCandidate { float distance_squared; std::size_t query_ordinal; };
    std::vector<ChainCandidate> chain_candidates;
    // Transient compact working set for the ordered separation pass; never authoritative.
    std::vector<Float2> separation_positions;
    struct CollisionHit { std::size_t enemy; float time; std::uint64_t id; };
    std::vector<CollisionHit> collision_hits;
    struct PendingFireArea
    {
        Float2 position{};
        std::uint64_t cast_id{};
        SkillKind skill{};
        std::uint8_t source_upgrade{};
    };
    std::vector<PendingFireArea> pending_fire_areas;
};

struct NavigationState
{
    NavigationGrid enemy_navigation;
    NavigationGrid boss_navigation;
    ArenaCollisionCache arena;
    std::pair<int, int> enemy_navigation_target{-1, -1};
    NavigationGrid player_navigation;
    std::pair<int, int> player_navigation_target{-1, -1};
};

struct ProgressionState
{
    PickupWorkOwner pickup_work;
    std::array<CardView, 3> cards{};
    std::uint8_t card_count{};
    std::vector<ActiveWave> waves;
    std::vector<PendingBossSpawn> pending_boss_spawns;
    std::vector<PendingEnemySpawn> pending_enemy_spawns_delayed;
    std::uint32_t normal_chest_kills{};
    std::uint32_t heal_pickup_misses{};
    std::uint32_t magnet_pickup_misses{};
    std::uint64_t level_reroll_sequence{};
    std::uint64_t relic_reroll_sequence{};
};

struct TelemetryState
{
    std::uint32_t kills{};
    std::uint64_t damage_dealt{};
    std::array<std::uint64_t, kCombatSkillCount> damage_by_skill{};
    std::uint64_t damage_taken{};
    std::uint64_t healing{};
    BalanceObserver balance_observer{};

    BalanceTelemetry &Metrics() noexcept { return balance_observer.metrics; }
    const BalanceTelemetry &Metrics() const noexcept { return balance_observer.metrics; }
};

} // namespace hs
