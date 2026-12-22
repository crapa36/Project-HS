#include "renderer_frame_visibility.hpp"

#include <algorithm>
#include <limits>
#include <ranges>

namespace hs
{
Result BuildVisibilityRanges(const VisibilityRangeInputs &inputs, VisibilityRanges &ranges)
{
    std::size_t static_output_count{};
    for (std::size_t asset = 0; asset < inputs.static_environment.size(); asset += 3)
        for (std::size_t lod = 0; lod < 3; ++lod)
        {
            ranges.static_output_begins[asset + lod] = static_cast<std::uint32_t>(static_output_count);
            static_output_count += inputs.static_environment[asset].second;
        }
    for (auto &range : ranges.static_ranges)
        range.argument_stride = static_cast<std::uint32_t>(kGpuVisibilityBucketCount);
    for (std::size_t asset = 0; asset < inputs.static_environment.size(); ++asset)
    {
        const auto [begin, count] = inputs.static_environment[asset];
        ranges.static_ranges[asset] = {
            static_cast<std::uint32_t>(begin), static_cast<std::uint32_t>(count),
            0,
            static_cast<std::uint32_t>(kGpuVisibilityBucketCount)};
        if (inputs.cluster_active[EnvironmentBucketOrdinal(asset)]) ranges.static_ranges[asset].count = 0;
    }
    ranges.visible_ref_count = static_output_count;
    ranges.visible_ref_stride = std::max<std::size_t>(ranges.visible_ref_count, 1);
    if (ranges.visible_ref_stride > std::numeric_limits<std::uint32_t>::max() / kGpuVisibilityViewCount ||
        ranges.visible_ref_stride > std::numeric_limits<std::size_t>::max() /
            (kGpuVisibilityViewCount * sizeof(GpuStaticDrawRef)))
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "Static visibility output index overflow.");
    ranges.visible_ref_capacity = ranges.visible_ref_stride * kGpuVisibilityViewCount;
    for (auto &range : ranges.dynamic_ranges)
        range.argument_stride = static_cast<std::uint32_t>(kGpuVisibilityBucketCount);
    std::size_t dynamic_output_count = inputs.dynamic_environment.front().first;
    for (std::size_t asset = 0; asset < inputs.dynamic_environment.size(); ++asset)
    {
        const auto [begin, count] = inputs.dynamic_environment[asset];
        ranges.dynamic_ranges[asset] = {
            static_cast<std::uint32_t>(begin), static_cast<std::uint32_t>(count),
            0,
            static_cast<std::uint32_t>(kGpuVisibilityBucketCount)};
        ranges.dynamic_output_begins[asset] = static_cast<std::uint32_t>(dynamic_output_count);
        dynamic_output_count += count;
    }
    ranges.dynamic_visible_ref_stride = std::max<std::size_t>(dynamic_output_count, 1);
    if (ranges.dynamic_visible_ref_stride > std::numeric_limits<std::uint32_t>::max() / kGpuVisibilityViewCount ||
        ranges.dynamic_visible_ref_stride > std::numeric_limits<std::size_t>::max() /
            (kGpuVisibilityViewCount * sizeof(GpuStaticDrawRef)))
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "Dynamic visibility output index overflow.");
    ranges.dynamic_visible_ref_capacity = ranges.dynamic_visible_ref_stride * kGpuVisibilityViewCount;
    if (inputs.archer.second != 0)
    {
        ranges.dynamic_output_begins[kArcherVisibilityBucket] = static_cast<std::uint32_t>(inputs.archer.first);
        ranges.dynamic_ranges[kArcherVisibilityBucket] = {
            static_cast<std::uint32_t>(inputs.archer.first),
            static_cast<std::uint32_t>(inputs.archer.second),
            inputs.archer_index_count,
            static_cast<std::uint32_t>(kGpuVisibilityBucketCount)};
    }
    for (std::size_t asset = 0; asset < inputs.monster_buckets.size(); ++asset)
    {
        const auto [begin, count] = inputs.monster_buckets[asset];
        ranges.dynamic_output_begins[kMonsterVisibilityBucketBegin + asset] = static_cast<std::uint32_t>(begin);
        if (count == 0) continue;
        ranges.dynamic_ranges[kMonsterVisibilityBucketBegin + asset] = {
            static_cast<std::uint32_t>(begin), static_cast<std::uint32_t>(count),
            asset < 6 ? inputs.monster_assets[asset].index_count
                : inputs.monster_reduced_geometry[(asset - 6) / 2][(asset - 6) % 2].index_count,
            static_cast<std::uint32_t>(kGpuVisibilityBucketCount)};
    }
    for (const bool immutable : {false, true})
        for (std::size_t order = 0; order < kGpuVisibilityBucketCount; ++order)
        {
            const auto bucket = (order + kEnvironmentVisibilityBucketCount) % kGpuVisibilityBucketCount;
            if (!inputs.material_domains[bucket].translucent) continue;
            const auto &source = immutable ? ranges.static_ranges[bucket] : ranges.dynamic_ranges[bucket];
            if (source.count)
                ranges.translucency_storage[ranges.translucency_count++] =
                    {bucket, source.begin, source.count, immutable};
        }
    return Result::Success();
}

