#pragma once

#include <hs/game_domain/game_types.hpp>
#include <hs/render_data/render_snapshot_values.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace hs
{

inline constexpr std::size_t kRelicNameBytes = 64;
inline constexpr std::size_t kRelicRuleBytes = 512;

struct PresentationCamera
{
    float yaw_degrees{};
    float pitch_degrees{};
    float vertical_fov_degrees{};
    float distance_m{};
    std::uint32_t minimum_distance_percent{};
    std::uint32_t maximum_distance_percent{};
};

// Authored GroundDetail prop placed by the arena layout; size is before mesh_scale.
struct EnvironmentProp
{
    Float2 position{};
    float yaw{};
    std::uint32_t variant{};
    float size{};
};

struct EnvironmentProps
{
    std::array<float, kGroundDetailVariantCount> mesh_scale = [] {
        std::array<float, kGroundDetailVariantCount> unit;
        unit.fill(1.0f);
        return unit;
    }();
    std::vector<EnvironmentProp> placements;
};

struct PresentationCatalog
{
    PresentationCamera camera{};
    std::array<std::array<char, kRelicNameBytes>, kRelicCount> relic_names{};
    std::array<std::array<char, kRelicRuleBytes>, kRelicCount> relic_rules{};
    EnvironmentProps environment_props;
};

} // namespace hs
