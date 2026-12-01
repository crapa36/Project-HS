#include <hs/presentation/environment_layout.hpp>
#include <hs/presentation/meadow_surface.hpp>
#include <hs/core/sha256.hpp>
#include <hs/render_data/material_noise.hpp>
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
struct GrassGround { float bare, path; };
GrassGround MeadowGrassGround(Float2 position, float road) noexcept
{
    const auto seed = render_data::kMeadowSurfaceSeed;
    const auto warp_x = render_data::SeededNoiseValue(position.x / 7.0f, position.y / 7.0f, seed + 413u);
    const auto warp_y = render_data::SeededNoiseValue(position.x / 7.0f, position.y / 7.0f, seed + 827u);
    const auto meso = render_data::SeededNoiseValue(position.x / .85f, position.y / .85f, seed + 571u);
    const auto patch = render_data::SeededNoiseValue((position.x + 2.0f * warp_x) / 16.0f,
        (position.y + 2.0f * warp_y) / 16.0f, seed + 9u);
    const auto value = patch + .045f * meso;
    const auto t = std::clamp((value - .35f) / (.80f - .35f), 0.0f, 1.0f);
    const float edge = meso * .52f + warp_x * .19f + warp_y * .12f;
    const float path = std::clamp((road + edge * (4 * road * (1 - road)) - .12f) / .76f, 0.0f, 1.0f);
    return {.48f * t * t * (3.0f - 2.0f * t), path * path * (3.0f - 2.0f * path)};
}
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
        position.y += MeadowGroundHeight({position.x / landscape_scale, position.z / landscape_scale});
        RenderInstance instance{
            position, yaw, scale, color, mesh, stable_id, 0,
            static_cast<std::uint32_t>(seed ^ (seed >> 32)), variant};
        PopulateRenderInstanceIdentity(instance);
        Require(layout.instances.size() < 3'000'000, "layout allocation cap");
        if (object_id != 0)
            layout.eligible_static_members.push_back({stable_id, object_id,
                static_cast<std::uint32_t>(layout.instances.size())});
        layout.instances.push_back(instance);
    };
    const auto add_tree = [&](Float2 position, std::uint32_t variation,
                              float size_multiplier, std::uint64_t object_id, bool fixed_scale = false) {
        const auto size = size_multiplier * (fixed_scale ? 1.0f : 0.85f + EnvironmentUnit(variation) * 0.3f);
        const auto yaw = EnvironmentUnit(variation + 2) * 2.0f * kPi;
        const auto variant = variation % 5;
        if (variant >= 3u)
        {
            add_environment({position.x, 0.0f, position.y}, yaw, {size, size, size},
                            0xFFFFFFFFu, RenderMesh::GroundDetail, variant == 3u ? 26u : 27u,
                            object_id | 1u, object_id);
            return;
        }
        // Sink the radial root tips into the hillside while keeping the joined canopy on the trunk.
        const Float3 base{position.x, -.19f * size, position.y};
        constexpr std::array<Float3, 3> species_scale{{{1.30f,.89f,1.23f}, {1.03f,1.02f,.99f}, {.68f,1.24f,.76f}}};
        const auto scale = Float3{size * species_scale[variant].x, size * species_scale[variant].y,
                                  size * species_scale[variant].z};
        add_environment(base, yaw, scale,
                        0xFFFFFFFFu, RenderMesh::TreeTrunk, variant, object_id | 1u, object_id);
        add_environment(base, yaw, scale,
                        0xFFFFFFFFu, RenderMesh::TreeCanopy, variant, object_id | 2u, object_id);
    };

    layout.instances.insert(layout.instances.end(), meadow_surfaces.begin(), meadow_surfaces.end());

    for (std::size_t index = 0; index < obstacles.size(); ++index)
    {
        const auto &obstacle = obstacles[index];
        if (obstacle.kind == ArenaObstacleKind::Prop) continue;
        const auto variation = render_data::SeededNoiseHash(static_cast<std::uint32_t>(index) +
                                               0x524F434Bu);
        if (obstacle.kind == ArenaObstacleKind::Tree)
            add_tree(obstacle.center, variation,
                     ObstacleVisualRadius(obstacle) / 1.0409733f, ProvenanceId(3) | (std::uint64_t(index) << 8), true);
        else
        {
            constexpr std::array rock_radius{1.202624f, 1.155475f, 1.373369f, 1.245674f};
            const auto scale = ObstacleVisualRadius(obstacle) / rock_radius[variation % 4];
            add_environment({obstacle.center.x, 0.0f, obstacle.center.y},
                            EnvironmentUnit(variation + 3) * 2.0f * kPi,
                            {scale, scale, scale},
                            (variation & 1u) ? 0xFF76766Fu : 0xFF8A897Du,
                            RenderMesh::Rock, variation % 4,
                            ProvenanceId(3) | (std::uint64_t(index) << 8) | 1u,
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
        for (std::uint32_t row = 0; row < 3; ++row)
        {
            for (std::uint32_t tree = 0; tree < tree_count; ++tree)
            {
                const auto variation = render_data::SeededNoiseHash(
                    edge * 1'013u + row * 313u + tree * 37u + 0x54524545u);
                const auto t = (static_cast<float>(tree) + 0.5f +
                                (EnvironmentUnit(variation) - 0.5f) * 0.78f) /
                               static_cast<float>(tree_count);
                auto position = Add(from, Multiply(segment, t));
                // Let neighbouring trees share a clearing or a tall stand across the polygon's corners.
                const float stand = .5f + .5f * render_data::SeededNoiseValue(
                    position.x / 11.0f, position.y / 11.0f, 0x464F5245u);
                const float drift = EnvironmentUnit(variation + 4);
                const float setback = row == 0u ? .25f + 2.6f*(1.0f-stand) + drift
                    : row == 1u ? 3.0f + 5.0f*stand + 2.4f*drift
                    : 9.4f + 3.4f*stand + 1.8f*drift;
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
                // Fill the end of the road with the rear stand and let the other gaps reveal depth.
                if (!(row == 2u && at_road) && EnvironmentUnit(variation + 3) > cover) continue;
                add_tree(position, variation,
                         std::clamp(.42f + 1.23f * stand * stand + EnvironmentUnit(variation + 5) * .40f + row * .24f,
                                    .55f, 2.05f),
                         ProvenanceId(4) | (std::uint64_t(edge) << 48) |
                             (std::uint64_t(row) << 40) | (std::uint64_t(tree) << 8));
            }
        }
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
        // Stumps and fallen logs read at 1.35x, hearths at 2x (level.json collision matches).
        if (variant == 22u) size *= 2.0f;
        else if (variant == 8u || variant == 17u || variant == 24u || variant == 25u) size *= 1.35f;
        else if (variant == 16u) size *= 1.5f; // Sacks.
        const auto id = ProvenanceId(5) | key;
        add_environment({position.x, 0.0f, position.y}, yaw, {size, size, size},
                        0xFFFFFFFFu, RenderMesh::GroundDetail, variant, id,
                        HasEnvironmentWind(RenderMesh::GroundDetail, variant) ? 0u : id);
        if (variant >= 7u) prop_footprints.emplace_back(position, footprint[variant] * size);
        if (variant == 17u || variant == 21u || variant == 24u || variant == 25u) {
            const float length = variant == 17u ? 2.71f : variant == 24u ? 3.25f : 2.33f;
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
        place_detail({4.5f, -6.62f}, 11u, 0x20000bu, .92f, 2.64f);
        field_prop({3.72f, -4.75f}, -.78f, 14u, 0x500002u, .95f);
        place_detail({4.58f, -4.15f}, 6u, 0x200006u, .94f, .73f);
        field_prop({-4.90f, -2.85f}, -1.26f, 14u, 0x500001u, .88f);
        place_detail({-7.4f, -3.6f}, 7u, 0x500020u, 1.0f, .3f);
        place_detail({-10.29f, -9.44f}, 17u, 0x600020u, 1.0f, 2.99f);
        place_detail({-8.09f, -7.48f}, 18u, 0x600030u, 1.0f, -0.6f);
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
        // A loose hay yard and its damaged loading crates sit well west of the widened main road.
        field_prop({-4.05f, 31.66f}, -0.55f, 21u, 0x823100u, 1.08f);
        field_prop({-5.75f, 33.24f}, -0.21f, 9u, 0x823101u, .92f);
        field_prop({-2.1f, 33.2f}, -0.95f, 10u, 0x823102u, .88f);
        field_prop({-5.0f, 29.0f}, -0.03f, 11u, 0x823103u, .90f);
        // A cold hearth and the log used as a seat occupy the scuffed clearing.
        const auto &fork_hearth = render_data::kMeadowForkHearth;
        place_detail(Multiply({fork_hearth[0], fork_hearth[1]}, landscape_scale), 22u, 0x820000u, 1.75f, .28f);
        place_detail(Multiply({-7.92f, 3.0f}, landscape_scale), 17u, 0x820001u, 1.45f, -2.54f);
        place_detail(Multiply({-4.8f, 1.2f}, landscape_scale), 20u, 0x820002u, 1.0f, -0.9f);
        place_detail(Multiply({-4.2f, 6.7f}, landscape_scale), 16u, 0x820003u, .91f, -1.93f);
        place_detail(Multiply({-8.19f, 7.32f}, landscape_scale), 8u, 0x820004u, .83f, -1.58f);
        place_detail(Multiply({-3.5f, 3.8f}, landscape_scale), 23u, 0x820005u, .88f, -.94f);
        // The exposed eastern pasture has a work area beside the pine and boulder.
        field_prop({35.26f, -9.74f}, 0.5f, 21u, 0x823110u, 1.02f);
        field_prop({33.9f, -12.7f}, 2.24f, 11u, 0x823112u, .90f);
        field_prop({37.08f, -12.31f}, -1.73f, 24u, 0x823113u, .98f);
        field_prop({33.0f, -9.42f}, -2.61f, 9u, 0x823114u, .96f);
        // Field hay remains behind the rail; the cart lost a barrel on its downhill side.
        place_detail({10.8f, .8f}, 21u, 0x820006u, 1.07f, -.44f);
        place_detail({2.92f, -7.13f}, 12u, 0x820007u, .91f, 2.11f);
        field_prop({7.45f, 2.10f}, -.53f, 14u, 0x820008u, .92f);
        field_prop({10.55f, 3.75f}, -.47f, 15u, 0x820009u, .98f);
        place_detail({7.84f, .0f}, 23u, 0x82000au, .78f, -2.64f);
        place_detail({8.85f, 7.61f}, 23u, 0x82000bu, 1.04f, -.44f);
        place_detail({-9.98f, 5.83f}, 18u, 0x82000cu, .87f, 0.71f);
        place_detail({-11.86f, 7.47f}, 7u, 0x82000du, 1.75f, .23f);
        place_detail({-10.68f, 7.98f}, 7u, 0x82000eu, 1.14f, -1.29f);
        place_detail({10.68f, 11.57f}, 7u, 0x82000fu, 1.62f, .84f);
        place_detail({11.91f, 11.26f}, 7u, 0x820010u, 1.01f, -1.15f);
        place_detail({-6.91f, -9.47f}, 7u, 0x820011u, 1.31f, -.44f);
        field_prop({12.83f, 18.17f}, 0.42f, 8u, 0x820012u, .86f);
        field_prop({12.5f, 21.8f}, -1.74f, 23u, 0x820013u, .89f);
        field_prop({10.16f, 20.25f}, 2.09f, 17u, 0x820014u, 1.10f);
        // The north verge shelters a deadfall; brush catches against its root end.
        field_prop({-8.5f, 34.59f}, 1.8f, 17u, 0x821000u, 1.24f);
        field_prop({-10.89f, 32.07f}, .76f, 7u, 0x821001u, 1.36f);
        field_prop({-8.88f, 31.48f}, .49f, 23u, 0x821002u, 1.06f);
        field_prop({-7.82f, 33.42f}, -1.06f, 5u, 0x821003u, 1.19f);
        // Mossy stones and brambles collect against the boulder beside the hunting trail.
        field_prop({19.21f, 13.57f}, 0.38f, 18u, 0x821004u, .88f);
        field_prop({17.73f, 14.52f}, 1.14f, 18u, 0x821005u, .48f);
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
        // A second cut near the south meadow explains the wood left under the tree.
        field_prop({11.73f, -32.33f}, 2.29f, 8u, 0x821009u, 1.15f);
        field_prop({8.31f, -32.11f}, -0.46f, 17u, 0x82100au, .93f);
        field_prop({10.84f, -33.19f}, -.96f, 5u, 0x82100bu, .89f);
        // Old forest floor, away from the standing tree and open paths.
        field_prop({-32.4f, 3.15f}, -2.21f, 25u, 0x822000u, .95f);
        field_prop({-34.7f, 7.9f}, 2.34f, 8u, 0x822002u, .72f);
        field_prop({-32.5f, 5.5f}, -.48f, 23u, 0x822003u, .90f);
        field_prop({-33.5f, 1.0f}, .25f, 18u, 0x822004u, .75f);
        field_prop({-34.0f, 3.1f}, .0f, 4u, 0x822005u, 1.05f);
        field_prop({-36.7f, 1.4f}, .42f, 5u, 0x822006u, .85f);
        // A recent deadfall rests below the southeast tree; its crown-side clutter stays clear.
        field_prop({22.7f, -18.2f}, -2.06f, 24u, 0x822010u, 1.00f);
        field_prop({20.7f, -15.5f}, 1.83f, 8u, 0x822013u, .80f);
        field_prop({22.0f, -21.0f}, -0.26f, 20u, 0x822014u, .85f);
        field_prop({23.6f, -22.4f}, 0.76f, 16u, 0x822015u, .80f);
        field_prop({29.0f, -25.7f}, 1.2f, 18u, 0x822016u, .80f);
        field_prop({26.3f, -25.1f}, -.7f, 5u, 0x822017u, .90f);
        field_prop({21.6f, -24.5f}, .35f, 4u, 0x822018u, 1.10f);
        field_prop({28.1f, -27.1f}, -.8f, 5u, 0x822019u, .75f);
        // The southwest clearing is an old, small camp centered on its cold hearth.
        const auto &southwest_hearth = render_data::kMeadowSouthwestHearth;
        field_prop(Multiply({southwest_hearth[0], southwest_hearth[1]}, landscape_scale),
                   2.93f, 22u, 0x822020u, 1.75f);
        field_prop({-27.04f, -18.07f}, -0.77f, 25u, 0x822021u, 1.19f);
        field_prop({-20.5f, -23.0f}, 0.95f, 8u, 0x822024u, .80f);
        field_prop({-22.3f, -18.4f}, -0.33f, 20u, 0x822025u, .90f);
        field_prop({-25.92f, -15.85f}, 0.35f, 16u, 0x822026u, .85f);
        field_prop({-29.5f, -22.8f}, .4f, 18u, 0x822027u, .85f);
        field_prop({-26.5f, -15.8f}, -.8f, 5u, 0x822028u, .90f);
        field_prop({-21.8f, -25.5f}, -.36f, 21u, 0x823120u, 1.0f);
        field_prop({-20.85f, -19.88f}, -1.87f, 9u, 0x823121u, .92f);
        field_prop({-28.0f, -24.8f}, -2.94f, 12u, 0x823122u, .70f);
        field_prop({-19.16f, -17.34f}, -1.11f, 24u, 0x823123u, 1.30f);
        // The northwestern work stop has scattered gear but no fire or fence.
        field_prop({-34.0f, 22.2f}, -1.49f, 24u, 0x822031u, 1.00f);
        field_prop({-37.3f, 26.0f}, -1.67f, 8u, 0x822033u, .80f);
        field_prop({-25.6f, 24.6f}, 0.01f, 20u, 0x822034u, .85f);
        field_prop({-28.0f, 24.3f}, -1.25f, 16u, 0x822035u, .85f);
        field_prop({-36.7f, 19.0f}, 1.1f, 18u, 0x822036u, .80f);
        field_prop({-28.5f, 27.0f}, -.7f, 5u, 0x822037u, .90f);
        field_prop({-31.0f, 27.5f}, -2.48f, 9u, 0x823130u, 1.0f);
        // Smaller, distinct finds keep the exposed edge clear around its old tree.
        field_prop({31.5f, 29.2f}, -0.15f, 25u, 0x822040u, .95f);
        field_prop({38.2f, 30.5f}, 1.81f, 8u, 0x822041u, .80f);
        field_prop({32.0f, 26.4f}, .6f, 18u, 0x822042u, .85f);
        field_prop({35.8f, 30.0f}, -0.44f, 10u, 0x823111u, .90f);
        // A loose sack and a second haystack sit beyond the southern road bend.
        field_prop({9.11f, -41.84f}, 0.81f, 16u, 0x822050u, .90f);
        field_prop({11.1f, -42.77f}, -0.2f, 21u, 0x822051u, .95f);
        field_prop({7.44f, -42.21f}, 1.74f, 9u, 0x823140u, .92f);
        field_prop({13.0f, -40.6f}, -2.93f, 10u, 0x823141u, .95f);
        field_prop({7.2f, -39.6f}, -0.76f, 11u, 0x823142u, .90f);
        field_prop({13.19f, -43.35f}, 2.19f, 12u, 0x823143u, 1.0f);
        // Branches and a recent fall under the northwestern edge canopy.
        field_prop({-36.0f, 40.0f}, -0.42f, 24u, 0x822060u, 1.00f);
        field_prop({-32.5f, 38.8f}, -.8f, 5u, 0x822061u, .95f);
        field_prop({-34.0f, 42.0f}, .2f, 7u, 0x822062u, .75f);
        // A rotted log and debris sit just beyond the southern wetland edge.
        field_prop({-10.7f, -34.2f}, -0.05f, 25u, 0x822070u, 1.00f);
        field_prop({-5.09f, -34.9f}, -0.3f, 18u, 0x822071u, .80f);
        field_prop({-8.9f, -31.6f}, .9f, 5u, 0x822072u, .90f);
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
        const Float2 rock{-5.7f, -4.5f};
        const auto rock_id = ProvenanceId(9) | 0x200u;
        add_environment({rock.x, 0, rock.y}, .6f, {.42f,.38f,.42f}, 0xFF8A897Du,
                        RenderMesh::Rock, 1u, rock_id, rock_id);
        prop_footprints.emplace_back(rock, .55f);
        const Float2 tree{-8.8f, -5.8f};
        add_tree(tree, 0x51554554u, .65f, ProvenanceId(9) | 0x100u, true);
        prop_footprints.emplace_back(tree, 1.1f);
        constexpr std::array<Float2, 6> pine_stands{{
            {-18.0f, 14.0f}, {-25.0f, 16.0f}, {22.0f, 8.0f},
            {28.0f, 5.0f}, {32.0f, -10.0f}, {-12.0f, -16.0f}}};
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
                add_tree(stands[index], variation, size,
                    ProvenanceId(9) | (object_base + index * 0x100u), false);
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
                     ProvenanceId(9) | (0x2000u + (std::uint64_t(i) << 8)), true);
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
    constexpr float kGrassCellSpacing = 1.79f;
    constexpr std::uint32_t kClumpsPerSide = 3;
    constexpr auto kClumpsPerCell = kClumpsPerSide * kClumpsPerSide;
    constexpr float kGrassSubcellSpacing = kGrassCellSpacing / kClumpsPerSide;
    const auto terrain_half_extent = landscape_scale * render_data::kMeadowLandscapeHalfExtent;
    const auto grass_limit = std::min(arena_half_extent + 10.5f, terrain_half_extent);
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
            if (offset.x * edge_outward_normals[edge].x + offset.y * edge_outward_normals[edge].y > 10.5f)
                return false;
        }
        return true;
    };
    const auto clear_grass = [&](Float2 position, float soil, std::uint32_t variation) {
        if (!grass_in_scope(position)) return false;
        if (soil > 0.0f && EnvironmentUnit(variation ^ 0x53484f55u) <= soil) return false;
        return std::ranges::none_of(obstacles, [&](const auto &obstacle) {
            if (obstacle.kind == ArenaObstacleKind::Prop) return false;
            const float radius = obstacle.kind == ArenaObstacleKind::Tree
                ? std::max(.19f, obstacle.radius) : obstacle.radius;
            return LengthSquared(Subtract(position, obstacle.center)) < radius * radius;
        });
    };
    const auto flower_chance = static_cast<float>(std::min(.28, 700.0 / (cells_per_axis * cells_per_axis)));
    std::vector<WeightedGroundCover> row_covers;
    const auto grass_id = [](const GrassAxisPoint &z, const GrassAxisPoint &x, std::uint32_t member) {
        if (z.original && x.original)
            return ProvenanceId(2) | (std::uint64_t(z.index) << 32) |
                   (std::uint64_t(x.index) << 16) | member;
        const auto encode = [](std::int32_t value) { return std::uint64_t(std::int64_t(value) + 65536); };
        return ProvenanceId(10) | (encode(z.index) << 34) | (encode(x.index) << 16) | member;
    };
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
            const auto cell = grass_seed ^ (static_cast<std::uint32_t>(grid_z.index) * 0x1f123bb5u) ^
                (static_cast<std::uint32_t>(grid_x.index) * 0x5f356495u);
            const float growth = .5f + .5f * render_data::SeededNoiseValue(x / 5.0f, z / 5.0f, grass_seed);
            const auto dominant = std::min(3u, static_cast<std::uint32_t>(4.0f * growth));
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
                const auto ground = MeadowGrassGround(position, MeadowWornGroundCoverage(local));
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
                const auto source_height = std::lerp(.36f + .38f * growth * growth,
                    .10f + .06f * growth, wear) * (1.0f - .32f * (meadow ? ground.bare : 0.0f));
                const auto source_width = (.14f + source_height * 1.4f) *
                    (1.0f + EnvironmentUnit(variation + 2u) * .14f);
                const auto height = source_height * .9f;
                const auto width = source_width * .9f;
                const float fit = grass_fit(local, width, height);
                if (height * fit < .035f) continue;
                const auto yaw = EnvironmentUnit(variation + 3u) * 2.0f * kPi;
                const auto shade = growth + EnvironmentUnit(variation + 4u) * .12f;
                const float blade_choice = static_cast<float>((variation >> 8u) & 0xffu) / 256.0f;
                const auto grass_variant = blade_choice < .80f * wear + .42f * (1.0f - growth) ? 0u :
                    ((variation & 4u) ? dominant : variation % 4u);
                add_environment({position.x, 0.0f, position.y}, yaw, {width * fit, height * fit, width * fit},
                    shade > .7f ? 0xFFE8F0E6u : shade < .42f ? 0xFFF0F5FAu : 0xFFF3F8F0u,
                    RenderMesh::Grass, grass_variant, grass_id(grid_z, grid_x, member));
                if (flowering && member == flower_member)
                {
                    const auto species = render_data::SeededNoiseHash(cell + 9u) % 4u;
                    const auto key = (1ull << 55) |
                        (std::uint64_t(static_cast<std::uint32_t>(grid_z.index)) << 32) |
                        (std::uint64_t(static_cast<std::uint32_t>(grid_x.index)) << 16);
                    detail_patch(position, species, key, .80f + .32f * EnvironmentUnit(cell + 10u), yaw);
                }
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
