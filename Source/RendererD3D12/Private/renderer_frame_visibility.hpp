#pragma once

#include "renderer_impl.hpp"

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

namespace hs
{
constexpr std::size_t kEnvironmentVisibilityBucketCount =
    kEnvironmentMaterialNames.size() * render_data::kEnvironmentGeometryLodCount;
template <std::unsigned_integral T>
[[nodiscard]] constexpr T EnvironmentBucketOrdinal(T bucket) noexcept
{
    return bucket / static_cast<T>(render_data::kEnvironmentGeometryLodCount);
}
template <std::unsigned_integral T>
[[nodiscard]] constexpr T EnvironmentBucketLod(T bucket) noexcept
{
    return bucket % static_cast<T>(render_data::kEnvironmentGeometryLodCount);
}
constexpr std::size_t kArcherVisibilityBucket = kEnvironmentVisibilityBucketCount;
constexpr std::size_t kMonsterVisibilityBucketBegin = kArcherVisibilityBucket + 1;

struct TranslucencyDraw
{
    std::size_t bucket, begin, count;
    bool immutable;
};

struct VisibilityRangeInputs
{
    std::span<const std::pair<std::size_t, std::size_t>> static_environment;
    std::span<const bool> cluster_active;
    std::span<const std::pair<std::size_t, std::size_t>> dynamic_environment;
    std::pair<std::size_t, std::size_t> archer{};
    std::uint32_t archer_index_count{};
    std::span<const std::pair<std::size_t, std::size_t>, 18> monster_buckets;
    std::span<const MonsterAsset, 6> monster_assets;
    std::span<const std::array<GeometryPageGpu, 2>, 6> monster_reduced_geometry;
    std::span<const GeometryMaterialDomains, kGpuVisibilityBucketCount> material_domains;
};

struct VisibilityRanges
{
    std::array<GpuStaticVisibilityRange, kGpuVisibilityBucketCount + 1> static_ranges{}, dynamic_ranges{};
    std::array<std::uint32_t, kGpuVisibilityBucketCount> static_output_begins{}, dynamic_output_begins{};
    std::size_t visible_ref_count{}, visible_ref_stride{}, visible_ref_capacity{};
    std::size_t dynamic_visible_ref_stride{}, dynamic_visible_ref_capacity{};
    std::array<TranslucencyDraw, kGpuVisibilityBucketCount * 2> translucency_storage{};
    std::size_t translucency_count{};
};

[[nodiscard]] Result BuildVisibilityRanges(const VisibilityRangeInputs &inputs, VisibilityRanges &ranges);

struct VisibilityPassInputs
{
    ResourceVersion dynamic_lod, static_lod, geometry_records, dynamic_instances, skin_bounds,
        static_instances, static_refs, previous_hzb, static_visible_refs, static_draw_args,
        dynamic_visible_refs, dynamic_draw_args, static_rejected_refs, static_rejected_args;
    bool static_lod_state{}, skinned_instances{}, static_instances_buffer{}, static_refs_buffer{};
};

struct VisibilityVersions
{
    ResourceVersion dynamic_lod{}, static_lod{}, geometry_records{};
    ResourceVersion static_visible_refs{}, static_draw_args{}, dynamic_visible_refs{}, dynamic_draw_args{};
    ResourceVersion static_rejected_refs{}, static_rejected_args{};
};

[[nodiscard]] VisibilityVersions DeclareVisibilityPass(PassBuilder &pass, const VisibilityPassInputs &inputs);

struct VisibilityRetestInputs
{
    ResourceVersion static_instances, static_refs, static_rejected_refs, static_rejected_args,
        geometry_records, current_hzb, static_retest_refs, static_retest_args;
    bool static_instances_buffer{}, static_refs_buffer{};
};

struct VisibilityRetestVersions
{
    ResourceVersion records, refs, args;
};

VisibilityRetestVersions DeclareVisibilityRetestPass(PassBuilder &pass, const VisibilityRetestInputs &inputs);

struct SurfaceVersionRefs
{
    ResourceVersion &visibility_ids, &visibility_face, &visibility_counts;
    ResourceVersion &base, &normal, &metadata, &material, &motion, &surface_history, &depth;
    std::span<ResourceVersion> sidecars;
};

void DeclareSurfacePlaneWrites(PassBuilder &pass, const SurfaceVersionRefs &surface, Access access,
    bool read_previous);
void DeclareGBufferTargetWrites(PassBuilder &pass, const SurfaceVersionRefs &surface, bool visibility, bool retest);
}
