#pragma once

#include <hs/render_data/render_snapshot_values.hpp>
#include <hs/render_data/terrain_source_constants.hpp>
#include <hs/game_domain/arena_boundary.hpp>
#include <hs/game_domain/arena_obstacle.hpp>
#include <hs/presentation/presentation_catalog.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

namespace hs
{
inline constexpr std::uint32_t kEnvironmentLayoutAbi = 2;
inline constexpr Float3 kEnvironmentSunDirection{0.6453f, -0.5878f, 0.4880f};
inline constexpr float kEnvironmentSunIlluminanceLux = 7500.0f;

[[nodiscard]] constexpr LightView EnvironmentSun() noexcept
{
    LightView sun{};
    sun.direction = kEnvironmentSunDirection;
    sun.quantity = kEnvironmentSunIlluminanceLux;
    sun.color = {1.0f, 0.80f, 0.42f};
    sun.stable_id = 0x48535f53554e0001ull;
    sun.type = LightType::Directional;
    sun.unit = LightUnit::Lux;
    sun.shadow_flags = kLightShadowRequested;
    return sun;
}

// Soil patches and worn path under the grass, matching the terrain material.
struct GrassGround { float bare, path; };
[[nodiscard]] GrassGround MeadowGrassGround(Float2 position, Float2 local, float landscape_scale) noexcept;
// Positive where TerrainRoadMoisture floods the road mud.
[[nodiscard]] float MeadowRoadMoisture(Float2 local) noexcept;

struct EnvironmentStaticMember
{
    std::uint64_t stable_id{}, object_id{};
    std::uint32_t instance_index{};
};

struct EnvironmentLayout
{
    std::uint32_t abi{kEnvironmentLayoutAbi};
    std::array<std::byte, 32> eligible_digest{};
    std::vector<RenderInstance> instances;
    // Obstacle, border and static ground-detail objects participate. Tree trunk/canopy share
    // object_id and must be replaced together. Ground and deformed grass stay
    // on their existing paths. Digest excludes session and grass seed.
    // Canonical stable-ID order; instance_index still points into original placement order.
    std::vector<EnvironmentStaticMember> eligible_static_members;
};

// Canonical meadow ground and water instances shared by the game layout and terrain baker.
// The ground record is first; both retain the fixed authored seed and stable asset identity.
[[nodiscard]] inline std::array<RenderInstance, 2> BuildMeadowSurface(float arena_half_extent)
{
    if (!std::isfinite(arena_half_extent) || arena_half_extent < 0.0f)
        throw std::runtime_error("environment layout: invalid arena extent");
    const float landscape_scale = (arena_half_extent + 16.0f) / render_data::kMeadowLandscapeHalfExtent;
    const Float3 scale{landscape_scale, 1.0f, landscape_scale};
    constexpr auto terrain_provenance = 0x6800000000000000ull;
    constexpr auto seed = render_data::kMeadowSurfaceSeed;
    std::array<RenderInstance, 2> surfaces{{
        {{0, 0, 0}, 0, scale, 0xFFFFFFFFu, RenderMesh::MeadowSurface, terrain_provenance | 1u, 0, seed, 0},
        {{0, 0, 0}, 0, scale, 0xFFFFFFFFu, RenderMesh::MeadowSurface, terrain_provenance | 2u, 0, seed, 1}
    }};
    for (auto &surface : surfaces) PopulateRenderInstanceIdentity(surface);
    return surfaces;
}

// Pure placement builder shared by Presentation and the explicit scene cook.
// IDs encode placement provenance, so grass omissions never rename trees.
[[nodiscard]] EnvironmentLayout BuildEnvironmentLayout(
    float arena_half_extent, const ArenaBoundary &boundary,
    std::span<const ArenaObstacle2D> obstacles, const EnvironmentProps &props, std::uint64_t seed);
} // namespace hs
