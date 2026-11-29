#pragma once

#include "status_state.hpp"

#include <hs/game_domain/game_types.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <tuple>
#include <utility>
#include <vector>

namespace hs::gameplay_detail
{

struct DamageCommand
{
    std::uint64_t sequence{};
    std::uint64_t target{};
    std::int32_t amount{};
    SkillKind skill{SkillKind::BasicAttack};
    EffectOrigin origin{EffectOrigin::Original};
    std::uint64_t cast_id{};
    std::uint8_t source_upgrade{kNoSource};
    std::uint8_t source_relic{kNoSource};
    std::uint8_t source_enemy{kNoSource};
    std::uint8_t bleed_stacks{};
    bool burn{};
    float slow_reduction{};
    Tick slow_duration{};
    std::array<std::uint8_t, 3> amplified_upgrades{};
    std::array<std::int32_t, 3> amplified_damage{};
    std::uint8_t amplified_count{};
    std::uint64_t originating_area_id{};
    // Captured contact data only; damage ordering and GameplayChecksum exclude it.
    Float2 incoming_direction{};
    Float2 impact_position{};
    bool shockwave_contact{};
};

struct DamageCommandBuffer
{
    struct SortKey { std::uint64_t target, sequence; std::size_t index; };
    std::vector<DamageCommand> commands;
    // Reused sort scratch; sequences are unique, so the order is fully determined.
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

} // namespace hs::gameplay_detail
