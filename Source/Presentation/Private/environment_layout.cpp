#include <hs/presentation/environment_layout.hpp>
#include <hs/presentation/meadow_surface.hpp>
#include <hs/core/sha256.hpp>
#include <hs/render_data/material_noise.hpp>
#include <hs/render_data/material_schema.hpp>
#include <hs/render_data/terrain_source_constants.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <initializer_list>
#include <numbers>
#include <ranges>
#include <stdexcept>
#include <string>
#include <vector>

namespace hs
{
namespace
{
constexpr float kPi = std::numbers::pi_v<float>;
void Require(bool condition, const char *reason)
{
    if (!condition) throw std::runtime_error("environment layout: " + std::string(reason));
}
constexpr std::uint64_t ProvenanceId(std::uint64_t category) noexcept
{
    return (6ull << 60) | (category << 56);
}
Float2 Add(Float2 a, Float2 b) noexcept { return {a.x + b.x, a.y + b.y}; }
Float2 Subtract(Float2 a, Float2 b) noexcept { return {a.x - b.x, a.y - b.y}; }
Float2 Multiply(Float2 v, float s) noexcept { return {v.x * s, v.y * s}; }
float LengthSquared(Float2 v) noexcept { return v.x * v.x + v.y * v.y; }
Float2 Normalize(Float2 v) noexcept
{
    const auto length = std::sqrt(LengthSquared(v));
    return length > .0001f ? Multiply(v, 1.0f / length) : Float2{0, 1};
}
// Visible tree/rock radius implied by the gameplay collision radius.
float ObstacleVisualRadius(const ArenaObstacle2D &obstacle) noexcept
{
    return obstacle.kind == ArenaObstacleKind::Tree ? obstacle.radius / 0.24f
                                                    : obstacle.radius / 0.78f;
}
float EnvironmentUnit(std::uint32_t value) noexcept
{
    return static_cast<float>(render_data::SeededNoiseHash(value) & 0xffffu) / 65535.0f;
}
struct GrassExclusion
{
    Float2 center, axis{1.0f, 0.0f}, half{};
    float radius{};
    float headroom{};
};
float ExclusionDistance(const GrassExclusion &solid, Float2 position) noexcept
{
    const auto delta = Subtract(position, solid.center);
    const Float2 outside{
        std::max(0.0f, std::abs(delta.x * solid.axis.x + delta.y * solid.axis.y) - solid.half.x),
        std::max(0.0f, std::abs(delta.y * solid.axis.x - delta.x * solid.axis.y) - solid.half.y)};
    return std::sqrt(LengthSquared(outside)) - solid.radius;
}
struct SolidExtent { float min_x, max_x, min_z, max_z; };
constexpr std::array<SolidExtent, kGroundDetailVariantCount> kSolidExtents{{
    {}, {}, {}, {}, {}, {}, {}, {},
    {-.50f, .50f, -.48f, .52f}, {-.45f, .45f, -.43f, .43f}, {-.45f, .45f, -.43f, .50f},
    {-.34f, .34f, -.34f, .34f}, {-.34f, .42f, -.34f, .34f}, {-.97f, .95f, -.54f, 1.62f}, {}, {},
    {-.26f, .28f, -.24f, .23f}, {-1.36f, 1.22f, -.29f, .37f}, {-.60f, .66f, -.46f, .47f},
    {-.08f, .10f, -.07f, .09f}, {-.26f, .26f, -.20f, .20f}, {-1.18f, 1.17f, -.62f, .62f},
    {-.46f, .49f, -.47f, .47f}, {}, {-1.60f, 1.60f, -.21f, .22f}, {-1.15f, 1.15f, -.27f, .29f},
    {-.16f, .16f, -.15f, .15f}, {-.12f, .12f, -.10f, .10f}}};
void HashWord(Sha256Stream &digest, std::uint32_t value)
{
    std::array<std::byte, 4> bytes;
    for (std::size_t lane = 0; lane < 4; ++lane)
        bytes[lane] = std::byte((value >> (lane * 8)) & 255u);
    digest.Add(bytes);
}
void HashId(Sha256Stream &digest, std::uint64_t value)
{
    HashWord(digest, static_cast<std::uint32_t>(value));
    HashWord(digest, static_cast<std::uint32_t>(value >> 32));
}
} // namespace

GrassGround MeadowGrassGround(Float2 position, Float2 local, float landscape_scale) noexcept
{
    namespace ground = render_data::terrain_ground;
    constexpr auto seed = render_data::kMeadowSurfaceSeed;
    const float warp_x = ground::TerrainWarpX(position.x, position.y, seed);
    const float warp_z = ground::TerrainWarpZ(position.x, position.y, seed);
    const float meso = ground::TerrainMeso(position.x, position.y, seed);
    const float edge = ground::TerrainRoadEdge(warp_x, ground::TerrainVerge(position.x, position.y, seed), meso);
    return {ground::TerrainBareCoverage(position.x, position.y, warp_x, warp_z, meso, seed),
        ground::TerrainPathCoverage(MeadowWornGroundCoverage(local, edge / landscape_scale))};
}

float MeadowRoadMoisture(Float2 local) noexcept
{
    namespace ground = render_data::terrain_ground;
    return ground::TerrainRoadMoisture(local.x, local.y, ground::TerrainRoadRuts(local.x, local.y),
        ground::TerrainRoadBedCoverage(local.x, local.y), render_data::kMeadowSurfaceSeed);
}

EnvironmentLayout BuildEnvironmentLayout(
    float arena_half_extent, const ArenaBoundary &boundary,
    std::span<const ArenaObstacle2D> obstacles, std::uint64_t seed)
{
    const auto meadow_surfaces = BuildMeadowSurface(arena_half_extent);
    Require(boundary.count <= boundary.points.size() &&
            obstacles.size() <= kArenaObstacleMaxCount, "layout input count");
    for (std::uint32_t edge = 0; edge < boundary.count; ++edge)
        Require(std::isfinite(boundary.points[edge].x) && std::isfinite(boundary.points[edge].y),
                "nonfinite boundary point");
    for (const auto &obstacle : obstacles)
        Require(std::isfinite(obstacle.center.x) && std::isfinite(obstacle.center.y) &&
                std::isfinite(obstacle.radius) && obstacle.radius > 0.0f &&
                (obstacle.kind == ArenaObstacleKind::Tree || obstacle.kind == ArenaObstacleKind::Rock ||
                 obstacle.kind == ArenaObstacleKind::Prop),
                "invalid obstacle");
    EnvironmentLayout layout;
    const float landscape_scale = meadow_surfaces.front().scale.x;
    const auto add_environment = [&](Float3 position, float yaw, Float3 scale,
                                     std::uint32_t color, RenderMesh mesh, std::uint32_t variant, std::uint64_t stable_id, std::uint64_t object_id = 0) {
        const float center_ground = MeadowGroundHeight({position.x / landscape_scale, position.z / landscape_scale});
        position.y += center_ground;
        Float2 surface_slope{};
        if (mesh == RenderMesh::Grass)
        {
            const float eps = std::clamp(0.65f * std::max(std::abs(scale.x), std::abs(scale.z)), 0.18f, 0.70f);
            const float inv_scale = 1.0f / landscape_scale;
            const float h_px = MeadowGroundHeight({(position.x + eps) * inv_scale, position.z * inv_scale});
            const float h_mx = MeadowGroundHeight({(position.x - eps) * inv_scale, position.z * inv_scale});
            const float h_pz = MeadowGroundHeight({position.x * inv_scale, (position.z + eps) * inv_scale});
            const float h_mz = MeadowGroundHeight({position.x * inv_scale, (position.z - eps) * inv_scale});
            surface_slope.x = std::clamp((h_px - h_mx) * (0.5f / eps), -2.0f, 2.0f);
            surface_slope.y = std::clamp((h_pz - h_mz) * (0.5f / eps), -2.0f, 2.0f);
            const float convex_drop = std::min(0.12f, std::max({0.0f,
                center_ground - 0.5f * (h_px + h_mx),
                center_ground - 0.5f * (h_pz + h_mz)}));
            position.y -= convex_drop;
        }
        else if (mesh == RenderMesh::GroundDetail &&
                 (variant == 17u || variant == 21u || variant == 24u || variant == 25u))
        {
            // Long props follow the ground along and across their axis and rest on its lower end.
            const float inv_scale = 1.0f / landscape_scale;
            const float half_length = (variant == 24u ? 1.6f : variant == 17u ? 1.3f : 1.15f) * std::abs(scale.x);
            const float half_width = (variant == 21u ? .6f : .3f) * std::abs(scale.z);
            const Float2 axis{std::cos(yaw), -std::sin(yaw)};
            const auto ground = [&](Float2 offset) {
                return MeadowGroundHeight({(position.x + offset.x) * inv_scale, (position.z + offset.y) * inv_scale});
            };
            const float h_pa = ground(Multiply(axis, half_length)), h_ma = ground(Multiply(axis, -half_length));
            const float h_pc = ground({-axis.y * half_width, axis.x * half_width});
            const float h_mc = ground({axis.y * half_width, -axis.x * half_width});
            const float along = (h_pa - h_ma) * (.5f / half_length);
            const float across = (h_pc - h_mc) * (.5f / half_width);
            surface_slope = {std::clamp(along * axis.x - across * axis.y, -2.0f, 2.0f),
                             std::clamp(along * axis.y + across * axis.x, -2.0f, 2.0f)};
            position.y -= std::max(0.0f, center_ground - .5f * (h_pa + h_ma));
        }
        RenderInstance instance{
            position, yaw, scale, color, mesh, stable_id, 0,
            static_cast<std::uint32_t>(seed ^ (seed >> 32)), variant};
        instance.surface_slope = surface_slope;
        PopulateRenderInstanceIdentity(instance);
        Require(layout.instances.size() < 3'000'000, "layout allocation cap");
        if (object_id != 0)
            layout.eligible_static_members.push_back({stable_id, object_id,
                static_cast<std::uint32_t>(layout.instances.size())});
        layout.instances.push_back(instance);
    };
    constexpr std::array<Float3, 3> species_scale{{{1.0f,.98f,.95f}, {1.0f,1.05f,.96f}, {.80f,1.12f,.88f}}};
    const auto tree_size = [](std::uint32_t variation, float size) {
        return size * (0.85f + EnvironmentUnit(variation) * 0.3f);
    };
    constexpr std::array<float, 5> species_crown_radius{2.5f, 2.1f, 1.6f, 1.5f, 1.8f};
    const auto crown_radius = [&](std::uint32_t variant, float size) {
        return size * species_crown_radius[variant];
    };
    std::vector<std::pair<Float2, float>> crowns;
    const auto add_tree = [&](Float2 position, std::uint32_t variation, float size, std::uint64_t object_id) {
        const auto yaw = EnvironmentUnit(variation + 2) * 2.0f * kPi;
        const auto variant = variation % 5;
        // Neighbours of one species differ in height against spread, so a row never repeats an outline.
        const float tall = .86f + .30f * EnvironmentUnit(variation + 5), wide = 1.14f - .5f * (tall - .86f);
        crowns.emplace_back(position, crown_radius(variant, size));
        if (variant >= 3u)
        {
            const bool birch = variant == 4u;
            const Float3 scale = birch ? Float3{.90f * size * wide, 1.10f * size * tall, .90f * size * wide}
                                       : Float3{size * wide, size * tall, size * wide};
            add_environment({position.x, 0.0f, position.y}, yaw, scale,
                            0xFFFFFFFFu, RenderMesh::GroundDetail, birch ? 27u : 26u, object_id | 1u, object_id);
            if (birch)
                add_environment({position.x, 0.0f, position.y}, yaw, scale,
                                0xFFFFFFFFu, RenderMesh::TreeCanopy, 2u, object_id | 2u, object_id);
            return;
        }
        // Sink the radial root tips into the hillside while keeping the joined canopy on the trunk.
        const Float3 base{position.x, -.11f * size, position.y};
        const auto scale = Float3{size * wide * species_scale[variant].x, size * tall * species_scale[variant].y,
                                  size * wide * species_scale[variant].z};
        add_environment(base, yaw, scale,
                        0xFFFFFFFFu, RenderMesh::TreeTrunk, variant, object_id | 1u, object_id);
        add_environment(base, yaw, scale,
                        0xFFFFFFFFu, RenderMesh::TreeCanopy, variant, object_id | 2u, object_id);
    };

    std::vector<GrassExclusion> grass_exclusions;
    const auto add_rock = [&](Float2 position, float yaw, float scale, std::uint32_t color,
                              std::uint32_t variant, std::uint64_t object_id) {
        constexpr float stretch = 1.12f, embed = .34f;
        constexpr std::array<Float2, 4> contact{{{1.10f,.81f}, {.87f,1.06f}, {1.16f,.87f}, {.90f,1.12f}}};
        add_environment({position.x, -embed * stretch * scale, position.y}, yaw, {scale, stretch * scale, scale},
                        color, RenderMesh::Rock, variant, object_id | 1u, object_id);
        const Float2 extent = Multiply(contact[variant], .88f * scale);
        const float radius = std::min(extent.x, extent.y);
        grass_exclusions.push_back({.center = position, .axis = {std::cos(yaw), -std::sin(yaw)},
                                    .half = {extent.x - radius, extent.y - radius}, .radius = radius});
    };
    layout.instances.insert(layout.instances.end(), meadow_surfaces.begin(), meadow_surfaces.end());

    for (std::size_t index = 0; index < obstacles.size(); ++index)
    {
        const auto &obstacle = obstacles[index];
        if (obstacle.kind == ArenaObstacleKind::Prop) continue;
        const auto variation = render_data::SeededNoiseHash(static_cast<std::uint32_t>(index) +
                                               0x524F434Bu);
        if (obstacle.kind == ArenaObstacleKind::Tree)
        {
            grass_exclusions.push_back({.center = obstacle.center, .radius = std::max(.19f, obstacle.radius)});
            add_tree(obstacle.center, variation,
                     ObstacleVisualRadius(obstacle) / 1.0409733f, ProvenanceId(3) | (std::uint64_t(index) << 8));
        }
        else
        {
            constexpr std::array rock_radius{1.202624f, 1.155475f, 1.373369f, 1.245674f};
            const auto scale = ObstacleVisualRadius(obstacle) / rock_radius[variation % 4];
            add_rock(obstacle.center, EnvironmentUnit(variation + 3) * 2.0f * kPi, scale,
                     (variation & 1u) ? 0xFF76766Fu : 0xFF8A897Du, variation % 4,
                     ProvenanceId(3) | (std::uint64_t(index) << 8));
        }
    }

    std::array<Float2, kArenaBoundaryMaxPoints> edge_outward_normals{};
    for (std::uint32_t edge = 0; edge < boundary.count; ++edge)
    {
        const auto tangent = Normalize(Subtract(boundary.points[(edge + 1) % boundary.count],
                                                boundary.points[edge]));
        edge_outward_normals[edge] = {-tangent.y, tangent.x};
    }
    std::vector<std::pair<Float2, float>> prop_footprints;
    const auto worn_ground_coverage = [&](Float2 position, float clearance) {
        return MeadowWornGroundCoverage(Multiply(position, 1.0f / landscape_scale), -clearance / landscape_scale);
    };
    // Fit bank-side clumps to the water edge, including blade reach, contact bending and wind.
    const auto grass_fit = [&](Float2 local, float width, float height) {
        const float reach = 1.33f * width + .79f * height;
        const float room = std::sqrt(MeadowWaterDistanceSquared(local)) * landscape_scale;
        return std::clamp((room - .045f) / reach, 0.0f, 1.0f);
    };
    const auto clear_detail = [&](Float2 position, float radius) {
        if (!ContainsArenaPoint(boundary, position, radius + 1.0f) ||
            worn_ground_coverage(position, radius) > 0.0f)
            return false;
        if (std::ranges::any_of(prop_footprints, [&](const auto &prop) {
                const auto clearance = radius + prop.second + 0.2f;
                return LengthSquared(Subtract(position, prop.first)) < clearance * clearance;
            })) return false;
        return std::ranges::none_of(obstacles, [&](const auto &obstacle) {
            if (obstacle.kind == ArenaObstacleKind::Prop) return false;
            const auto delta = Subtract(position, obstacle.center);
            const auto clearance = ObstacleVisualRadius(obstacle) + radius + 0.45f;
            return LengthSquared(delta) < clearance * clearance;
        });
    };
    constexpr std::array<float, kGroundDetailVariantCount> footprint{.58f,.58f,.58f,.58f,.58f,.58f,1.05f,
        1.0f,1.3f,.75f,.75f,.65f,.65f,2.0f,1.35f,1.4f,.5f,1.75f,1.05f,.35f,.37f,1.55f,.62f,.65f,
        1.65f,1.25f,1.0f,.95f};
    struct WeightedGroundCover { Float2 center, axis; float half_length, verge, max_wear{1.0f}; };
    std::vector<WeightedGroundCover> ground_covers;
    const auto place_detail = [&](Float2 position, std::uint32_t variant, std::uint64_t key, float size, float yaw) {
        if (variant == 22u) size *= 2.0f;
        else if (variant == 8u || variant == 17u || variant == 24u || variant == 25u) size *= 1.35f;
        else if (variant == 16u) size *= 1.5f;
        const auto id = ProvenanceId(5) | key;
        if (variant == 7u && size < 1.45f)
        {
            for (std::uint32_t plant = 0; plant < 3u; ++plant)
            {
                const float turn = yaw + 2.0943951f * float(plant), scale = size * (1.25f - .22f * float(plant));
                add_environment({position.x + .42f * size * std::cos(turn), 0.0f, position.y + .42f * size * std::sin(turn)},
                                2.4f * turn, {scale, scale, scale}, 0xFFFFFFFFu, RenderMesh::GroundDetail, variant,
                                id | (std::uint64_t(plant) << 40));
            }
        }
        else if (variant == 7u)
        {
            const float spread = .34f * size, rise = .27f * size;
            add_environment({position.x, -2.75f * rise, position.y}, yaw, {spread, rise, spread},
                            0xFFFFFFFFu, RenderMesh::TreeCanopy, static_cast<std::uint32_t>(key % 3u), id, id);
        }
        else
            add_environment({position.x, 0.0f, position.y}, yaw, {size, size, size},
                            0xFFFFFFFFu, RenderMesh::GroundDetail, variant, id,
                            render_data::HasEnvironmentWind(RenderMesh::GroundDetail, variant) ? 0u : id);
        if (variant >= 7u) prop_footprints.emplace_back(position, footprint[variant] * size);
        if (const auto &solid = kSolidExtents[variant]; solid.max_x > 0.0f)
        {
            const Float2 axis{std::cos(yaw), -std::sin(yaw)};
            const Float2 offset{.5f * size * (solid.min_x + solid.max_x), .5f * size * (solid.min_z + solid.max_z)};
            grass_exclusions.push_back({.center = {position.x + offset.x * axis.x - offset.y * axis.y,
                                                   position.y + offset.x * axis.y + offset.y * axis.x},
                .axis = axis,
                .half = {.5f * size * (solid.max_x - solid.min_x), .5f * size * (solid.max_z - solid.min_z)},
                .headroom = variant == 13u ? .30f * size : 0.0f});
        }
        if (variant == 17u || variant == 21u || variant == 24u || variant == 25u) {
            const float length = variant == 17u ? 2.58f : variant == 24u ? 3.25f : 2.33f;
            const float verge = variant == 21u ? 1.23f : .68f;
            ground_covers.push_back({position, {std::cos(yaw), -std::sin(yaw)}, length*.5f*size, verge*size});
        }
    };
    const auto detail_patch = [&](Float2 position, std::uint32_t variant, std::uint64_t key, float size, float yaw) {
        constexpr std::array<float, 6> species_scale{1.5f, 1.5f, .78f, 1.0f, 1.0f, 1.5f};
        size *= species_scale[variant];
        const float radius = footprint[variant] * size;
        if (!clear_detail(position, radius) ||
            MeadowWaterDistanceSquared(Multiply(position, 1.0f / landscape_scale)) <=
                (radius * radius) / (landscape_scale * landscape_scale)) return;
        place_detail(position, variant, key, size, yaw);
    };
    if (arena_half_extent >= 14.0f)
    {
        const auto field_prop = [&](Float2 position, float yaw, std::uint32_t variant, std::uint32_t key, float size = 1.0f) {
            if (ContainsArenaPoint(boundary, position, footprint[variant] * size))
                place_detail(position, variant, key, size, yaw);
        };
        place_detail({4.95f, 5.8f}, 19u, 0x200013u, 1.0f, 0.0f);
        // The cart slipped off the verge. The crate rests past its broken wheel.
        const Float2 cart{1.4f, -5.9f};
        place_detail(cart, 13u, 0x20000du, 1.0f, 1.39f);
        place_detail({0.38f, -7.26f}, 10u, 0x20000au, .88f, -1.48f);
        const Float2 sack{1.05f, -6.06f};
        const float bed_height = .795f + MeadowGroundHeight(Multiply(cart, 1.0f / landscape_scale)) -
                                 MeadowGroundHeight(Multiply(sack, 1.0f / landscape_scale));
        const auto sack_id = ProvenanceId(5) | 0x825000u;
        add_environment({sack.x, bed_height, sack.y}, 1.78f, {1.35f,.915f,1.29f},
                        0xFFFFFFFFu, RenderMesh::GroundDetail, 16u, sack_id, sack_id);
        place_detail({.43f, -6.34f}, 1u, 0x825001u, 1.03f, -.93f);
        place_detail({.74f, -6.52f}, 2u, 0x825002u, 1.14f, .69f);
        place_detail({1.00f, -6.96f}, 0u, 0x825003u, .98f, -1.57f);
        place_detail({1.48f, -7.21f}, 1u, 0x825004u, .97f, .21f);
        place_detail({2.75f, -5.68f}, 0u, 0x825005u, 1.08f, 2.13f);
        place_detail({3.11f, -5.54f}, 2u, 0x825006u, 1.17f, -.82f);
        ground_covers.push_back({{.97f, -6.83f}, Normalize({1.05f, -.87f}), .66f, .71f, .68f});
        ground_covers.push_back({{2.93f, -5.61f}, Normalize({.36f, .14f}), .28f, .65f, .61f});
        place_detail({3.65f, -6.25f}, 11u, 0x20000bu, .92f, 2.35f);
        field_prop({4.65f, -3.55f}, -.82f, 14u, 0x500002u, .95f);
        place_detail({5.45f, -2.65f}, 6u, 0x200006u, .92f, -.95f);
        field_prop({-4.90f, -2.85f}, -1.26f, 14u, 0x500001u, .88f);
        place_detail({-7.4f, -3.6f}, 7u, 0x500020u, 1.0f, .3f);
        field_prop({.96f, 8.5f}, -1.16f, 15u, 0x810000u);
        field_prop({2.22f, 11.7f}, -1.27f, 15u, 0x810001u);
        field_prop({3.03f, 15.1f}, -1.42f, 14u, 0x810002u);
        field_prop({.95f, 27.2f}, -1.91f, 14u, 0x810003u);
        field_prop({-.41f, 30.5f}, -2.03f, 15u, 0x810004u);
        field_prop({-6.72f, -33.4f}, -1.86f, 14u, 0x810005u);
        field_prop({-7.45f, -30.25f}, -1.74f, 15u, 0x810006u);
        field_prop({-9.68f, -17.8f}, -1.53f, 15u, 0x810007u);
        field_prop({-9.39f, -14.6f}, -1.40f, 14u, 0x810008u);
        field_prop({3.06f, 20.6f}, -1.68f, 14u, 0x810009u);
        field_prop({-5.48f, 41.0f}, -1.98f, 14u, 0x81000au);
        field_prop({-6.30f, -5.93f}, -1.12f, 15u, 0x81000bu);
        field_prop({8.76f, 7.32f}, -.54f, 14u, 0x81000cu);
        field_prop({11.66f, 8.66f}, -.37f, 15u, 0x81000du);
        field_prop({-2.65f, -38.05f}, -2.10f, 15u, 0x81000eu);
        field_prop({-1.10f, -41.36f}, -1.94f, 14u, 0x81000fu);
        field_prop({-3.64f, 37.48f}, -2.00f, 15u, 0x810010u);
        const auto &fork_hearth = render_data::kMeadowForkHearth;
        place_detail(Multiply({fork_hearth[0], fork_hearth[1]}, landscape_scale), 22u, 0x820000u, 1.05f, .28f);
        place_detail(Multiply({-3.5f, 3.8f}, landscape_scale), 23u, 0x820005u, .88f, -.94f);
        place_detail({2.55f, -7.15f}, 12u, 0x820007u, .91f, 1.95f);
        field_prop({7.45f, 2.10f}, -.53f, 14u, 0x820008u, .92f);
        field_prop({10.55f, 3.75f}, -.47f, 15u, 0x820009u, .98f);
        place_detail({7.84f, .0f}, 23u, 0x82000au, .78f, -2.64f);
        place_detail({8.85f, 7.61f}, 23u, 0x82000bu, 1.04f, -.44f);
        place_detail({-11.86f, 7.47f}, 7u, 0x82000du, 1.75f, .23f);
        place_detail({-10.68f, 7.98f}, 7u, 0x82000eu, 1.14f, -1.29f);
        place_detail({10.68f, 11.57f}, 7u, 0x82000fu, 1.62f, .84f);
        place_detail({11.91f, 11.26f}, 7u, 0x820010u, 1.01f, -1.15f);
        place_detail({-6.91f, -9.47f}, 7u, 0x820011u, 1.31f, -.44f);
        field_prop({12.5f, 21.8f}, -1.74f, 23u, 0x820013u, .89f);
        field_prop({-10.89f, 32.07f}, .76f, 7u, 0x821001u, 1.36f);
        field_prop({-8.88f, 31.48f}, .49f, 23u, 0x821002u, 1.06f);
        field_prop({-7.82f, 33.42f}, -1.06f, 5u, 0x821003u, 1.19f);
        field_prop({21.54f, 17.42f}, -1.28f, 7u, 0x821006u, 1.46f);
        field_prop({22.79f, 17.08f}, .88f, 7u, 0x821007u, .86f);
        field_prop({19.08f, 13.53f}, -.72f, 2u, 0x821008u, 1.24f);
        // Brush takes shelter behind the rail, leaving the worn center of the trail open.
        field_prop({9.80f, 8.70f}, .95f, 7u, 0x824000u, 1.66f);
        field_prop({11.45f, 10.00f}, -.40f, 7u, 0x824001u, 1.12f);
        field_prop({12.65f, 4.88f}, 2.10f, 7u, 0x824002u, 1.57f);
        field_prop({14.15f, 5.00f}, -.75f, 7u, 0x824003u, .87f);
        field_prop({20.65f, 8.40f}, .59f, 7u, 0x824004u, 1.38f);
        place_detail({7.75f, 6.12f}, 2u, 0x824005u, .99f, -.65f);
        place_detail({8.18f, 6.41f}, 2u, 0x824006u, 1.19f, 1.12f);
        place_detail({8.53f, 6.58f}, 2u, 0x824007u, .94f, -.34f);
        place_detail({9.04f, 6.87f}, 2u, 0x824008u, 1.11f, 2.06f);
        place_detail({9.47f, 7.16f}, 2u, 0x824009u, .92f, -.91f);
        place_detail({9.87f, 7.45f}, 2u, 0x82400au, 1.08f, .62f);
        place_detail({10.80f, 4.60f}, 1u, 0x82400bu, .94f, 1.39f);
        place_detail({11.38f, 4.77f}, 0u, 0x82400cu, .89f, -.82f);
        place_detail({11.77f, 5.08f}, 1u, 0x82400du, .82f, 2.34f);
        // Let the two tree bases read as uneven stands across the worn corridor.
        field_prop({14.90f, 11.67f}, -.86f, 7u, 0x82400eu, 1.72f);
        field_prop({15.91f, 12.93f}, .34f, 7u, 0x82400fu, 1.09f);
        field_prop({17.05f, 6.70f}, .70f, 7u, 0x824010u, 1.43f);
        field_prop({19.43f, 6.65f}, -1.81f, 7u, 0x824011u, 1.18f);
        place_detail({7.86f, 6.61f}, 2u, 0x824012u, 1.24f, .16f);
        place_detail({8.61f, 7.12f}, 2u, 0x824013u, 1.33f, -1.88f);
        place_detail({9.31f, 7.63f}, 2u, 0x824014u, 1.27f, .72f);
        ground_covers.push_back({{12.80f, 9.25f}, Normalize({1.0f, .48f}), 6.65f, 1.84f, .50f});
        ground_covers.push_back({{14.54f, 5.60f}, Normalize({1.0f, .37f}), 6.09f, 1.77f, .46f});
        // Short grass leaves the flower heads visible along each verge.
        ground_covers.push_back({{8.81f, 7.01f}, Normalize({2.12f, 1.33f}), 1.25f, 1.15f});
        ground_covers.push_back({{11.28f, 4.84f}, Normalize({.97f, .48f}), .54f, .88f});
        field_prop({10.84f, -33.19f}, -.96f, 5u, 0x82100bu, .89f);
        field_prop({-32.5f, 5.5f}, -.48f, 23u, 0x822003u, .90f);
        field_prop({-34.0f, 3.1f}, .0f, 4u, 0x822005u, 1.05f);
        field_prop({-36.7f, 1.4f}, .42f, 5u, 0x822006u, .85f);
        field_prop({26.3f, -25.1f}, -.7f, 5u, 0x822017u, .90f);
        field_prop({21.6f, -24.5f}, .35f, 4u, 0x822018u, 1.10f);
        field_prop({28.1f, -27.1f}, -.8f, 5u, 0x822019u, .75f);
        const auto &southwest_hearth = render_data::kMeadowSouthwestHearth;
        field_prop(Multiply({southwest_hearth[0], southwest_hearth[1]}, landscape_scale),
                   2.93f, 22u, 0x822020u, 1.05f);
        field_prop({-26.5f, -15.8f}, -.8f, 5u, 0x822028u, .90f);
        field_prop({-28.5f, 27.0f}, -.7f, 5u, 0x822037u, .90f);
        field_prop({-32.5f, 38.8f}, -.8f, 5u, 0x822061u, .95f);
        field_prop({-34.0f, 42.0f}, .2f, 7u, 0x822062u, .75f);
        field_prop({-8.9f, -31.6f}, .9f, 5u, 0x822072u, .90f);
        struct SiteProp { Float2 position; float yaw; std::uint32_t variant; float size; };
        constexpr std::array<SiteProp, 70> site_props{{
            {{-6.25f, 4.95f}, -2.90f, 17u, 0.64f},
            {{-8.60f, 3.40f}, 1.35f, 25u, 0.62f},
            {{-10.30f, 4.30f}, 2.55f, 9u, 0.86f},
            {{-9.75f, 5.85f}, -1.80f, 16u, 0.84f},
            {{-7.85f, 2.15f}, 0.65f, 5u, 1.25f},
            {{-7.30f, 1.95f}, -1.45f, 5u, 1.05f},
            {{4.95f, -3.15f}, 0.55f, 7u, 1.05f},
            {{4.15f, -4.05f}, -0.80f, 4u, 1.10f},
            {{-24.35f, -18.55f}, 2.45f, 25u, 0.64f},
            {{-22.15f, -19.55f}, -1.20f, 8u, 0.58f},
            {{-22.55f, -18.95f}, 0.90f, 5u, 1.05f},
            {{-22.75f, -20.65f}, -2.10f, 5u, 0.95f},
            {{-26.65f, -21.25f}, -1.55f, 16u, 0.86f},
            {{-26.55f, -19.15f}, 2.20f, 9u, 0.85f},
            {{22.35f, -19.45f}, 2.45f, 24u, 0.94f},
            {{25.25f, -16.85f}, -2.40f, 8u, 0.88f},
            {{19.75f, -23.45f}, 1.55f, 17u, 0.84f},
            {{18.45f, -20.25f}, 0.75f, 8u, 0.74f},
            {{21.55f, -18.75f}, -0.65f, 5u, 1.15f},
            {{22.95f, -21.15f}, 1.85f, 5u, 1.05f},
            {{19.05f, -22.35f}, -2.20f, 5u, 0.95f},
            {{21.45f, -21.55f}, 0.40f, 4u, 1.25f},
            {{26.05f, -21.05f}, 2.05f, 10u, 0.88f},
            {{-30.85f, 24.35f}, 0.72f, 9u, 0.94f},
            {{-28.55f, 23.05f}, 1.65f, 12u, 0.92f},
            {{-29.45f, 24.75f}, -1.85f, 16u, 0.86f},
            {{-31.25f, 21.65f}, -0.45f, 25u, 0.56f},
            {{-28.65f, 24.35f}, 0.95f, 4u, 1.15f},
            {{10.75f, -42.35f}, 0.42f, 21u, 1.05f},
            {{13.25f, -40.85f}, 1.18f, 21u, 0.92f},
            {{12.05f, -44.95f}, 0.35f, 11u, 0.92f},
            {{9.15f, -44.25f}, 0.62f, 9u, 0.90f},
            {{35.35f, -11.45f}, 1.88f, 21u, 1.02f},
            {{38.45f, -9.95f}, 0.95f, 21u, 0.90f},
            {{33.05f, -13.15f}, 2.15f, 11u, 0.92f},
            {{33.75f, -9.55f}, 2.75f, 9u, 0.88f},
            {{32.85f, -10.65f}, -1.20f, 5u, 0.95f},
            {{34.85f, 38.15f}, -0.42f, 24u, 0.96f},
            {{31.95f, 39.45f}, -1.15f, 8u, 0.88f},
            {{37.45f, 40.35f}, 0.85f, 8u, 0.72f},
            {{38.95f, 41.85f}, -0.60f, 7u, 1.15f},
            {{34.25f, 37.35f}, 0.75f, 5u, 1.10f},
            {{36.15f, 38.95f}, -1.65f, 5u, 1.00f},
            {{33.60f, 38.60f}, 2.10f, 4u, 1.20f},
            {{33.15f, 41.25f}, -2.15f, 10u, 0.90f},
            {{34.85f, 22.85f}, -2.15f, 25u, 0.98f},
            {{33.75f, 22.35f}, 1.85f, 5u, 1.15f},
            {{36.95f, 20.35f}, -0.80f, 7u, 1.15f},
            {{33.65f, 26.05f}, 2.35f, 8u, 0.80f},
            {{33.15f, 23.35f}, 0.45f, 4u, 1.15f},
            {{-39.85f, 9.15f}, -0.48f, 17u, 0.94f},
            {{-42.25f, 10.65f}, 0.65f, 7u, 1.25f},
            {{-38.55f, 10.55f}, -1.40f, 5u, 1.05f},
            {{-37.25f, 8.15f}, 0.45f, 8u, 0.84f},
            {{-40.60f, 7.35f}, -0.95f, 4u, 1.20f},
            {{-32.25f, -37.25f}, -0.78f, 25u, 1.02f},
            {{-33.75f, -35.75f}, 0.90f, 5u, 1.10f},
            {{-35.15f, -39.45f}, -1.95f, 7u, 1.30f},
            {{-29.25f, -36.05f}, 2.60f, 8u, 0.78f},
            {{-31.15f, -38.35f}, 1.60f, 4u, 1.25f},
            {{-32.75f, -36.65f}, -0.70f, 2u, 0.95f},
            {{-43.02f, -28.28f}, -2.10f, 8u, 0.88f},
            {{-50.80f, 2.20f}, 2.10f, 8u, 0.82f},
            {{37.60f, 3.20f}, -1.20f, 7u, 1.20f},
            {{14.35f, 48.78f}, 1.15f, 7u, 1.30f},
            {{28.40f, -14.80f}, 2.15f, 25u, 0.82f},
            {{42.40f, 0.60f}, -0.85f, 17u, 0.88f},
            {{-14.20f, 0.80f}, -1.25f, 24u, 0.84f},
            {{45.20f, -17.80f}, 2.20f, 8u, 0.86f},
            {{-39.60f, 4.40f}, 0.85f, 7u, 1.25f},
        }};
        for (std::uint32_t i = 0; i < site_props.size(); ++i)
            field_prop(site_props[i].position, site_props[i].yaw, site_props[i].variant, 0x830000u + i, site_props[i].size);
        // Buttercups on the open field lip, violets beside the damp stump.
        place_detail({8.01f, .46f}, 1u, 0x820020u, .90f, .32f);
        place_detail({8.35f, .71f}, 1u, 0x820021u, .71f, -1.27f);
        place_detail({7.79f, .82f}, 1u, 0x820022u, .78f, 2.15f);
        place_detail({7.52f, .50f}, 1u, 0x820023u, .84f, -.53f);
        place_detail({7.59f, 1.12f}, 1u, 0x820024u, .70f, 1.49f);
        place_detail({-9.45f, 5.61f}, 2u, 0x820025u, .85f, 1.41f);
        place_detail({-9.77f, 5.80f}, 2u, 0x820026u, .72f, -.82f);
        place_detail({-9.84f, 6.24f}, 2u, 0x820027u, .66f, 2.30f);
        // Sunlit pockets outside the wheel lanes, beside the abandoned cart and broken rail.
        detail_patch({1.35f, -2.54f}, 1u, 0x820028u, .82f, -.36f);
        detail_patch({1.88f, -2.85f}, 0u, 0x820029u, .75f, 1.46f);
        detail_patch({1.44f, -2.11f}, 2u, 0x82002au, .70f, -2.16f);
        detail_patch({-6.83f, -2.93f}, 0u, 0x82002bu, .87f, .54f);
        detail_patch({-6.55f, -2.50f}, 1u, 0x82002cu, .76f, -1.48f);
        detail_patch({-7.10f, -3.20f}, 2u, 0x82002du, .72f, .30f);
        const Float2 rock{-7.85f, -4.85f};
        add_rock(rock, .6f, .46f, 0xFF8A897Du, 1u, ProvenanceId(9) | 0x200u);
        prop_footprints.emplace_back(rock, .55f);
        const Float2 tree{-8.8f, -5.8f};
        add_tree(tree, 0x51554554u, .65f, ProvenanceId(9) | 0x100u);
        prop_footprints.emplace_back(tree, 1.1f);
        grass_exclusions.push_back({.center = tree, .radius = .24f});
        constexpr std::array<Float2, 6> pine_stands{{
            {-18.0f, 14.0f}, {-24.5f, 3.5f}, {24.0f, 4.0f},
            {30.5f, 3.5f}, {32.0f, -10.0f}, {-12.0f, -16.0f}}};
        constexpr std::array<Float2, 6> birch_stands{{
            {-20.0f, 31.0f}, {25.0f, 31.0f}, {31.0f, -30.0f},
            {-28.0f, -31.0f}, {35.0f, 20.0f}, {-18.0f, -2.0f}}};
        const auto add_species_stand = [&](const auto &stands, std::uint32_t species,
                                           std::uint32_t id_base, std::uint32_t object_base) {
            for (std::uint32_t index = 0; index < stands.size(); ++index)
            {
                const auto hash = render_data::SeededNoiseHash(index + id_base);
                const auto bounded_hash = hash & 0x7FFFFFFFu;
                const auto variation = bounded_hash - bounded_hash % 5u + species;
                const auto size = .92f + EnvironmentUnit(hash + 1u) * .22f;
                add_tree(stands[index], variation, tree_size(variation, size),
                    ProvenanceId(9) | (object_base + index * 0x100u));
            }
        };
        add_species_stand(pine_stands, 3u, 0x50494E45u, 0x300u);
        add_species_stand(birch_stands, 4u, 0x42495243u, 0x900u);
        // Behind the north bend, small crowns overlap the boundary trunks in the low view.
        struct VistaTree { Float2 local; std::uint32_t variation; float size; };
        constexpr std::array<VistaTree, 9> north_grove{{
            {{-28.4f, 73.2f}, 602u, .98f}, {{-22.9f, 75.0f}, 691u, 1.19f},
            {{-17.8f, 72.9f}, 827u, .80f}, {{-13.6f, 74.8f}, 781u, 1.06f},
            {{-8.5f, 75.1f}, 850u, 1.03f}, {{-5.3f, 74.6f}, 875u, .54f},
            {{1.9f, 75.3f}, 930u, .70f}, {{7.2f, 74.1f}, 741u, .63f},
            {{12.3f, 75.0f}, 923u, .93f}}};
        for (std::size_t i = 0; i < north_grove.size(); ++i)
        {
            const auto &vista_tree = north_grove[i];
            add_tree(Multiply(vista_tree.local, landscape_scale), vista_tree.variation, vista_tree.size,
                     ProvenanceId(9) | (0x2000u + (std::uint64_t(i) << 8)));
        }
        // Brush on the shoulders screens the ground beneath the trunks and leaves the track open.
        place_detail(Multiply({-13.2f, 63.6f}, landscape_scale), 7u, 0x826000u, 1.6f, .8f);
        place_detail(Multiply({-10.9f, 64.5f}, landscape_scale), 7u, 0x826001u, 1.15f, -.4f);
        place_detail(Multiply({-1.3f, 64.2f}, landscape_scale), 7u, 0x826002u, 1.45f, -.9f);
        place_detail(Multiply({1.0f, 65.1f}, landscape_scale), 7u, 0x826003u, 1.8f, .6f);
        place_detail(Multiply({4.4f, 66.4f}, landscape_scale), 7u, 0x826004u, 1.2f, 1.7f);

        struct VergeDetail { Float2 local; float size, yaw; std::uint32_t variant; };
        std::uint64_t verge_index{};
        const auto dress_verge = [&](RenderMesh mesh, float height_ratio, std::initializer_list<VergeDetail> details) {
            for (const auto &item : details)
            {
                const auto id = ProvenanceId(7) | ++verge_index;
                const auto p = Multiply(item.local, landscape_scale);
                if (!ContainsArenaPoint(boundary, p, item.size)) continue;
                const float size = mesh == RenderMesh::Grass
                    ? item.size * grass_fit(item.local, item.size, item.size * height_ratio) * .9f : item.size;
                if (mesh == RenderMesh::Grass ? size < .04f : MeadowHasWater(item.local)) continue;
                const float embed = mesh == RenderMesh::Rock ? .18f * size : 0.0f;
                add_environment({p.x, -embed, p.y}, item.yaw, {size, size * height_ratio, size},
                                0xFFFFFFFFu, mesh, item.variant, id, mesh == RenderMesh::GroundDetail ? id : 0);
            }
        };
        // Short shoots on the dirt lip. Leave long stretches and both wheel lines open.
        dress_verge(RenderMesh::Grass, .54f, {
            {{-6.18f,-9.7f},.31f,1.2f,2}, {{-5.89f,-9.32f},.17f,-.6f,0},
            {{-2.13f,-6.35f},.22f,-.8f,1}, {{-1.63f,-5.61f},.35f,.25f,3},
            {{-3.15f,-3.42f},.29f,2.2f,1}, {{-3.03f,-3.33f},.16f,-1.1f,0},
            {{-.92f,.76f},.30f,-2.3f,2}, {{-.56f,1.42f},.18f,.74f,3},
            {{.95f,4.14f},.24f,-.4f,2}, {{2.50f,7.28f},.34f,1.64f,0},
            {{5.51f,2.25f},.27f,.36f,1}, {{5.82f,2.15f},.18f,-2.3f,2},
            {{8.02f,5.98f},.35f,-.93f,2}, {{10.75f,5.29f},.24f,1.88f,0},
            {{14.0f,9.15f},.31f,2.14f,3}, {{18.2f,8.72f},.20f,-.54f,2},
            {{-7.82f,-17.3f},.31f,-1.2f,2}, {{-2.48f,-30.4f},.24f,.6f,0},
            {{5.04f,21.1f},.33f,.35f,1}, {{1.97f,30.7f},.23f,2.1f,2},
            {{34.4f,15.0f},.35f,-.42f,3}, {{43.8f,22.45f},.21f,1.9f,2}});
        // Leaf drifts below the western tree and broken fence, then isolated twigs at the fork.
        dress_verge(RenderMesh::GroundDetail, 1.0f, {
            {{-5.50f,-7.74f},1.13f,-.74f,4}, {{-5.15f,-7.20f},.62f,1.93f,4},
            {{-4.90f,-6.64f},.83f,.28f,5}, {{-3.53f,-3.68f},.95f,-.62f,5},
            {{-2.72f,-2.12f},1.05f,1.37f,4}, {{-2.42f,-1.94f},.60f,-2.12f,4},
            {{1.83f,6.80f},.84f,.66f,5}, {{3.92f,11.56f},.76f,-.41f,4},
            {{7.73f,5.95f},.89f,-1.73f,4}, {{10.86f,5.15f},.78f,.13f,5},
            {{-7.87f,-18.35f},1.04f,1.47f,4}, {{4.70f,22.56f},1.06f,-1.14f,4},
            {{4.53f,31.2f},.73f,.31f,5}, {{23.07f,12.81f},.90f,2.56f,4},
            {{34.20f,14.67f},.77f,-.87f,5},
            {{-6.53f,-32.46f},.81f,1.08f,5}, {{-6.84f,-31.98f},.61f,-.38f,4},
            {{-8.24f,-15.35f},.84f,-1.23f,5}, {{-8.33f,-14.91f},.72f,.24f,4},
            {{3.31f,-4.61f},.72f,-.61f,5}, {{4.31f,19.65f},.91f,-1.35f,5},
            {{4.24f,20.09f},.63f,.51f,4}, {{-3.92f,40.21f},.88f,.43f,5},
            {{24.46f,12.96f},.82f,-.87f,5}, {{25.03f,13.31f},.62f,.36f,4},
            {{-4.83f,-5.27f},1.30f,-1.10f,5}, {{-4.61f,-5.66f},.83f,.72f,4},
            {{-4.42f,-5.52f},.57f,-1.83f,4}, {{-2.68f,-2.77f},1.15f,.48f,5},
            {{2.84f,-4.94f},1.12f,-.36f,5}, {{3.18f,-5.17f},.76f,1.92f,4},
            {{7.92f,6.48f},1.21f,-.47f,5}, {{8.51f,6.72f},.87f,2.24f,4},
            {{10.78f,7.60f},.82f,-1.85f,4}, {{11.10f,7.71f},1.06f,.23f,5},
            {{-1.62f,-38.90f},1.13f,-.82f,5}, {{-1.84f,-38.53f},.81f,1.80f,4},
            {{-2.45f,37.84f},1.03f,.91f,5}});
        dress_verge(RenderMesh::Rock, .57f, {
            {{-6.44f,-10.16f},.13f,.82f,3}, {{-6.18f,-9.92f},.065f,-.3f,0},
            {{-1.94f,-6.05f},.11f,1.8f,2}, {{-1.78f,-5.98f},.055f,-.53f,1},
            {{-1.51f,-5.60f},.083f,.28f,0}, {{-2.65f,-2.50f},.15f,-1.18f,2},
            {{-2.84f,-2.55f},.071f,.88f,1}, {{-.44f,1.82f},.086f,2.56f,3},
            {{5.62f,2.20f},.14f,-1.64f,0}, {{5.96f,2.48f},.08f,.61f,2},
            {{6.08f,2.38f},.052f,-.72f,1}, {{8.62f,6.41f},.093f,.24f,2},
            {{4.23f,11.75f},.11f,-.43f,3}, {{13.92f,9.17f},.075f,2.44f,1},
            {{-7.75f,-17.1f},.14f,-.74f,0}, {{4.54f,31.34f},.094f,.57f,2},
            {{4.42f,31.48f},.059f,-.3f,1}, {{23.52f,12.97f},.12f,1.95f,0},
            {{-5.22f,-32.16f},.12f,1.2f,1}, {{-4.95f,-32.47f},.07f,-.4f,0},
            {{-5.37f,-32.03f},.09f,.3f,3}, {{-8.08f,-20.51f},.16f,-.8f,3},
            {{-7.88f,-20.76f},.085f,.4f,1}, {{-8.18f,-21.04f},.065f,.9f,0},
            {{5.03f,19.31f},.135f,1.3f,2}, {{5.19f,19.07f},.08f,-1.4f,0},
            {{16.53f,10.36f},.14f,.52f,1}, {{16.81f,10.51f},.085f,-.74f,0},
            {{17.15f,10.54f},.06f,1.4f,2}, {{24.12f,12.72f},.16f,-.61f,3},
            {{24.46f,12.52f},.09f,.34f,1}, {{24.59f,12.73f},.066f,1.7f,0},
            {{-1.84f,36.12f},.12f,-.43f,2}, {{-1.65f,35.91f},.073f,-1.1f,0},
            // Stones exposed at the break in the western fence and the lip of the fork.
            {{-4.15f,-5.31f},.21f,-.53f,2}, {{-4.00f,-5.06f},.12f,1.66f,0},
            {{-4.28f,-5.74f},.085f,-1.13f,3}, {{-3.81f,-4.97f},.071f,.36f,1},
            {{-4.36f,-6.22f},.14f,1.14f,0}, {{-3.60f,-4.48f},.083f,-.25f,2},
            {{-.69f,1.51f},.24f,1.22f,3}, {{-.35f,1.86f},.14f,-1.64f,1},
            {{-.57f,1.75f},.074f,-.15f,2}, {{-.24f,2.22f},.11f,.54f,0},
            {{.12f,2.53f},.070f,-.86f,2}, {{-.94f,1.32f},.095f,1.98f,1},
            {{4.72f,2.18f},.19f,-1.51f,3}, {{4.98f,2.35f},.11f,.78f,2},
            {{5.27f,2.48f},.075f,2.20f,1}, {{5.44f,2.56f},.12f,-.39f,0},
            {{8.37f,6.13f},.20f,-.31f,0}, {{8.07f,5.99f},.12f,1.06f,2},
            {{8.55f,6.18f},.071f,-1.13f,3}, {{9.04f,6.51f},.09f,.86f,1},
            {{-2.20f,-30.82f},.21f,.19f,2}, {{-2.30f,-31.12f},.14f,-1.12f,0},
            {{-2.47f,-31.30f},.074f,.90f,3}, {{-2.01f,-30.59f},.091f,2.30f,1},
            {{3.41f,24.45f},.17f,-1.71f,0}, {{3.66f,24.09f},.11f,.57f,3},
            {{3.53f,24.38f},.065f,1.10f,1},
            // Gravel deposited among the wet cuts below the cart.
            {{-.94f,-4.34f},.042f,.84f,2}, {{-.86f,-4.16f},.055f,1.59f,1},
            {{-.76f,-4.21f},.032f,-.24f,3}, {{-.69f,-4.25f},.038f,2.86f,2},
            {{-1.16f,-3.92f},.049f,-.86f,1}, {{-5.20f,-7.62f},.053f,.69f,3},
            {{-5.37f,-7.54f},.033f,-1.60f,2}, {{-5.07f,-7.36f},.039f,.16f,1}});
    }
    constexpr std::uint32_t kForestRows = 5;
    constexpr float kForestDepth = 24.0f;
    struct BorderTree { Float2 position; std::uint32_t variation; float size, spacing; std::uint64_t object_id; };
    std::vector<BorderTree> border_trees;
    for (std::uint32_t edge = 0; edge < boundary.count; ++edge)
    {
        const auto from = boundary.points[edge];
        const auto to = boundary.points[
            (edge + 1) % boundary.count];
        const auto segment = Subtract(to, from);
        const auto length = std::sqrt(LengthSquared(segment));
        Require(std::isfinite(length) && length > 0.0f && std::ceil(double(length) / 2.6) <= 0xffffff,
                "border provenance tree range");
        const auto tree_count = std::max(1u, static_cast<std::uint32_t>(
                                                std::ceil(length / 2.6f)));
        const auto tangent = Normalize(segment);
        const auto outward = edge_outward_normals[edge];
        for (std::uint32_t row = 0; row < kForestRows; ++row)
        {
            for (std::uint32_t tree = 0; tree < tree_count; ++tree)
            {
                const auto variation = render_data::SeededNoiseHash(
                    edge * 1'013u + row * 313u + tree * 37u + 0x54524545u);
                const auto t = (static_cast<float>(tree) + 0.5f +
                                (EnvironmentUnit(variation) - 0.5f) * 0.78f) /
                               static_cast<float>(tree_count);
                auto position = Add(from, Multiply(segment, t));
                const float stand = .5f + .5f * render_data::SeededNoiseValue(
                    position.x / 11.0f, position.y / 11.0f, 0x464F5245u);
                const float drift = EnvironmentUnit(variation + 4);
                const float setback = row == 0u ? .25f + 2.6f*(1.0f-stand) + drift
                    : row == 1u ? 3.0f + 5.0f*stand + 2.4f*drift
                    : 5.2f*row - 1.0f + 3.4f*stand + 1.8f*drift;
                position = Add(position,
                               Add(Multiply(outward, setback),
                                   Multiply(tangent,
                                            (EnvironmentUnit(variation + 1) - 0.5f) *
                                                1.25f)));
                const bool at_road = MeadowWornGroundCoverage(Multiply(position, 1.0f / landscape_scale),
                                                             -.70f / landscape_scale) > 0.0f;
                if (row < 2u && at_road) continue;
                const float cover = row == 0u ? .58f + .42f * stand
                    : row == 1u ? .22f + .78f * stand : .40f + .60f * stand;
                if (!(row >= 2u && at_road) && EnvironmentUnit(variation + 3) > cover) continue;
                border_trees.push_back({position, variation,
                         std::clamp(.42f + 1.23f * stand * stand + EnvironmentUnit(variation + 5) * .40f + row * .24f,
                                    .55f, 2.05f), row >= 2u ? .50f : .80f,
                         ProvenanceId(4) | (std::uint64_t(edge) << 48) |
                             (std::uint64_t(row) << 40) | (std::uint64_t(tree) << 8)});
            }
        }
    }
    std::ranges::stable_sort(border_trees, std::ranges::greater{}, &BorderTree::size);
    for (const auto &tree : border_trees)
    {
        const float size = tree_size(tree.variation, tree.size);
        const float radius = crown_radius(tree.variation % 5u, size);
        if (std::ranges::none_of(crowns, [&](const auto &crown) {
                const float spacing = tree.spacing * (radius + crown.second);
                return LengthSquared(Subtract(tree.position, crown.first)) < spacing * spacing;
            }))
            add_tree(tree.position, tree.variation, size, tree.object_id);
    }
    constexpr float kGrassCellSpacing = 1.62f;
    constexpr std::uint32_t kClumpsPerSide = 3;
    constexpr auto kClumpsPerCell = kClumpsPerSide * kClumpsPerSide;
    constexpr float kGrassSubcellSpacing = kGrassCellSpacing / kClumpsPerSide;
    const auto terrain_half_extent = landscape_scale * render_data::kMeadowLandscapeHalfExtent;
    const auto grass_limit = std::min(arena_half_extent + kForestDepth, terrain_half_extent);
    const auto grass_seed = render_data::SeededNoiseHash(static_cast<std::uint32_t>(seed) ^
        render_data::SeededNoiseHash(static_cast<std::uint32_t>(seed >> 32)));
    const auto cells_per_axis = std::ceil(double(arena_half_extent) * 2.0 / kGrassCellSpacing) + 1.0;
    const auto grid_cells_per_axis = std::ceil(double(grass_limit) * 2.0 / kGrassCellSpacing) + 1.0;
    Require(grid_cells_per_axis <= 65535.0,
            "grass provenance coordinate range");
    struct GrassAxisPoint { float position; std::int32_t index; bool original; };
    const auto make_grass_axis = [&] {
        std::vector<GrassAxisPoint> points, outer;
        for (float position = -arena_half_extent - kGrassCellSpacing;
             position >= -grass_limit; position -= kGrassCellSpacing)
            outer.push_back({position, -static_cast<std::int32_t>(outer.size()) - 1, false});
        std::ranges::reverse(outer);
        points.insert(points.end(), outer.begin(), outer.end());
        float position = -arena_half_extent;
        std::int32_t index{};
        for (; position <= arena_half_extent; position += kGrassCellSpacing, ++index)
            points.push_back({position, index, true});
        for (; position <= grass_limit; position += kGrassCellSpacing, ++index)
            points.push_back({position, index, false});
        return points;
    };
    const auto grass_axis = make_grass_axis();
    const auto grass_in_scope = [&](Float2 position) {
        if (boundary.count < 3 || std::abs(position.x) > terrain_half_extent ||
            std::abs(position.y) > terrain_half_extent)
            return false;
        for (std::uint32_t edge = 0; edge < boundary.count; ++edge)
        {
            const auto offset = Subtract(position, boundary.points[edge]);
            if (offset.x * edge_outward_normals[edge].x + offset.y * edge_outward_normals[edge].y > kForestDepth)
                return false;
        }
        return true;
    };
    const auto clear_grass = [&](Float2 position, float soil, std::uint32_t variation) {
        if (!grass_in_scope(position)) return false;
        return !(soil > 0.0f && EnvironmentUnit(variation ^ 0x53484f55u) <= soil);
    };
    struct GrassCommunity { float height, height_growth; std::array<float, 3> color; };
    constexpr std::array<GrassCommunity, kGrassVariantCount> communities{{
        {.40f, .18f, {.84f, .90f, .74f}}, {.54f, .28f, {.78f, .88f, .80f}},
        {.48f, .20f, {.72f, .86f, .68f}}, {.58f, .30f, {.96f, .96f, .74f}},
        {.50f, .24f, {.92f, .96f, .72f}}, {.56f, .28f, {.80f, .94f, .74f}},
        {.52f, .22f, {.62f, .82f, .64f}}, {.52f, .22f, {.72f, .84f, .70f}}}};
    struct GrassSite { float growth, wear, shade; };
    const auto grass_community = [&](Float2 position, const GrassSite &site, std::uint32_t variation) {
        constexpr std::array<float, communities.size()> bias{.02f, .08f, .08f, -.02f, .08f, .06f, .06f, -.08f};
        const auto [growth, wear, shade] = site;
        const std::array<float, communities.size()> habitat{
            1.0f * wear - .30f * growth, .10f * growth - .5f * wear,
            .60f * wear * (1.0f - wear) + .10f * shade, .30f * growth - .9f * wear - .60f * shade,
            -.3f * wear - .05f * shade, .20f * growth - .5f * wear,
            .15f * growth + .15f * shade - .7f * wear, .15f * growth - .7f * wear - .30f * shade};
        std::uint32_t best{};
        float best_score = -10.0f;
        for (std::uint32_t species = 0; species < communities.size(); ++species)
        {
            const float score = bias[species] + habitat[species] +
                .34f * render_data::SeededNoiseValue(position.x / 7.5f, position.y / 7.5f, grass_seed + 101u * (species + 1u)) +
                .46f * render_data::SeededNoiseValue(position.x / 1.7f, position.y / 1.7f, grass_seed + 211u * (species + 1u)) +
                .80f * EnvironmentUnit(variation + 11u + species);
            if (score > best_score)
            {
                best_score = score;
                best = species;
            }
        }
        return best;
    };
    const auto grass_color = [&](Float2 position, const GrassCommunity &community, std::uint32_t variation) {
        const float dry = .5f + .5f * render_data::SeededNoiseValue(position.x / 11.0f, position.y / 11.0f, grass_seed + 907u);
        const float value = (.86f + .14f * EnvironmentUnit(variation + 4u)) * (.88f + .12f * dry);
        const std::array<float, 3> drought{1.0f, .90f + .04f * dry, 1.0f - .28f * dry};
        std::uint32_t packed = 0xFF000000u;
        for (std::uint32_t channel = 0; channel < 3; ++channel)
        {
            const float wet = channel == 0u ? .78f + .22f * dry : 1.0f;
            const float shade = std::clamp(community.color[channel] * drought[channel] * wet * value, 0.0f, 1.0f);
            packed |= static_cast<std::uint32_t>(shade * 255.0f + .5f) << (8u * channel);
        }
        return packed;
    };
    const auto flower_chance = static_cast<float>(std::min(.55, 1800.0 / (cells_per_axis * cells_per_axis)));
    std::vector<WeightedGroundCover> row_covers;
    const auto grass_id = [](const GrassAxisPoint &z, const GrassAxisPoint &x, std::uint32_t member) {
        if (z.original && x.original)
            return ProvenanceId(2) | (std::uint64_t(z.index) << 32) |
                   (std::uint64_t(x.index) << 16) | member;
        const auto encode = [](std::int32_t value) { return std::uint64_t(std::int64_t(value) + 65536); };
        return ProvenanceId(10) | (encode(z.index) << 34) | (encode(x.index) << 16) | member;
    };
    const auto grass_cell = [&](const GrassAxisPoint &z, const GrassAxisPoint &x) {
        return grass_seed ^ (static_cast<std::uint32_t>(z.index) * 0x1f123bb5u) ^
               (static_cast<std::uint32_t>(x.index) * 0x5f356495u);
    };
    const auto grass_growth = [&](Float2 position) {
        return .5f + .5f * render_data::SeededNoiseValue(position.x / 5.0f, position.y / 5.0f, grass_seed);
    };
    // Broadleaf plants come first, so the grass around them stays low enough to show their leaves.
    if (arena_half_extent >= 14.0f)
        for (const auto &grid_z : grass_axis)
            for (const auto &grid_x : grass_axis)
            {
                if (!grid_z.original || !grid_x.original) continue;
                const Float2 position{grid_x.position, grid_z.position};
                const auto cell = grass_cell(grid_z, grid_x);
                const float growth = grass_growth(position);
                if (EnvironmentUnit(cell + 12u) >= .008f + .050f * growth * growth) continue;
                const float size = .85f + .45f * EnvironmentUnit(cell + 13u);
                if (!clear_detail(position, footprint[7] * size)) continue;
                place_detail(position, 7u, (1ull << 54) |
                                 (std::uint64_t(static_cast<std::uint32_t>(grid_z.index)) << 16) |
                                 static_cast<std::uint32_t>(grid_x.index),
                             size, EnvironmentUnit(cell + 14u) * 2.0f * kPi);
                ground_covers.push_back({position, {1.0f, 0.0f}, 0.0f, 1.25f * size, .85f});
            }
    for (const auto &grid_z : grass_axis)
    {
        const float z = grid_z.position;
        row_covers.clear();
        for (const auto &cover : ground_covers)
            if (std::abs(z - cover.center.y) <= std::abs(cover.axis.y)*cover.half_length + cover.verge + .5f*kGrassCellSpacing)
                row_covers.push_back(cover);
        for (const auto &grid_x : grass_axis)
        {
            const float x = grid_x.position;
            const auto cell = grass_cell(grid_z, grid_x);
            const float growth = grass_growth({x, z});
            float canopy{};
            for (const auto &[center, radius] : crowns)
                canopy = std::max(canopy, 1.3f - std::sqrt(LengthSquared(Subtract({x, z}, center))) / radius);
            canopy = std::min(canopy, 1.0f);
            const auto flower_member = render_data::SeededNoiseHash(cell + 7u) % kClumpsPerCell;
            const bool flowering = grid_z.original && grid_x.original && arena_half_extent > 8.0f &&
                EnvironmentUnit(cell + 8u) < flower_chance * (.35f + 1.3f * growth);
            for (std::uint32_t member = 0; member < kClumpsPerCell; ++member)
            {
                const auto variation = render_data::SeededNoiseHash(cell ^ (member * 0x9e3779b9u));
                const Float2 jitter{EnvironmentUnit(variation) - .5f, EnvironmentUnit(variation + 1u) - .5f};
                const Float2 position{x + (float(member % kClumpsPerSide) - 1.0f + .87f * jitter.x) * kGrassSubcellSpacing,
                                      z + (float(member / kClumpsPerSide) - 1.0f + .87f * jitter.y) * kGrassSubcellSpacing};
                const auto local = Multiply(position, 1.0f / landscape_scale);
                const auto ground = MeadowGrassGround(position, local, landscape_scale);
                const bool meadow = arena_half_extent >= 14.0f && MeadowContains(local);
                if (!clear_grass(position, ground.path, variation)) continue;
                float wear = meadow ? std::max(ground.path, MeadowPressed(local)) : ground.path;
                // Props and planted ground cover leave shorter grass around their footprints.
                for (const auto &cover : row_covers) {
                    const auto delta = Subtract(position, cover.center);
                    const float along = std::clamp(delta.x*cover.axis.x + delta.y*cover.axis.y,
                                                   -cover.half_length, cover.half_length);
                    const auto distance_sq = LengthSquared(Subtract(delta, Multiply(cover.axis, along)));
                    wear = std::max(wear, cover.max_wear * (1.0f - distance_sq/(cover.verge*cover.verge)));
                }
                float room = 2.0f;
                for (const auto &solid : grass_exclusions)
                    room = std::min(room, ExclusionDistance(solid, position));
                const float shade = std::max(canopy, .60f * (1.0f - room / 1.2f));
                const auto species = grass_community(position, {growth, wear, shade}, variation);
                const auto &community = communities[species];
                const auto height = std::lerp(community.height + community.height_growth * growth,
                    .25f + .14f * growth, wear) * (1.0f - .32f * (meadow ? ground.bare : 0.0f));
                const auto width = (.50f + height * .72f) * (1.0f + EnvironmentUnit(variation + 2u) * .14f);
                const float fit = grass_fit(local, width, height);
                if (height * fit < .035f) continue;
                const float narrow = std::clamp(room / width, 0.0f, 1.0f);
                if (narrow < .12f) continue;
                const auto yaw = EnvironmentUnit(variation + 3u) * 2.0f * kPi;
                add_environment({position.x, 0.0f, position.y}, yaw,
                    {width * std::min(fit, narrow), height * std::min(fit, std::sqrt(narrow)), width * std::min(fit, narrow)},
                    grass_color(position, community, variation),
                    RenderMesh::Grass, species, grass_id(grid_z, grid_x, member));
                if (flowering && member == flower_member)
                {
                    constexpr std::array<std::uint32_t, 6> kColonies{0u, 0u, 0u, 1u, 1u, 2u};
                    const auto flower = kColonies[render_data::SeededNoiseHash(cell + 9u) % kColonies.size()];
                    const auto key = (1ull << 55) |
                        (std::uint64_t(static_cast<std::uint32_t>(grid_z.index)) << 32) |
                        (std::uint64_t(static_cast<std::uint32_t>(grid_x.index)) << 16);
                    const auto sprigs = 2u + static_cast<std::uint32_t>(5.0f * EnvironmentUnit(cell + 10u));
                    const float stretch = EnvironmentUnit(cell + 11u) * 2.0f * kPi;
                    for (std::uint32_t sprig = 0; sprig < sprigs; ++sprig)
                    {
                        const auto seed = render_data::SeededNoiseHash(cell + 31u + sprig);
                        const float angle = EnvironmentUnit(seed) * 2.0f * kPi;
                        const float reach = sprig == 0u ? 0.0f : .25f + .95f * EnvironmentUnit(seed + 1u);
                        const Float2 offset{1.5f * reach * std::cos(angle), .6f * reach * std::sin(angle)};
                        detail_patch({position.x + offset.x * std::cos(stretch) - offset.y * std::sin(stretch),
                                      position.y + offset.x * std::sin(stretch) + offset.y * std::cos(stretch)},
                                     flower, key | sprig, .62f + .42f * EnvironmentUnit(seed + 2u),
                                     EnvironmentUnit(seed + 3u) * 2.0f * kPi);
                    }
                }
            }
        }
    }
    for (std::size_t index = 0; index < grass_exclusions.size(); ++index)
    {
        const auto &solid = grass_exclusions[index];
        std::uint32_t tuft{};
        if (solid.headroom > 0.0f)
        {
            constexpr float kTuftSpacing = .24f;
            for (float z = -solid.half.y; z < solid.half.y; z += kTuftSpacing)
                for (float x = -solid.half.x; x < solid.half.x; x += kTuftSpacing, ++tuft)
                {
                    const auto variation = render_data::SeededNoiseHash(grass_seed ^
                        (static_cast<std::uint32_t>(index) * 0x1f123bb5u) ^ (tuft * 0x9e3779b9u));
                    const Float2 offset{x + kTuftSpacing * EnvironmentUnit(variation), z + kTuftSpacing * EnvironmentUnit(variation + 1u)};
                    const Float2 position{solid.center.x + offset.x * solid.axis.x - offset.y * solid.axis.y,
                                          solid.center.y + offset.x * solid.axis.y + offset.y * solid.axis.x};
                    const auto local = Multiply(position, 1.0f / landscape_scale);
                    if (!clear_grass(position, MeadowGrassGround(position, local, landscape_scale).path, variation)) continue;
                    const float height = solid.headroom * (.6f + .4f * EnvironmentUnit(variation + 2u));
                    add_environment({position.x, 0.0f, position.y}, EnvironmentUnit(variation + 3u) * 2.0f * kPi,
                        {.26f, height, .26f}, grass_color(position, communities[0], variation), RenderMesh::Grass, 0u,
                        ProvenanceId(11) | (std::uint64_t(index) << 16) | tuft);
                }
        }
        for (const float fringe : {.12f, .27f, .46f})
        {
            const float corner = solid.radius + fringe;
            const float perimeter = 4.0f * (solid.half.x + solid.half.y) + 2.0f * kPi * corner;
            const auto count = static_cast<std::uint32_t>(perimeter / (.12f + .42f * fringe));
            for (std::uint32_t member = 0; member < count; ++member, ++tuft)
            {
                const auto variation = render_data::SeededNoiseHash(grass_seed ^
                    (static_cast<std::uint32_t>(index) * 0x1f123bb5u) ^ (tuft * 0x9e3779b9u));
                const float angle = (float(member) + EnvironmentUnit(variation)) * 2.0f * kPi / float(count);
                const Float2 ray{std::cos(angle), std::sin(angle)};
                const Float2 extent{solid.half.x + corner, solid.half.y + corner};
                const float length = 1.0f / std::max(std::abs(ray.x) / extent.x, std::abs(ray.y) / extent.y);
                const Float2 edge{std::clamp(ray.x * length, -solid.half.x, solid.half.x),
                                  std::clamp(ray.y * length, -solid.half.y, solid.half.y)};
                const auto out = Normalize(Subtract(Multiply(ray, length), edge));
                const Float2 offset = Add(edge, Multiply(out, corner + .10f * EnvironmentUnit(variation + 1u)));
                const Float2 position{solid.center.x + offset.x * solid.axis.x - offset.y * solid.axis.y,
                                      solid.center.y + offset.x * solid.axis.y + offset.y * solid.axis.x};
                const auto local = Multiply(position, 1.0f / landscape_scale);
                if (!clear_grass(position, MeadowGrassGround(position, local, landscape_scale).path, variation)) continue;
                const float height = .22f + .20f * EnvironmentUnit(variation + 2u);
                float room = .60f;
                for (const auto &other : grass_exclusions)
                    room = std::min(room, ExclusionDistance(other, position));
                if (room < .06f || grass_fit(local, room, height) < 1.0f) continue;
                add_environment({position.x, 0.0f, position.y}, EnvironmentUnit(variation + 3u) * 2.0f * kPi,
                    {room, height, room}, grass_color(position, communities[0], variation), RenderMesh::Grass,
                    variation % 2u, ProvenanceId(11) | (std::uint64_t(index) << 16) | tuft);
            }
        }
    }
    if (arena_half_extent > 8.0f)
    {
        for (std::size_t index = 0; index < std::min<std::size_t>(obstacles.size(), 64); ++index)
        {
            const auto &obstacle = obstacles[index];
            if (obstacle.kind == ArenaObstacleKind::Prop) continue;
            const auto variation = render_data::SeededNoiseHash(static_cast<std::uint32_t>(index) + 0x4c495454u);
            const auto angle = EnvironmentUnit(variation) * 2.0f * kPi;
            const auto distance = ObstacleVisualRadius(obstacle) + 1.2f;
            const Float2 position{obstacle.center.x + std::cos(angle) * distance,
                                  obstacle.center.y + std::sin(angle) * distance};
            detail_patch(position, obstacle.kind == ArenaObstacleKind::Tree ? 4u : 5u,
                         0x100000u | static_cast<std::uint32_t>(index),
                         0.85f + EnvironmentUnit(variation + 1u) * 0.25f, angle);
        }
    }
    // HLOD hashes canonical stable-ID order, independent of interleaved placement categories.
    std::ranges::sort(layout.eligible_static_members, {}, &EnvironmentStaticMember::stable_id);
    Sha256Stream digest;
    HashWord(digest, kEnvironmentLayoutAbi);
    HashWord(digest, static_cast<std::uint32_t>(layout.eligible_static_members.size()));
    for (const auto &member : layout.eligible_static_members)
    {
        const auto &instance = layout.instances[member.instance_index];
        HashId(digest, member.stable_id);
        HashId(digest, member.object_id);
        HashWord(digest, static_cast<std::uint32_t>(instance.mesh));
        HashWord(digest, instance.environment_variant);
        HashWord(digest, instance.color_rgba);
        for (const float value : {instance.position.x, instance.position.y, instance.position.z,
                                 instance.yaw, instance.scale.x, instance.scale.y, instance.scale.z})
            HashWord(digest, std::bit_cast<std::uint32_t>(value == 0.0f ? 0.0f : value));
    }
    layout.eligible_digest = digest.Finish();
    return layout;
}

} // namespace hs
