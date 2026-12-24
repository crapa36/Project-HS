#pragma once

#include "renderer_quality.hpp"
#include <hs/render_data/material_schema.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace hs
{
inline constexpr std::size_t kInstanceArcherBucket = 0;
inline constexpr std::size_t kInstanceMonsterBucketBegin = 1;
inline constexpr std::size_t kInstanceProjectileBucket = 7;
inline constexpr std::size_t kInstanceEnvironmentBucketBegin = 8;
inline constexpr std::size_t kInstanceTerrainBucket =
    kInstanceEnvironmentBucketBegin + render_data::kEnvironmentMaterialNames.size();
inline constexpr std::size_t kInstanceOtherBucket = kInstanceTerrainBucket + 1;
inline constexpr std::size_t kInstanceItemBucketBegin = kInstanceOtherBucket + 1;
inline constexpr std::size_t kInstanceBucketCount = kInstanceItemBucketBegin + kItemShapeCount;

[[nodiscard]] constexpr bool IsItemMesh(RenderMesh mesh) noexcept
{
    return mesh == RenderMesh::Pickup || mesh == RenderMesh::PlayerProjectile;
}
[[nodiscard]] inline std::size_t ItemShapeOrdinal(const RenderInstance &source) noexcept
{
    return source.mesh == RenderMesh::PlayerProjectile ? static_cast<std::size_t>(ItemShape::Arrow)
        : std::min<std::size_t>(source.environment_variant, static_cast<std::size_t>(ItemShape::Chest));
}

[[nodiscard]] inline auto BuildRenderInstanceOrder(
    std::span<const RenderInstance> sources, float foliage_density,
    std::vector<std::uint32_t> &source_indices,
    std::span<const std::uint32_t> original_ordinals = {})
{
    const auto bucket_for = [](const RenderInstance &source) -> std::size_t {
        if (source.mesh == RenderMesh::Archer) return kInstanceArcherBucket;
        if (source.mesh >= RenderMesh::MonsterMelee && source.mesh <= RenderMesh::BossFinal)
            return kInstanceMonsterBucketBegin + static_cast<std::size_t>(source.mesh) -
                   static_cast<std::size_t>(RenderMesh::MonsterMelee);
        if (source.mesh == RenderMesh::EnemyProjectile) return kInstanceProjectileBucket;
        if (source.mesh == RenderMesh::MeadowSurface || source.mesh == RenderMesh::GroundDetail ||
            (source.mesh >= RenderMesh::TreeTrunk && source.mesh <= RenderMesh::Grass))
            return kInstanceEnvironmentBucketBegin +
                   render_data::EnvironmentGeometryOrdinal(source.mesh, source.environment_variant);
        if (IsItemMesh(source.mesh)) return kInstanceItemBucketBegin + ItemShapeOrdinal(source);
        return source.mesh == RenderMesh::Ground || source.mesh == RenderMesh::DirtPatch
            ? kInstanceTerrainBucket : kInstanceOtherBucket;
    };
    std::array<std::pair<std::size_t, std::size_t>, kInstanceBucketCount> ranges{};
    for (std::size_t index = 0; index < sources.size(); ++index)
        if (RetainDecorativeFoliage(sources[index],
                original_ordinals.empty() ? index : original_ordinals[index], foliage_density))
            ++ranges[bucket_for(sources[index])].second;
    std::array<std::size_t, kInstanceBucketCount> cursors{};
    std::size_t count{};
    for (std::size_t bucket = 0; bucket < ranges.size(); ++bucket)
    {
        ranges[bucket].first = cursors[bucket] = count;
        count += ranges[bucket].second;
    }
    source_indices.resize(count);
    for (std::size_t index = 0; index < sources.size(); ++index)
        if (RetainDecorativeFoliage(sources[index],
                original_ordinals.empty() ? index : original_ordinals[index], foliage_density))
            source_indices[cursors[bucket_for(sources[index])]++] =
                static_cast<std::uint32_t>(index);
    return ranges;
}

inline constexpr std::size_t kMonsterLodCount = 3;
inline constexpr std::size_t kMonsterFamilyCount = kInstanceProjectileBucket - kInstanceMonsterBucketBegin;

struct MonsterLodInstanceOrder
{
    std::array<std::pair<std::size_t, std::size_t>, kInstanceBucketCount> ranges{};
    std::array<std::pair<std::size_t, std::size_t>,
        kMonsterFamilyCount * kMonsterLodCount> monster_lod_ranges{};
};

[[nodiscard]] inline std::optional<MonsterLodInstanceOrder> BuildRenderInstanceOrderWithMonsterLods(
    std::span<const RenderInstance> sources, std::span<const std::uint16_t> selected_lods,
    float foliage_density, std::vector<std::uint32_t> &source_indices,
    std::vector<std::uint32_t> &scratch,
    std::span<const std::uint32_t> original_ordinals = {})
{
    if (selected_lods.size() != sources.size()) return std::nullopt;
    for (std::size_t index = 0; index < sources.size(); ++index)
        if (sources[index].mesh >= RenderMesh::MonsterMelee &&
            sources[index].mesh <= RenderMesh::BossFinal &&
            selected_lods[index] >= kMonsterLodCount)
            return std::nullopt;

    MonsterLodInstanceOrder result;
    result.ranges = BuildRenderInstanceOrder(sources, foliage_density, source_indices, original_ordinals);
    for (std::size_t family = 0; family < kMonsterFamilyCount; ++family)
    {
        const auto [begin, count] = result.ranges[kInstanceMonsterBucketBegin + family];
        std::array<std::size_t, kMonsterLodCount> counts{};
        for (std::size_t index = begin; index < begin + count; ++index)
            ++counts[selected_lods[source_indices[index]]];
        std::array<std::size_t, kMonsterLodCount> cursors{};
        std::size_t next = begin;
        for (std::size_t lod = 0; lod < kMonsterLodCount; ++lod)
        {
            result.monster_lod_ranges[family * kMonsterLodCount + lod] = {next, counts[lod]};
            cursors[lod] = next - begin;
            next += counts[lod];
        }
        scratch.resize(count);
        for (std::size_t index = begin; index < begin + count; ++index)
        {
            const auto source_index = source_indices[index];
            scratch[cursors[selected_lods[source_index]]++] = source_index;
        }
        for (std::size_t index = 0; index < count; ++index)
            source_indices[begin + index] = scratch[index];
    }
    return result;
}
}
