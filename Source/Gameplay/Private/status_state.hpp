#pragma once

#include "effect_source.hpp"

#include <hs/game_domain/game_types.hpp>

#include <array>
#include <algorithm>
#include <optional>
#include <span>
#include <vector>

namespace hs::gameplay_detail
{

struct SlowEffect
{
    float reduction{};
    Tick expires{};
    EffectSource source{};
};

struct BleedEffect
{
    float attack_snapshot{};
    Tick expires{};
    Tick next_tick{};
    EffectSource source{};
};

struct BurnEffect
{
    float attack_snapshot{};
    Tick expires{};
    Tick next_tick{};
    EffectSource source{};
};

struct StatusState
{
    std::vector<SlowEffect> slows;
    std::array<BleedEffect, 5> bleeds{};
    std::uint8_t bleed_count{};
    std::optional<BurnEffect> burn;

    void AddBleed(const BleedEffect &effect, std::size_t maximum_stacks)
    {
        if (bleed_count < maximum_stacks) bleeds[bleed_count++] = effect;
        else *std::ranges::min_element(std::span(bleeds).first(bleed_count),
                                       {}, &BleedEffect::expires) = effect;
    }
};

}