VisibilityGraphLayout::Outputs DeclareVisibilityPass(PassBuilder &pass, const VisibilityPassInputs &inputs)
{
    VisibilityGraphLayout::Outputs outputs;
    outputs.dynamic_lod = pass.ReadWrite(inputs.dynamic_lod, Access::UnorderedWrite);
    outputs.static_lod = inputs.static_lod_state
        ? pass.ReadWrite(inputs.static_lod, Access::UnorderedWrite) : inputs.static_lod;
    outputs.geometry_records = pass.ReadWrite(inputs.geometry_records, Access::UnorderedWrite);
    pass.Read(inputs.dynamic_instances, Access::ComputeRead);
    if (inputs.skinned_instances) pass.Read(inputs.skin_bounds, Access::ComputeRead);
    if (inputs.static_instances_buffer) pass.Read(inputs.static_instances, Access::ComputeRead);
    if (inputs.static_refs_buffer) pass.Read(inputs.static_refs, Access::ComputeRead);
    pass.Read(inputs.previous_hzb, Access::ComputeRead);
    outputs.static_visible_refs = pass.Write(inputs.static_visible_refs, Access::UnorderedWrite);
    outputs.static_draw_args = pass.Write(inputs.static_draw_args, Access::UnorderedWrite);
    outputs.dynamic_visible_refs = pass.Write(inputs.dynamic_visible_refs, Access::UnorderedWrite);
    outputs.dynamic_draw_args = pass.Write(inputs.dynamic_draw_args, Access::UnorderedWrite);
    outputs.static_rejected_refs = pass.Write(inputs.static_rejected_refs, Access::UnorderedWrite);
    outputs.static_rejected_args = pass.Write(inputs.static_rejected_args, Access::UnorderedWrite);
    return outputs;
}

VisibilityRetestVersions DeclareVisibilityRetestPass(PassBuilder &pass, const VisibilityRetestInputs &inputs)
{
    if (inputs.static_instances_buffer) pass.Read(inputs.static_instances, Access::ComputeRead);
    if (inputs.static_refs_buffer) pass.Read(inputs.static_refs, Access::ComputeRead);
    pass.Read(inputs.static_rejected_refs, Access::ComputeRead);
    pass.Read(inputs.static_rejected_args, Access::UnorderedRead);
    const auto records = pass.ReadWrite(inputs.geometry_records, Access::UnorderedWrite);
    pass.Read(inputs.current_hzb, Access::ComputeRead);
    const auto refs = pass.Write(inputs.static_retest_refs, Access::UnorderedWrite);
    const auto args = pass.Write(inputs.static_retest_args, Access::UnorderedWrite);
    return {records, refs, args};
}

void CaptureSurfaceVersions(const SurfaceVersionRefs &surface, SurfacePassGraphLayout &layout)
{
    layout.versions = {surface.visibility_ids, surface.visibility_face, surface.visibility_counts, surface.base,
        surface.normal, surface.metadata, surface.material, surface.motion, surface.surface_history, surface.depth};
    layout.sidecar_count = static_cast<std::uint32_t>(surface.sidecars.size());
    std::ranges::copy(surface.sidecars, layout.sidecars.begin());
}

bool RestoreSurfaceVersions(const SurfacePassGraphLayout &layout, const SurfaceVersionRefs &surface)
{
    if (layout.sidecar_count != surface.sidecars.size()) return false;
    surface.visibility_ids = layout.versions[0];
    surface.visibility_face = layout.versions[1];
    surface.visibility_counts = layout.versions[2];
    surface.base = layout.versions[3];
    surface.normal = layout.versions[4];
    surface.metadata = layout.versions[5];
    surface.material = layout.versions[6];
    surface.motion = layout.versions[7];
    surface.surface_history = layout.versions[8];
    surface.depth = layout.versions[9];
    std::ranges::copy_n(layout.sidecars.begin(), surface.sidecars.size(), surface.sidecars.begin());
    return true;
}

void DeclareSurfacePlaneWrites(PassBuilder &pass, const SurfaceVersionRefs &surface, Access access,
    bool read_previous)
{
    const auto write = [&](ResourceVersion &version) {
        version = read_previous ? pass.ReadWrite(version, access) : pass.Write(version, access);
    };
    for (auto *version : {&surface.base, &surface.normal, &surface.metadata, &surface.material, &surface.motion,
            &surface.surface_history})
        write(*version);
    for (auto &sidecar : surface.sidecars) write(sidecar);
}

void DeclareGBufferTargetWrites(PassBuilder &pass, const SurfaceVersionRefs &surface, bool visibility, bool retest)
{
    if (visibility)
    {
        surface.visibility_ids = pass.ReadWrite(surface.visibility_ids, Access::RenderTarget);
        surface.visibility_face = pass.ReadWrite(surface.visibility_face, Access::RenderTarget);
    }
    else
        DeclareSurfacePlaneWrites(pass, surface, Access::RenderTarget, retest);
    surface.depth = retest ? pass.ReadWrite(surface.depth, Access::DepthWrite)
        : pass.Write(surface.depth, Access::DepthWrite);
}
}
