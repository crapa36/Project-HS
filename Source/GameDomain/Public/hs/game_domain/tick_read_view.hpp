#pragma once

#include <hs/game_domain/game_read_model.hpp>
#include <hs/game_domain/domain_signal.hpp>
#include <cassert>
#include <cstddef>
#include <iterator>
#include <optional>
#include <span>
#include <utility>

namespace hs
{
// A small semantic value; its history points directly into the scoped actor owner.
struct ProjectileReadValue
{
    EntityId id{};
    bool player_owned{};
    Float2 position{};
    Float2 velocity{};
    Tick spawned_tick{};
    SkillKind skill{SkillKind::BasicAttack};
    bool dead{};
    float radius{};
    float charge_ratio{};
    EffectOrigin origin{EffectOrigin::Original};
    std::uint8_t source_upgrade{0xFF};
    Float2 previous_position{};
    float remaining_range{};
    std::uint64_t cast_id{};
    std::uint8_t source_relic{0xFF};
    std::uint8_t source_enemy{0xFF};
    bool returning{};
    bool homing{};
    Tick return_started_tick{};
    Float2 return_start_position{};
    std::uint8_t upgrade_mask{};
    std::span<const Tick> bleed_extend_ticks;
    Float2 launch_position{};
};

// Concrete semantic readers use fixed accessors into Gameplay's actual private groups.
// They own no actor array and expose no private status/attribution container.
template <typename Value> class TickRows
{
  public:
    using Read = bool (*)(const void *, std::size_t, Value &);
    TickRows() = default;
    TickRows(const void *owner, std::size_t stored, std::size_t visible, Read read) noexcept
        : owner_(owner), stored_(stored), visible_(visible), read_(read) {}
    class Iterator
    {
      public:
        using value_type = Value;
        using difference_type = std::ptrdiff_t;
        using iterator_concept = std::input_iterator_tag;
        using iterator_category = std::input_iterator_tag;
        using reference = const Value &;
        using pointer = const Value *;
        // The reference/pointer belongs to this iterator and expires at increment or destruction.
        Iterator() = default;
        Iterator(const TickRows &rows, std::size_t index) : rows_(&rows), index_(index) { Seek(); }
        reference operator*() const { assert(value_); return *value_; }
        pointer operator->() const { assert(value_); return &*value_; }
        Iterator &operator++() { ++index_; Seek(); return *this; }
        Iterator operator++(int) { auto old = *this; ++*this; return old; }
        friend bool operator==(const Iterator &a, const Iterator &b) noexcept
        { return a.rows_ == b.rows_ && a.index_ == b.index_; }
      private:
        void Seek()
        {
            value_.reset();
            while (rows_ && index_ < rows_->stored_)
            {
                value_.emplace();
                if (rows_->read_(rows_->owner_, index_, *value_)) return;
                value_.reset(); ++index_;
            }
        }
        const TickRows *rows_{};
        std::size_t index_{};
        std::optional<Value> value_;
    };
    Iterator begin() const { return {*this, 0}; }
    Iterator end() const { return {*this, stored_}; }
    std::size_t size() const noexcept { return visible_; }
    bool empty() const noexcept { return visible_ == 0; }
  private:
    const void *owner_{};
    std::size_t stored_{}, visible_{};
    Read read_{};
};

// Live enemies in storage order, materialized once per world change by Gameplay.
using EnemyReadColumns = std::span<const EnemyView>;
using ProjectileReadColumns = TickRows<ProjectileReadValue>;

struct SessionSummaryReadView
{
    const std::uint64_t &direct_damage, &derived_damage, &damage_over_time;
    const decltype(SessionSummaryView::upgrade_damage) &upgrade_damage;
    const decltype(SessionSummaryView::relic_damage) &relic_damage;
    const decltype(SessionSummaryView::relic_triggers) &relic_triggers;
    const decltype(SessionSummaryView::relic_kills) &relic_kills;
    const decltype(SessionSummaryView::relic_effects) &relic_effects;
};

// Every reference/range expires with GameSimulation's scoped read lease.
// Only immutable content may be leased across a thread boundary.
struct TickReadView
{
    Tick tick{};
    GameplayChecksum checksum{};
    std::uint64_t seed{};
    const SessionProbe &session;
    const PlayerView &player;
    EnemyReadColumns enemies;
    ProjectileReadColumns projectiles;
    TickRows<AreaView> areas;
    TickRows<PickupView> pickups;
    TickRows<BossActionView> boss_actions;
    float effective_attack{}, effective_attack_speed{}, effective_move_speed{}, effective_magnet_radius{};
    float arena_half_extent{};
    const ArenaBoundary &arena_boundary;
    std::span<const ArenaObstacle2D> arena_obstacles;
    float charge_range{}, charge_radius{};
    Tick charge_normal_ready_tick{};
    float charge_ratio{};
    std::span<const SkillRuntimeView> skills;
    std::span<const WaveView> waves;
    SessionSummaryReadView summary;
    std::uint64_t session_id{};
    TickRows<MiniBombView> mini_bombs;
    TickRows<SpawnWarningView> spawn_warnings;
    TickRows<ScheduledAreaDeliveryView> scheduled_area_deliveries;
    std::span<const BossDeathVisualView> boss_death_visuals;
    std::span<const DomainSignal> domain_signals;
};

} // namespace hs
