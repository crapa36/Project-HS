#pragma once

#include "upgrade_ids.hpp"

#include <hs/game_domain/game_types.hpp>

#include <array>
#include <cassert>
#include <cstdint>

namespace hs::gameplay_detail
{

struct EffectSource
{
    SkillKind skill{SkillKind::Count};
    EffectOrigin origin{EffectOrigin::Original};
    std::uint8_t upgrade{kNoSource};
    std::uint8_t relic{kNoSource};
    std::uint8_t enemy{kNoSource};
    std::uint8_t generation{};
    float power{1.0f};
    std::uint64_t cast_id{};

    [[nodiscard]] static constexpr EffectSource Cast(SkillKind skill, std::uint64_t cast_id) noexcept
    {
        return {.skill = skill, .cast_id = cast_id};
    }

    [[nodiscard]] static constexpr EffectSource Enemy(std::uint8_t enemy, std::uint64_t cast_id) noexcept
    {
        return {.enemy = enemy, .cast_id = cast_id};
    }

    [[nodiscard]] static constexpr EffectSource EnemyProjectile(std::uint8_t enemy, std::uint64_t cast_id) noexcept
    {
        return {.skill = SkillKind::BasicAttack, .enemy = enemy, .cast_id = cast_id};
    }

    [[nodiscard]] static constexpr EffectSource Echo(SkillKind skill, RelicKind relic, float power,
                                                     std::uint64_t cast_id) noexcept
    {
        return {.skill = skill, .relic = static_cast<std::uint8_t>(relic), .generation = 1,
                .power = power, .cast_id = cast_id};
    }

    [[nodiscard]] static constexpr EffectSource Derived(UpgradeRef upgrade, std::uint64_t cast_id) noexcept
    {
        return Cast(upgrade.skill, cast_id).Child(upgrade);
    }

    [[nodiscard]] constexpr EffectSource Child(UpgradeRef value) const noexcept
    {
        return {.skill = value.skill, .origin = EffectOrigin::Derived, .upgrade = value.index,
                .relic = relic, .generation = NextGeneration(), .power = power, .cast_id = cast_id};
    }

    [[nodiscard]] constexpr EffectSource Child(RelicKind value) const noexcept
    {
        return {.skill = skill, .origin = EffectOrigin::Derived, .upgrade = upgrade,
                .relic = static_cast<std::uint8_t>(value), .generation = NextGeneration(),
                .cast_id = cast_id};
    }

    [[nodiscard]] constexpr EffectSource WithUpgrade(std::uint8_t index) const noexcept
    {
        auto source = *this;
        source.upgrade = index;
        return source;
    }

    [[nodiscard]] constexpr EffectSource WithUpgrade(UpgradeRef value) const noexcept
    {
        assert(value.skill == skill);
        return WithUpgrade(value.index);
    }

    [[nodiscard]] constexpr EffectSource DamageOverTime() const noexcept
    {
        return {.skill = skill, .origin = EffectOrigin::DamageOverTime,
                .upgrade = upgrade, .relic = relic, .generation = generation};
    }

    [[nodiscard]] constexpr UpgradeRef Upgrade() const noexcept { return {skill, upgrade}; }
    [[nodiscard]] constexpr bool IsOriginal() const noexcept { return origin == EffectOrigin::Original; }
    [[nodiscard]] constexpr bool IsHit() const noexcept { return origin != EffectOrigin::DamageOverTime; }
    [[nodiscard]] constexpr bool IsPlayerSkill() const noexcept { return skill < SkillKind::Count; }
    [[nodiscard]] constexpr bool FromRelic() const noexcept { return relic < kRelicCount; }
    [[nodiscard]] constexpr RelicKind Relic() const noexcept { return static_cast<RelicKind>(relic); }
    [[nodiscard]] constexpr bool CountsAsHit() const noexcept { return IsHit() && !FromRelic(); }
    [[nodiscard]] constexpr bool Is(UpgradeRef value) const noexcept { return Upgrade() == value; }

  private:
    [[nodiscard]] constexpr std::uint8_t NextGeneration() const noexcept
    {
        return generation == 0xFF ? generation : static_cast<std::uint8_t>(generation + 1);
    }
};

struct StatusPayload
{
    std::uint8_t bleed_stacks{};
    bool burn{};
    float slow_reduction{};
    Tick slow_duration{};
};

struct DamageAmplification
{
    std::array<std::uint8_t, 3> upgrades{};
    std::array<std::int32_t, 3> damage{};
    std::uint8_t count{};

    void Add(UpgradeRef upgrade, std::int32_t amount) noexcept
    {
        assert(count < damage.size());
        upgrades[count] = upgrade.index;
        damage[count++] = amount;
    }
};

struct AreaContact
{
    std::uint64_t area_id{};
    Float2 position{};
};

struct DamageSpec
{
    std::int32_t amount{};
    EffectSource source{};
    StatusPayload status{};
    DamageAmplification amplification{};
    AreaContact area{};
    float area_resonance{};
};

struct PlayerDamageSpec
{
    std::int32_t amount{};
    EffectSource source{};
    Float2 incoming_direction{};
    Float2 impact_position{};
    bool shockwave_contact{};
};

}
