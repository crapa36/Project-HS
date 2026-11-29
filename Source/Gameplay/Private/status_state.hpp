#pragma once

#include <hs/game_domain/game_types.hpp>

#include <array>
#include <algorithm>
#include <optional>
#include <span>
#include <vector>

namespace hs::gameplay_detail
{

// Absent upgrade/relic/enemy source index, shared by combat, status and telemetry rows.
inline constexpr std::uint8_t kNoSource = 0xFF;

struct SlowEffect
{
    float reduction{};
    Tick expires{};
    SkillKind source_skill{SkillKind::Count};
    std::uint8_t source_upgrade{kNoSource};
    std::uint8_t source_relic{kNoSource};
};

struct BleedEffect
{
    float attack_snapshot{};
    Tick expires{};
    Tick next_tick{};
    SkillKind source_skill{SkillKind::BasicAttack};
    std::uint8_t source_upgrade{kNoSource};
    std::uint8_t source_relic{kNoSource};
};

struct BurnEffect
{
    float attack_snapshot{};
    Tick expires{};
    Tick next_tick{};
    SkillKind source_skill{SkillKind::BasicAttack};
    bool propagated{};
    std::uint8_t source_upgrade{kNoSource};
    std::uint8_t source_relic{kNoSource};
};

struct StatusState
{
    std::vector<SlowEffect> slows;
    std::array<BleedEffect, 5> bleeds{};
    std::uint8_t bleed_count{};
    std::optional<BurnEffect> burn;

    // maximum_stacks is already clamped to [1, bleeds.size()] by the caller.
    void AddBleed(const BleedEffect &effect, std::size_t maximum_stacks)
    {
        if (bleed_count < maximum_stacks) bleeds[bleed_count++] = effect;
        else *std::ranges::min_element(std::span(bleeds).first(bleed_count),
                                       {}, &BleedEffect::expires) = effect;
    }
};

} // namespace hs::gameplay_detail
