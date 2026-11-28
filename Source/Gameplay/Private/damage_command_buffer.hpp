#pragma once

#include <hs/game_domain/game_types.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <tuple>
#include <utility>
#include <vector>

namespace hs::gameplay_detail
{

inline constexpr std::uint8_t kNoCombatSource = 0xFF;

struct DamageCommand
{
    std::uint64_t sequence{};
    std::uint64_t target{};
    std::int32_t amount{};
    SkillKind skill{SkillKind::BasicAttack};
    EffectOrigin origin{EffectOrigin::Original};
    std::uint64_t cast_id{};
    std::uint8_t source_upgrade{kNoCombatSource};
    std::uint8_t source_relic{kNoCombatSource};
    std::uint8_t source_enemy{kNoCombatSource};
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
    std::vector<DamageCommand> commands;

    void Reserve(std::size_t count) { commands.reserve(count); }
    void Enqueue(DamageCommand command) { commands.push_back(std::move(command)); }
    void SortByTargetAndSequence()
    {
        std::ranges::sort(commands, [](const DamageCommand &left,
                                      const DamageCommand &right) {
            return std::tie(left.target, left.sequence) <
                   std::tie(right.target, right.sequence);
        });
    }
    void Clear() noexcept { commands.clear(); }
};

} // namespace hs::gameplay_detail
