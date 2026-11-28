#pragma once

#include <hs/core/types.hpp>

#include <array>
#include <cstddef>
#include <cstdint>

namespace hs
{

inline constexpr std::size_t kArenaObstacleMaxCount = 192;

enum class ArenaObstacleKind : std::uint8_t
{
    Tree,
    Rock,
    Prop,
};

struct ArenaObstacle2D
{
    ArenaObstacleKind kind{ArenaObstacleKind::Tree};
    Float2 center{};
    float radius{};
};

}
