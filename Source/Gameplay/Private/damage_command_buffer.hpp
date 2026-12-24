#pragma once

#include "effect_source.hpp"

#include <hs/game_domain/game_types.hpp>

#include <algorithm>
#include <cstdint>
#include <tuple>
#include <utility>
#include <vector>

namespace hs::gameplay_detail
{

inline constexpr std::uint64_t kPlayerDamageTarget = 0;

struct DamageCommand
{
    std::uint64_t sequence{};
    std::uint64_t target{};
    std::int32_t amount{};
    EffectSource source{};
    StatusPayload status{};
    DamageAmplification amplification{};
    AreaContact area{};
    float area_resonance{};
    Float2 incoming_direction{};
    Float2 impact_position{};
    bool shockwave_contact{};
};

struct DamageCommandBuffer
{
    struct SortKey { std::uint64_t target, sequence; std::size_t index; };
    std::vector<DamageCommand> commands;
    std::vector<SortKey> sort_keys;
    std::vector<DamageCommand> sorted_commands;

    void Reserve(std::size_t count)
    {
        commands.reserve(count);
        sort_keys.reserve(count);
        sorted_commands.reserve(count);
    }
    void Enqueue(DamageCommand command) { commands.push_back(std::move(command)); }
    void SortByTargetAndSequence()
    {
        sort_keys.clear();
        for (std::size_t index = 0; index < commands.size(); ++index)
            sort_keys.push_back({commands[index].target, commands[index].sequence, index});
        std::ranges::sort(sort_keys, [](const SortKey &left, const SortKey &right) {
            return std::tie(left.target, left.sequence) <
                   std::tie(right.target, right.sequence);
        });
        sorted_commands.clear();
        for (const auto &key : sort_keys) sorted_commands.push_back(commands[key.index]);
        commands.swap(sorted_commands);
    }
    void Clear() noexcept { commands.clear(); }
};

}
