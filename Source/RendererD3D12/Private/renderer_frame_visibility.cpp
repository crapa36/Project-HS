#include "renderer_frame_visibility.hpp"

#include "renderer_frame_draw.hpp"
#include "renderer_frame_stages.hpp"
#include "visibility_encoding.hpp"

#include <algorithm>
#include <limits>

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

VisibilityVersions DeclareVisibilityPass(PassBuilder &pass, const VisibilityPassInputs &inputs)
{
    VisibilityVersions outputs;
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

namespace
{
void RecordDepthPyramid(const FrameSetup &setup, const FrameDescriptors &descriptors, const FrameResources &resources,
    RenderPassContext &context, ID3D12Resource *closest_resource, ResourceHandle closest_handle)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto &view_bindings = descriptors.bindings;
    auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
    BindCompute(list, view_bindings);
    list->SetComputeRootUnorderedAccessView(
        3, owned_view.targets.hzb_history[resources.hzb_write_index].resource->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(
        4, closest_resource ? closest_resource->GetGPUVirtualAddress()
                            : owned_view.targets.hzb_history[resources.hzb_write_index].resource->GetGPUVirtualAddress());
    list->SetPipelineState(renderer.depth_pyramid_reduce_pipeline.Get());
    constexpr std::uint32_t kLevelsPerDispatch = 4u;
    for (std::uint32_t level = 0; level < owned_view.targets.hzb_layout.count; level += kLevelsPerDispatch)
    {
        const auto &destination = owned_view.targets.hzb_layout.levels[level];
        const std::array<UINT, 3> constants{
            level, std::min(kLevelsPerDispatch, owned_view.targets.hzb_layout.count - level),
            closest_resource ? 1u : 0u};
        list->SetComputeRoot32BitConstants(
            6, static_cast<UINT>(constants.size()), constants.data(), 0);
        list->Dispatch((destination.width + 7u) / 8u,
                                     (destination.height + 7u) / 8u, 1);
        if (closest_resource) context.UavBarriers({resources.current_hzb, closest_handle});
        else context.UavBarrier(resources.current_hzb);
    }
}
}

Result PrepareGeometryRecords(const FrameSetup &setup, FrameHistory &history, const FrameScene &scene,
    FrameGeometry &geometry)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto &view_input = setup.view_input;
    const auto frame_slot = setup.frame_slot;
    const bool use_visibility = setup.use_visibility;
    auto &prepared_scene = renderer.prepared_scene_package;
    const auto &instance_ranges = prepared_scene.order->ranges;
    auto &static_draws = *scene.static_draws;
    auto &bucket_pages = geometry.pages;
    history.instances = !history.motion_reset && !view_input.camera_cut &&
        owned_view.previous_instances &&
        owned_view.previous_instances->device == renderer.device.Get() &&
        owned_view.previous_instances->scene.resource
            ? owned_view.previous_instances : nullptr;
    geometry.retest_ranges = geometry.visibility.static_ranges;
    std::array<ID3D12PipelineState *, kGpuVisibilityBucketCount> bucket_pipelines{};
    std::array<std::uint32_t, kGpuVisibilityBucketCount> bucket_mesh_ids{};
    const auto prepare_geometry_range = [&](GpuStaticVisibilityRange &range,
            const GeometryPageGpu &page, ID3D12PipelineState *pipeline,
            std::size_t stride, std::uint32_t output_begin, std::uint32_t mesh_id,
            std::span<std::uint32_t> passes, std::uint32_t ref_source,
            bool static_instances = false, bool source_absent = false,
            std::uint32_t material_binding_set = 0) -> Result {
        if (source_absent)
        {
            range.flags = kVisibilityEmptySource | (static_instances ? kVisibilityStaticSource : 0u);
            return Result::Success();
        }
        range.index_count = page.index_count;
        range.meshlet_count = page.meshlet_count;
        const bool mesh_eligible = renderer.GeometryUsesMesh(pipeline, page, range.count);
        range.flags = mesh_eligible ? kVisibilityMeshEligible : 0u;
        for (std::uint32_t view = 0; view < passes.size(); ++view)
        {
            if (auto result = renderer.AddGeometryDrawRecord(frame_slot, page,
                    static_cast<std::uint32_t>(view * stride + output_begin), range.count,
                    render_data::kGeometryGpuSceneRefs | (mesh_eligible ? render_data::kGeometryMeshEligible : 0u) |
                        (static_instances ? render_data::kGeometryStaticInstances : 0u),
                    view, mesh_id, passes[view], material_binding_set); !result)
                return result;
            frame.geometry_draw_records_cpu[passes[view] >> 2].reserved1 = ref_source;
        }
        range.draw_record_base = passes[0] >> 2;
        return Result::Success();
    };
    for (std::size_t bucket = 0; bucket < kGpuVisibilityBucketCount; ++bucket)
    {
        const auto monster_bucket = bucket - kMonsterVisibilityBucketBegin;
        const auto page_slot = bucket < kEnvironmentVisibilityBucketCount ? static_cast<std::uint32_t>(bucket)
            : bucket == kArcherVisibilityBucket ? kArcherGeometryPage
            : monster_bucket < 6 ? kMonsterGeometryPage + static_cast<std::uint32_t>(monster_bucket)
            : kMonsterReducedGeometryPage + static_cast<std::uint32_t>(monster_bucket - 6);
        const bool selected_monster_lod = bucket >= kMonsterVisibilityBucketBegin + 6 &&
            geometry.visibility.dynamic_ranges[bucket].count != 0;
        const auto *page = selected_monster_lod ? renderer.FindGeometryPage(page_slot)
                                                : renderer.FindGeometryPageOrFallback(page_slot);
        if (!page)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12", selected_monster_lod
                ? "Selected monster LOD has no resident page." : "Geometry bucket has no resident page or terminal fallback.");
        bucket_pages[bucket] = page;
        auto *pipeline = bucket < kEnvironmentVisibilityBucketCount ? EnvironmentPipeline(setup, bucket, false)
            : (use_visibility ? renderer.hero_visibility_pipeline.Get() : renderer.hero_scene_pipeline.Get());
        if (owned_view.translucency.AllocatedBytes() != 0 &&
            renderer.geometry_material_domains[bucket].translucent)
            pipeline = nullptr;
        const auto mesh_id = bucket < kEnvironmentVisibilityBucketCount
            ? static_cast<std::uint32_t>(render_data::EnvironmentMeshForOrdinal(static_cast<std::uint32_t>(EnvironmentBucketOrdinal(bucket))))
            : bucket == kArcherVisibilityBucket ? static_cast<std::uint32_t>(RenderMesh::Archer)
            : static_cast<std::uint32_t>(RenderMesh::MonsterMelee) +
                  static_cast<std::uint32_t>(monster_bucket < 6 ? monster_bucket : (monster_bucket - 6) / 2);
        bucket_pipelines[bucket] = pipeline;
        bucket_mesh_ids[bucket] = mesh_id;
        const bool static_source_absent = bucket >= kEnvironmentVisibilityBucketCount ||
            static_draws.ranges[bucket].second == 0;
        if (auto result = prepare_geometry_range(geometry.visibility.static_ranges[bucket], *page,
                pipeline, geometry.visibility.visible_ref_stride, geometry.visibility.static_output_begins[bucket], mesh_id,
                geometry.static_passes[bucket], 1u, true, static_source_absent,
                renderer.geometry_material_domains[bucket].binding_set); !result)
            return result;
        geometry.retest_ranges[bucket].begin = geometry.visibility.static_output_begins[bucket];
        if (auto result = prepare_geometry_range(geometry.retest_ranges[bucket], *page,
                pipeline, 0, geometry.visibility.static_output_begins[bucket], mesh_id,
                std::span{&geometry.retest_passes[bucket], 1}, 3u, true, static_source_absent,
                renderer.geometry_material_domains[bucket].binding_set); !result)
            return result;
    }
    geometry.terrain_material =
        (renderer.material_parameter_bases[kTerrainMaterialOrdinal] << 1) | 1u;
    geometry.terrain_pipeline = use_visibility
        ? renderer.environment_material_visibility_pipelines[kTerrainMaterialOrdinal].Get()
        : renderer.environment_material_scene_pipelines[kTerrainMaterialOrdinal].Get();
    const auto prepare_builtin = [&](std::size_t begin, std::size_t count,
            bool static_instances, bool terrain, const GeometryPageGpu &page,
            std::span<std::uint32_t, 4> passes) -> Result {
        if (count == 0) return Result::Success();
        for (std::uint32_t view = 0; view < passes.size(); ++view)
        {
            auto *pipeline = view == 0
                ? (terrain ? geometry.terrain_pipeline
                    : (use_visibility ? renderer.visibility_pipeline.Get() : renderer.scene_pipeline.Get()))
                : renderer.shadow_pipeline.Get();
            const auto flags = render_data::kGeometryGpuSceneRefs | render_data::kGeometryBuiltin |
                (static_instances ? render_data::kGeometryStaticInstances : 0u) |
                (renderer.GeometryUsesMesh(pipeline, page,
                    static_cast<std::uint32_t>(count)) ? render_data::kGeometryMeshEligible : 0u);
            if (auto result = renderer.AddGeometryDrawRecord(frame_slot,
                    page, static_cast<std::uint32_t>(begin),
                    static_cast<std::uint32_t>(count), flags, view,
                    terrain ? static_cast<std::uint32_t>(RenderMesh::Ground) : 0u,
                    passes[view]); !result) return result;
            frame.geometry_draw_records_cpu[passes[view] >> 2].reserved1 =
                static_instances ? 4u : 5u;
        }
        return Result::Success();
    };
    if (auto result = prepare_builtin(static_draws.ground_range.first, static_draws.ground_range.second,
            true, true, renderer.procedural_geometry, geometry.ground_passes); !result) return result;
    for (std::size_t bucket = 0; bucket < kGpuVisibilityBucketCount; ++bucket)
        if (auto result = prepare_geometry_range(geometry.visibility.dynamic_ranges[bucket], *bucket_pages[bucket],
                bucket_pipelines[bucket], geometry.visibility.dynamic_visible_ref_stride, geometry.visibility.dynamic_output_begins[bucket],
                bucket_mesh_ids[bucket], geometry.dynamic_passes[bucket], 2u, false,
                geometry.visibility.dynamic_ranges[bucket].count == 0,
                renderer.geometry_material_domains[bucket].binding_set); !result)
            return result;
    for (std::size_t family = 0; family < kEnvironmentMaterialNames.size(); ++family)
    {
        std::uint32_t epoch = 2166136261u;
        const auto hash = [&](std::uint32_t value) { epoch = (epoch ^ value) * 16777619u; };
        hash(static_cast<std::uint32_t>(family));
        for (std::size_t lod = 0; lod < 3; ++lod)
        {
            const auto &page = *bucket_pages[family * 3 + lod];
            hash(page.page_slot);
            hash(page.generation);
        }
        for (std::size_t lod = 0; lod < 3; ++lod)
        {
            const auto bucket = family * 3 + lod;
            geometry.visibility.static_ranges[bucket].flags |= kVisibilityLodFamily;
            geometry.visibility.dynamic_ranges[bucket].flags |= kVisibilityLodFamily;
            geometry.visibility.static_ranges[bucket].reserved = epoch;
            geometry.visibility.dynamic_ranges[bucket].reserved = epoch;
        }
    }
    if (scene.projectile_range.second != 0)
        if (auto result = renderer.AddGeometryDrawRecord(frame_slot,
                renderer.gel_projectile_geometry, static_cast<std::uint32_t>(scene.projectile_range.first),
                static_cast<std::uint32_t>(scene.projectile_range.second), render_data::kGeometryGpuSceneRefs |
                    (renderer.GeometryUsesMesh(renderer.slime_pipeline.Get(), renderer.gel_projectile_geometry,
                        static_cast<std::uint32_t>(scene.projectile_range.second)) ? render_data::kGeometryMeshEligible : 0u),
                0, static_cast<std::uint32_t>(RenderMesh::EnemyProjectile), geometry.projectile_pass); !result)
            return result;
    const auto [dynamic_terrain_first, dynamic_terrain_count] = instance_ranges[kInstanceTerrainBucket];
    if (auto result = prepare_builtin(dynamic_terrain_first, dynamic_terrain_count,
            false, true, renderer.procedural_geometry, geometry.dynamic_terrain_passes); !result) return result;
    const auto [procedural_first, procedural_count] = instance_ranges[kInstanceOtherBucket];
    if (auto result = prepare_builtin(procedural_first, procedural_count,
            false, false, renderer.procedural_geometry, geometry.procedural_passes); !result) return result;
    for (std::size_t shape = 0; shape < kItemShapeCount; ++shape)
    {
        const auto [begin, count] = instance_ranges[kInstanceItemBucketBegin + shape];
        if (auto result = prepare_builtin(begin, count, false, false, renderer.item_geometry[shape],
                geometry.item_passes[shape]); !result) return result;
    }
    return Result::Success();
}

Result PrepareVisibilityRaster(const FrameSetup &setup, FrameScene &scene, const FrameGeometry &geometry)
{
    auto &renderer = setup.renderer;
    auto &frame = setup.frame;
    auto &visibility_frame = setup.visibility_frame;
    const auto frame_slot = setup.frame_slot;
    auto &static_draws = *scene.static_draws;
    visibility_frame.Clear();
    std::uint32_t raster_cursor = 1;
    const auto add_raster_range = [&](std::uint32_t packed, std::uint32_t material) -> Result {
        if (packed == 0) return Result::Success();
        auto &record = frame.geometry_draw_records_cpu[packed >> 2];
        if (record.instance_count == 0) return Result::Success();
        if (record.instance_count >= UINT32_MAX - raster_cursor)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                                   "Visibility raster record ID capacity exceeded.");
        record.reserved2 = raster_cursor;
        visibility_frame.ranges_cpu.push_back({packed >> 2, raster_cursor,
            record.instance_count, material});
        raster_cursor += record.instance_count;
        return Result::Success();
    };
    for (std::size_t bucket = 0; bucket < kGpuVisibilityBucketCount; ++bucket)
    {
        std::uint32_t material = kDefaultSceneDrawMaterial | 1u;
        if (bucket < kEnvironmentVisibilityBucketCount)
        {
            material = (renderer.material_parameter_bases[render_data::EnvironmentGeometryMaterialOrdinal(static_cast<std::uint32_t>(EnvironmentBucketOrdinal(bucket)))] << 1) | 1u;
        }
        for (const auto packed : {geometry.static_passes[bucket][0],
                geometry.dynamic_passes[bucket][0], geometry.retest_passes[bucket]})
            if (auto result = add_raster_range(packed, material); !result) return result;
    }
    for (const auto packed : {geometry.ground_passes[0], geometry.dynamic_terrain_passes[0]})
        if (auto result = add_raster_range(packed, geometry.terrain_material); !result) return result;
    if (auto result = add_raster_range(geometry.procedural_passes[0],
            kDefaultSceneDrawMaterial | 1u); !result) return result;
    for (const auto &passes : geometry.item_passes)
        if (auto result = add_raster_range(passes[0], kDefaultSceneDrawMaterial | 1u); !result) return result;
    for (std::size_t ordinal = 0; ordinal < scene.cluster_inputs.size(); ++ordinal)
    {
        if (!scene.cluster_active[ordinal] || !static_draws.candidates[ordinal] || static_draws.candidates[ordinal]->empty()) continue;
        const auto count = std::max<std::uint64_t>(
            static_cast<std::uint64_t>(static_draws.candidates[ordinal]->size()) *
                renderer.cluster_runtime->catalogs[ordinal].worst_cut_records,
            renderer.cluster_runtime->frames[frame_slot].cuts[ordinal].required_capacity);
        if (count > UINT32_MAX - raster_cursor)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12", "Cluster raster record capacity overflows.");
        scene.cluster_inputs[ordinal].constants.raster_record_base = raster_cursor;
        raster_cursor += static_cast<std::uint32_t>(count);
    }
    if (auto *hlod_view = renderer.ActiveHlodView(); hlod_view && hlod_view->frames[frame_slot].enabled)
        for (const auto &binding : hlod_view->frames[frame_slot].bindings)
            if ((binding.flags & kHlodProxyResident) != 0u)
                if (auto result = add_raster_range(binding.geometry_record_id << 2u,
                    hlod_view->frames[frame_slot].buckets[binding.bucket_index].material_word); !result) return result;
    visibility_frame.raster_capacity = raster_cursor;
    visibility_frame.range_capacity = std::max<std::uint32_t>(1,
        static_cast<std::uint32_t>(visibility_frame.ranges_cpu.size()));
    if (auto result = EnsureVisibilityBuffers(renderer.device.Get(), renderer.allocator,
            visibility_frame); !result) return result;
    return Result::Success();
}

Result PrepareFrameUpload(const FrameSetup &setup, const FrameScene &scene, FrameGeometry &geometry,
    FrameUploadLayout &frame_upload)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto &vfx = setup.input.vfx;
    auto &prepared_scene = renderer.prepared_scene_package;
    const auto &render_instances = prepared_scene.ordered_instances;
    if (auto planned = PlanFrameUpload({
            .instance_count = render_instances.size(),
            .entity_surface_bytes = prepared_scene.entity_surfaces.Bytes().size(),
            .emitters = vfx.emitters,
            .archer_instance_count = scene.archer_range.second,
            .archer_bone_count = renderer.archer_bone_count,
            .dynamic_slot_count = renderer.dynamic_scene_slots.SlotCount()},
            frame_upload); !planned)
        return planned;
    if (frame_upload.required_upload_size > frame.upload_size)
    {
        std::size_t new_size = frame.upload_size;
        while (new_size < frame_upload.required_upload_size) new_size *= 2;
        frame.upload.resource->Unmap(0, nullptr);
        frame.mapped = nullptr;
        frame.upload.Reset();
        D3D12MA::ALLOCATION_DESC upload_allocation{};
        upload_allocation.HeapType = D3D12_HEAP_TYPE_UPLOAD;
        if (auto result = renderer.CreateAllocation(
                frame.upload, upload_allocation, BufferDescription(new_size),
                D3D12_RESOURCE_STATE_GENERIC_READ);
            !result)
        {
            return result;
        }
        D3D12_RANGE no_read{};
        const auto mapped = frame.upload.resource->Map(
            0, &no_read, reinterpret_cast<void **>(&frame.mapped));
        if (FAILED(mapped)) return HResultFailure("Map grown frame upload", mapped);
        frame.upload_size = new_size;
    }
    const GpuStaticVisibilityRange hzb_metadata{
        owned_view.targets.hzb_layout.levels[0].width, owned_view.targets.hzb_layout.levels[0].height,
        owned_view.targets.hzb_layout.count,
        owned_view.targets.hzb_layout.elements <= UINT32_MAX
            ? static_cast<std::uint32_t>(owned_view.targets.hzb_layout.elements) : 0u};
    geometry.visibility.static_ranges.back() = hzb_metadata;
    geometry.visibility.dynamic_ranges.back() = hzb_metadata;
    geometry.retest_ranges.back() = hzb_metadata;
    std::memcpy(frame.mapped + frame_upload.visibility_range_offset, geometry.visibility.static_ranges.data(),
                sizeof(geometry.visibility.static_ranges));
    std::memcpy(frame.mapped + frame_upload.dynamic_visibility_range_offset,
                geometry.visibility.dynamic_ranges.data(),
                sizeof(geometry.visibility.dynamic_ranges));
    std::memcpy(frame.mapped + frame_upload.retest_visibility_range_offset,
                geometry.retest_ranges.data(), sizeof(geometry.retest_ranges));
#if defined(HS_DEVELOPMENT_TOOLS)
    frame.visibility_range_offset = frame_upload.visibility_range_offset;
#endif
    return Result::Success();
}

Result EnsureVisibilityArguments(const FrameSetup &setup, FrameGeometry &geometry)
{
    auto &renderer = setup.renderer;
    auto &frame = setup.frame;
    D3D12MA::ALLOCATION_DESC visibility_allocation{};
    visibility_allocation.HeapType = D3D12_HEAP_TYPE_DEFAULT;
    if (!frame.static_visible_refs.resource ||
        frame.static_visible_capacity < geometry.visibility.visible_ref_capacity)
    {
        frame.static_visible_refs.Reset();
        frame.static_visible_capacity = geometry.visibility.visible_ref_capacity;
        if (auto created = renderer.CreateAllocation(
                frame.static_visible_refs, visibility_allocation,
                BufferDescription(frame.static_visible_capacity * sizeof(GpuStaticDrawRef),
                                  D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS); !created)
            return created;
    }
    constexpr auto visibility_argument_bytes = kGpuVisibilityBucketCount *
        kGpuVisibilityViewCount * kGeometryArgumentStride;
    if (!frame.static_draw_args.resource || ResourceWidth(frame.static_draw_args) < visibility_argument_bytes)
    {
        frame.static_draw_args.Reset();
        if (auto created = renderer.CreateAllocation(
                frame.static_draw_args, visibility_allocation,
                BufferDescription(visibility_argument_bytes,
                                  D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS); !created)
            return created;
    }
    if (!frame.dynamic_visible_refs.resource ||
        frame.dynamic_visible_capacity < geometry.visibility.dynamic_visible_ref_capacity)
    {
        frame.dynamic_visible_refs.Reset();
        constexpr auto refs_per_allocation = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT / sizeof(GpuStaticDrawRef);
        frame.dynamic_visible_capacity = std::min<std::size_t>(UINT32_MAX,
            (geometry.visibility.dynamic_visible_ref_capacity + refs_per_allocation - 1) / refs_per_allocation * refs_per_allocation);
        if (auto created = renderer.CreateAllocation(
                frame.dynamic_visible_refs, visibility_allocation,
                BufferDescription(
                    frame.dynamic_visible_capacity * sizeof(GpuStaticDrawRef),
                    D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            !created)
            return created;
    }
    if (!frame.dynamic_draw_args.resource || ResourceWidth(frame.dynamic_draw_args) < visibility_argument_bytes)
    {
        frame.dynamic_draw_args.Reset();
        if (auto created = renderer.CreateAllocation(
                frame.dynamic_draw_args, visibility_allocation,
                BufferDescription(visibility_argument_bytes,
                                  D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            !created)
            return created;
    }
    const auto retest_ref_capacity = std::max<std::size_t>(geometry.visibility.visible_ref_count, 1);
    const auto ensure_visibility_refs =
        [&](AllocationResource &resource, std::size_t &capacity) -> Result {
            if (resource.resource && capacity >= retest_ref_capacity)
                return Result::Success();
            resource.Reset();
            capacity = retest_ref_capacity;
            return renderer.CreateAllocation(
                resource, visibility_allocation,
                BufferDescription(capacity * sizeof(GpuStaticDrawRef),
                                  D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        };
    if (auto created = ensure_visibility_refs(
            frame.static_rejected_refs, frame.static_rejected_capacity);
        !created)
        return created;
    if (auto created = ensure_visibility_refs(
            frame.static_retest_refs, frame.static_retest_capacity);
        !created)
        return created;
    constexpr auto retest_argument_bytes =
        kGpuVisibilityBucketCount * kGeometryArgumentStride;
    const auto ensure_visibility_args = [&](AllocationResource &resource) -> Result {
        if (resource.resource && ResourceWidth(resource) >= retest_argument_bytes)
            return Result::Success();
        resource.Reset();
        return renderer.CreateAllocation(
            resource, visibility_allocation,
            BufferDescription(retest_argument_bytes,
                              D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    };
    if (auto created = ensure_visibility_args(frame.static_rejected_args); !created)
        return created;
    if (auto created = ensure_visibility_args(frame.static_retest_args); !created)
        return created;
    const auto chunk_groups = [](const auto &ranges) {
        std::uint32_t groups = 1;
        for (std::size_t bucket = 0; bucket < kGpuVisibilityBucketCount; ++bucket)
            groups = std::max(groups, (ranges[bucket].count + HS_VISIBILITY_GROUP_SIZE - 1u) / HS_VISIBILITY_GROUP_SIZE);
        return groups;
    };
    geometry.static_chunk_groups = chunk_groups(geometry.visibility.static_ranges);
    geometry.dynamic_chunk_groups = chunk_groups(geometry.visibility.dynamic_ranges);
    const auto chunk_count_bytes = std::size_t{32} * kGpuVisibilityBucketCount *
        kGpuVisibilityViewCount * std::max(geometry.static_chunk_groups, geometry.dynamic_chunk_groups);
    if (!frame.static_visibility_chunks.resource ||
        ResourceWidth(frame.static_visibility_chunks) < chunk_count_bytes)
    {
        frame.static_visibility_chunks.Reset();
        if (auto created = renderer.CreateAllocation(
                frame.static_visibility_chunks, visibility_allocation,
                BufferDescription(chunk_count_bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            !created)
            return created;
    }
    return Result::Success();
}

Result AddVisibilityPasses(const FrameSetup &setup, const FrameScene &scene, const FrameInstances &instances,
    FrameGeometry &geometry, const FrameUploadLayout &frame_upload, const StreamingDemandViews &demand_views,
    const FrameDescriptors &descriptors, FrameResources &resources, FrameVersions &versions)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto frame_slot = setup.frame_slot;
    const bool use_visibility = setup.use_visibility;
    const auto &static_scene = scene.static_scene;
    const auto &view_bindings = descriptors.bindings;
    auto &dynamic_lod_state = owned_view.dynamic_lod_states;
    auto *static_lod_state = resources.static_lod_state;
    const auto &grass_contact = instances.grass_contact;
    auto &hlod_graph = geometry.hlod_graph;
    auto &cluster_graph = geometry.cluster_graph;
    if (auto prepared = renderer.AddHlodFramePasses(frame_slot,
        demand_views.ActiveMask(), versions.geometry_records,
        versions.static_instances, versions.static_refs, hlod_graph, geometry.hlod_record); !prepared) return prepared;
    auto visibility_pass = renderer.graph.AddPass(3,
        kRenderPassNames[3], QueueHint::Direct);
    renderer.ReadHlodFrame(visibility_pass, hlod_graph, false);
    const auto visibility_outputs = DeclareVisibilityPass(visibility_pass, {
        .dynamic_lod = versions.dynamic_lod, .static_lod = versions.static_lod,
        .geometry_records = versions.geometry_records, .dynamic_instances = versions.dynamic_instances,
        .skin_bounds = versions.skin_bounds, .static_instances = versions.static_instances,
        .static_refs = versions.static_refs, .previous_hzb = versions.previous_hzb,
        .static_visible_refs = versions.static_visible_refs, .static_draw_args = versions.static_draw_args,
        .dynamic_visible_refs = versions.dynamic_visible_refs, .dynamic_draw_args = versions.dynamic_draw_args,
        .static_rejected_refs = versions.static_rejected_refs, .static_rejected_args = versions.static_rejected_args,
        .static_lod_state = static_lod_state != nullptr, .skinned_instances = instances.skinned,
        .static_instances_buffer = static_cast<bool>(resources.static_instances),
        .static_refs_buffer = static_cast<bool>(resources.static_refs)});
    versions.dynamic_lod = visibility_outputs.dynamic_lod;
    versions.static_lod = visibility_outputs.static_lod;
    versions.geometry_records = visibility_outputs.geometry_records;
    versions.static_visible_refs = visibility_outputs.static_visible_refs;
    versions.static_draw_args = visibility_outputs.static_draw_args;
    versions.dynamic_visible_refs = visibility_outputs.dynamic_visible_refs;
    versions.dynamic_draw_args = visibility_outputs.dynamic_draw_args;
    versions.static_rejected_refs = visibility_outputs.static_rejected_refs;
    versions.static_rejected_args = visibility_outputs.static_rejected_args;
    visibility_pass.SetExecute([&renderer, &owned_view, &frame, &static_scene, &view_bindings, &dynamic_lod_state, static_lod_state, &grass_contact, &instances, &geometry, &frame_upload, &demand_views, &descriptors](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindCompute(list, view_bindings);
        list->SetComputeRootUnorderedAccessView(22,
            (static_lod_state ? static_lod_state->states : dynamic_lod_state.states).resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(21, frame.geometry_draw_records.resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(23, frame.static_visibility_chunks.resource->GetGPUVirtualAddress());
        const std::array<UINT, 3> visibility_constants{
            static_cast<UINT>(geometry.visibility.visible_ref_stride),
            std::bit_cast<UINT>(EncodeGrassDeformationRadius(
                grass_contact.visibility_radius, owned_view.hzb_history_valid
                    ? OcclusionMode::Enabled : OcclusionMode::Disabled)),
            geometry.static_chunk_groups};
        list->SetComputeRoot32BitConstants(
            6, static_cast<UINT>(visibility_constants.size()), visibility_constants.data(), 0);
        list->SetComputeRootShaderResourceView(
            16, descriptors.upload_address + frame_upload.visibility_range_offset);
        list->SetComputeRootShaderResourceView(
            17, owned_view.targets.hzb_history[owned_view.hzb_read_index].resource->GetGPUVirtualAddress());
        list->SetComputeRootShaderResourceView(
            18, instances.skinned
                    ? frame.skin_cache_bounds.resource->GetGPUVirtualAddress()
                    : descriptors.upload_address);
        list->SetComputeRootShaderResourceView(
            12, static_scene && renderer.static_gpu_scene
                ? renderer.static_gpu_scene->instances.resource->GetGPUVirtualAddress()
                : instances.scene_address);
        list->SetComputeRootShaderResourceView(
            14, descriptors.static_ref_resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            3, frame.static_visible_refs.resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            4, frame.static_draw_args.resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            7, frame.static_rejected_refs.resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            8, frame.static_rejected_args.resource->GetGPUVirtualAddress());
        D3D12_RESOURCE_BARRIER chunk_barrier{};
        chunk_barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        const auto cull = [&](UINT chunks) {
            list->SetPipelineState(renderer.static_visibility_pipeline.Get());
            list->Dispatch(kGpuVisibilityBucketCount, chunks, demand_views.count);
            list->ResourceBarrier(1, &chunk_barrier);
            list->SetPipelineState(renderer.static_visibility_write_pipeline.Get());
            list->Dispatch(kGpuVisibilityBucketCount, chunks, demand_views.count);
        };
        cull(geometry.static_chunk_groups);
        {
            list->ResourceBarrier(1, &chunk_barrier);
            list->SetComputeRootUnorderedAccessView(22, dynamic_lod_state.states.resource->GetGPUVirtualAddress());
            const std::array<UINT, 3> dynamic_constants{
                static_cast<UINT>(geometry.visibility.dynamic_visible_ref_stride),
                std::bit_cast<UINT>(EncodeGrassDeformationRadius(
                    grass_contact.visibility_radius, OcclusionMode::Disabled)),
                geometry.dynamic_chunk_groups};
            list->SetComputeRoot32BitConstants(
                6, static_cast<UINT>(dynamic_constants.size()),
                dynamic_constants.data(), 0);
            list->SetComputeRootShaderResourceView(
                16, descriptors.upload_address +
                        frame_upload.dynamic_visibility_range_offset);
            list->SetComputeRootShaderResourceView(
                12, instances.scene_address);
            list->SetComputeRootShaderResourceView(
                14, descriptors.upload_address +
                        frame_upload.dynamic_ref_data_offset);
            list->SetComputeRootUnorderedAccessView(
                3, frame.dynamic_visible_refs.resource->GetGPUVirtualAddress());
            list->SetComputeRootUnorderedAccessView(
                4, frame.dynamic_draw_args.resource->GetGPUVirtualAddress());
            cull(geometry.dynamic_chunk_groups);
        }
    });

    if (auto prepared = renderer.AddClusterFramePasses(frame_slot, versions.geometry_records,
            use_visibility ? &versions.raster_records : nullptr, versions.static_instances, cluster_graph,
            geometry.cluster_record); !prepared)
        return prepared;
    if (auto prepared = renderer.AddClusterOcclusionPass(owned_view, frame_slot, cluster_graph,
            versions.previous_hzb, false); !prepared) return prepared;
    return Result::Success();
}

Result AddVisibilityClearPasses(const FrameSetup &setup, const FrameDescriptors &descriptors,
    FrameVersions &versions)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto &view_bindings = descriptors.bindings;
    const auto surface_versions = versions.Surface(renderer.material_sidecar_layout.plane_count);
    // D3D12 render-target allocations must be initialized by an API discard,
    // clear or copy before shader writes. Keep this Direct operation in the
    // graph so Compute clear waits for initialization after create/resize.
    if (!owned_view.visibility_targets_initialized)
    {
        auto initialize = renderer.graph.AddPass(31, "VisibilityDiscard",
            QueueHint::Direct);
        versions.visibility_ids = initialize.Write(versions.visibility_ids, Access::RenderTarget);
        versions.visibility_face = initialize.Write(versions.visibility_face, Access::RenderTarget);
        DeclareSurfacePlaneWrites(initialize, surface_versions, Access::RenderTarget, false);
        initialize.SetExecute([&renderer, &owned_view](RenderPassContext &context) {
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            for (auto *resource : {owned_view.targets.visibility_ids.resource.Get(),
                    owned_view.targets.visibility_front_face.resource.Get(), owned_view.targets.gbuffer_base.resource.Get(),
                    owned_view.targets.gbuffer_normal.resource.Get(), owned_view.targets.gbuffer_metadata.resource.Get(),
                    owned_view.targets.gbuffer_material.resource.Get(), owned_view.targets.gbuffer_motion.resource.Get(),
                    owned_view.targets.gbuffer_surface_history.resource.Get()})
                list->DiscardResource(resource, nullptr);
            for (std::uint32_t plane = 0; plane < renderer.material_sidecar_layout.plane_count; ++plane)
                list->DiscardResource(owned_view.targets.material_sidecars[plane].resource.Get(), nullptr);
        });
    }
    auto clear = renderer.graph.AddPass(25, "VisibilityClear",
        QueueHint::Direct);
    versions.visibility_ids = clear.Write(versions.visibility_ids, Access::UnorderedWrite);
    versions.visibility_face = clear.Write(versions.visibility_face, Access::UnorderedWrite);
    versions.visibility_counts = clear.Write(versions.visibility_counts, Access::UnorderedWrite);
    clear.SetExecute([&renderer, &owned_view, &view_bindings](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindCompute(list, view_bindings);
        list->SetPipelineState(renderer.visibility_clear_pipeline.Get());
        list->Dispatch((owned_view.render_width + 7) / 8, (owned_view.render_height + 7) / 8, 1);
    });
    return Result::Success();
}

Result AddGBufferPasses(const FrameSetup &setup, FrameTimings &timings, const FrameHistory &history,
    const FrameScene &scene, const FrameInstances &instances, FrameGeometry &geometry,
    const FrameUploadLayout &frame_upload, FrameDescriptors &descriptors, FrameResources &resources,
    FrameVersions &versions)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto frame_slot = setup.frame_slot;
    const bool use_visibility = setup.use_visibility;
    const auto &static_scene = scene.static_scene;
    auto &static_draws = *scene.static_draws;
    const auto &view_bindings = descriptors.bindings;
    const auto &view_heaps = descriptors.heaps;
    auto &dynamic_lod_state = owned_view.dynamic_lod_states;
    auto *static_lod_state = resources.static_lod_state;
    const auto surface_versions = versions.Surface(renderer.material_sidecar_layout.plane_count);
    const SceneDraw scene_draw{setup, scene, instances, geometry, frame_upload, descriptors};
    const auto &grass_contact = instances.grass_contact;
    auto &bucket_pages = geometry.pages;
    auto &hlod_graph = geometry.hlod_graph;
    auto &cluster_graph = geometry.cluster_graph;
    auto gbuffer_pass = renderer.graph.AddPass(4, kRenderPassNames[4],
        QueueHint::Direct);
    DeclareMaterialSampling(gbuffer_pass, resources.material_sampling,
        use_visibility ? scene.masked_materials : scene.authored_materials,
        use_visibility ? MaterialSampling::Opacity : MaterialSampling::Surface);
    renderer.ReadClusterFrame(gbuffer_pass, cluster_graph, true);
    renderer.ReadHlodFrame(gbuffer_pass, hlod_graph, true);
    gbuffer_pass.Read(versions.geometry_records, Access::ShaderRead);
    gbuffer_pass.Read(versions.material_parameters, Access::ShaderRead);
    gbuffer_pass.Read(versions.mesh_material_bindings, Access::ShaderRead);
    DeclareGeometryPageReads(gbuffer_pass, resources.geometry_pages);
    gbuffer_pass.Read(versions.dynamic_instances, Access::ShaderRead);
    if (!use_visibility && instances.separate_previous_scene)
        gbuffer_pass.Read(versions.previous_instances, Access::VertexShaderRead);
    if (instances.skinned)
        gbuffer_pass.Read(versions.skin_cache, Access::ShaderRead);
    gbuffer_pass.Read(versions.contact_map, Access::ShaderRead);
    if (!use_visibility && instances.skinned && history.skin_valid)
        gbuffer_pass.Read(versions.previous_skin_cache, Access::ShaderRead);
    if (resources.static_instances) gbuffer_pass.Read(versions.static_instances, Access::ShaderRead);
    if (resources.static_refs) gbuffer_pass.Read(versions.static_refs, Access::ShaderRead);
    gbuffer_pass.Read(versions.static_visible_refs, Access::ShaderRead);
    gbuffer_pass.Read(versions.static_draw_args, Access::IndirectArgs);
    gbuffer_pass.Read(versions.dynamic_visible_refs, Access::ShaderRead);
    gbuffer_pass.Read(versions.dynamic_draw_args, Access::IndirectArgs);
    DeclareGBufferTargetWrites(gbuffer_pass, surface_versions, use_visibility, false);
    gbuffer_pass.SetExecuteChecked([&renderer, frame_slot, use_visibility, &view_bindings, scene_draw, &descriptors](RenderPassContext &context) -> Result {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindGraphics(list, view_bindings);
        BindSceneRoots(scene_draw, list);
        list->ClearDepthStencilView(descriptors.dsv, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);
        if (use_visibility)
        {
            const D3D12_CPU_DESCRIPTOR_HANDLE targets[]{descriptors.RenderTarget(kVisibilityRtvOffset),
                descriptors.RenderTarget(kVisibilityRtvOffset + 1)};
            list->OMSetRenderTargets(2, targets, FALSE, &descriptors.dsv);
            DrawSceneInstances(scene_draw, list, false);
            if (auto drawn = renderer.DrawClusterGeometry(list, frame_slot, 0); !drawn) return drawn;
            return renderer.DrawHlodGeometry(list, frame_slot, 0);
        }
        constexpr float clear_base[] = {0, 0, 0, 0};
        constexpr float clear_normal[] = {0, 0, 0, 0};
        constexpr float clear_metadata[] = {0, 0, 0, 0};
        list->ClearRenderTargetView(descriptors.RenderTarget(kGBufferBaseRtv), clear_base, 0, nullptr);
        list->ClearRenderTargetView(descriptors.RenderTarget(kGBufferMaterialRtv), clear_base, 0, nullptr);
        list->ClearRenderTargetView(descriptors.RenderTarget(kGBufferMotionRtv), clear_base, 0, nullptr);
        list->ClearRenderTargetView(descriptors.RenderTarget(kSurfaceHistoryRtvOffset), clear_base, 0, nullptr);
        for (std::uint32_t plane = 0; plane < renderer.material_sidecar_layout.plane_count; ++plane)
            list->ClearRenderTargetView(descriptors.surface_rtvs[6 + plane], clear_base, 0, nullptr);
        list->ClearRenderTargetView(descriptors.RenderTarget(kGBufferNormalRtv), clear_normal, 0, nullptr);
        list->ClearRenderTargetView(descriptors.RenderTarget(kGBufferMetadataRtv), clear_metadata, 0,
                                                   nullptr);
        list->OMSetRenderTargets(descriptors.surface_target_count, descriptors.surface_rtvs.data(), FALSE, &descriptors.dsv);
        list->SetPipelineState(renderer.scene_pipeline.Get());
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        DrawSceneInstances(scene_draw, list, false);
        if (auto drawn = renderer.DrawClusterGeometry(list, frame_slot, 0); !drawn) return drawn;
        return renderer.DrawHlodGeometry(list, frame_slot, 0);
    });
    auto depth_pyramid_pass = renderer.graph.AddPass(18,
        kRenderPassNames[18], QueueHint::Direct);
    depth_pyramid_pass.Read(versions.depth, Access::ComputeRead);
    versions.current_hzb = depth_pyramid_pass.Write(versions.current_hzb, Access::UnorderedWrite);
    depth_pyramid_pass.SetExecute(
        [&setup, &descriptors, &resources](RenderPassContext &context) { RecordDepthPyramid(setup, descriptors, resources, context, nullptr, {}); });

    if (auto prepared = renderer.AddClusterOcclusionPass(owned_view, frame_slot, cluster_graph,
            versions.current_hzb, true); !prepared) return prepared;
    auto retest_pass = renderer.graph.AddPass(19,
        kRenderPassNames[19], QueueHint::Direct);
    const auto retest = DeclareVisibilityRetestPass(retest_pass, {
        .static_instances = versions.static_instances, .static_refs = versions.static_refs,
        .static_rejected_refs = versions.static_rejected_refs, .static_rejected_args = versions.static_rejected_args,
        .geometry_records = versions.geometry_records, .current_hzb = versions.current_hzb,
        .static_retest_refs = versions.static_retest_refs, .static_retest_args = versions.static_retest_args,
        .static_instances_buffer = static_cast<bool>(resources.static_instances),
        .static_refs_buffer = static_cast<bool>(resources.static_refs)});
    versions.geometry_records = retest.records;
    versions.static_retest_refs = retest.refs;
    versions.static_retest_args = retest.args;
    retest_pass.SetExecute([&renderer, &owned_view, &frame, &static_scene, &view_bindings, &dynamic_lod_state, static_lod_state, &grass_contact, &instances, &geometry, &frame_upload, &descriptors, &resources](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindCompute(list, view_bindings);
        list->SetPipelineState(renderer.visibility_retest_pipeline.Get());
        list->SetComputeRootUnorderedAccessView(22,
            (static_lod_state ? static_lod_state->states : dynamic_lod_state.states).resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(21, frame.geometry_draw_records.resource->GetGPUVirtualAddress());
        const std::array<UINT, 2> visibility_constants{
            static_cast<UINT>(geometry.visibility.visible_ref_stride),
            std::bit_cast<UINT>(EncodeGrassDeformationRadius(
                grass_contact.visibility_radius, OcclusionMode::Enabled))};
        list->SetComputeRoot32BitConstants(
            6, static_cast<UINT>(visibility_constants.size()),
            visibility_constants.data(), 0);
        list->SetComputeRootShaderResourceView(
            16, descriptors.upload_address + frame_upload.retest_visibility_range_offset);
        list->SetComputeRootShaderResourceView(
            17, owned_view.targets.hzb_history[resources.hzb_write_index].resource->GetGPUVirtualAddress());
        list->SetComputeRootShaderResourceView(
            12, static_scene && renderer.static_gpu_scene
                ? renderer.static_gpu_scene->instances.resource->GetGPUVirtualAddress()
                : instances.scene_address);
        list->SetComputeRootShaderResourceView(
            14, frame.static_rejected_refs.resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            3, frame.static_retest_refs.resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            4, frame.static_retest_args.resource->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            8, frame.static_rejected_args.resource->GetGPUVirtualAddress());
        list->Dispatch(kGpuVisibilityBucketCount, 1, 1);
    });

    auto gbuffer_retest_pass = renderer.graph.AddPass(20,
        kRenderPassNames[20], QueueHint::Direct);
    DeclareMaterialSampling(gbuffer_retest_pass, resources.material_sampling,
        use_visibility ? scene.masked_materials : scene.authored_materials,
        use_visibility ? MaterialSampling::Opacity : MaterialSampling::Surface);
    renderer.ReadClusterFrame(gbuffer_retest_pass, cluster_graph, true, true);
    renderer.ReadHlodFrame(gbuffer_retest_pass, hlod_graph, false);
    gbuffer_retest_pass.Read(versions.geometry_records, Access::ShaderRead);
    gbuffer_retest_pass.Read(versions.material_parameters, Access::ShaderRead);
    DeclareGeometryPageReads(gbuffer_retest_pass, resources.geometry_pages);
    if (resources.static_instances)
        gbuffer_retest_pass.Read(versions.static_instances, Access::ShaderRead);
    if (resources.static_refs)
        gbuffer_retest_pass.Read(versions.static_refs, Access::ShaderRead);
    gbuffer_retest_pass.Read(versions.static_retest_refs, Access::ShaderRead);
    gbuffer_retest_pass.Read(versions.static_retest_args, Access::IndirectArgs);
    DeclareGBufferTargetWrites(gbuffer_retest_pass, surface_versions, use_visibility, true);
    gbuffer_retest_pass.SetExecuteChecked([&renderer, &frame, frame_slot, use_visibility, &static_scene, &static_draws, &view_bindings, scene_draw, &bucket_pages, &setup, &geometry, &descriptors](RenderPassContext &context) -> Result {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindGraphics(list, view_bindings);
        BindSceneRoots(scene_draw, list, false);
        const D3D12_CPU_DESCRIPTOR_HANDLE targets[] = {
            descriptors.RenderTarget(kGBufferBaseRtv), descriptors.RenderTarget(kGBufferNormalRtv), descriptors.RenderTarget(kGBufferMetadataRtv),
            descriptors.RenderTarget(kGBufferMaterialRtv), descriptors.RenderTarget(kGBufferMotionRtv), descriptors.RenderTarget(kSurfaceHistoryRtvOffset)};
        list->RSSetViewports(1, &descriptors.viewport);
        list->RSSetScissorRects(1, &descriptors.scissor);
        if (use_visibility)
        {
            const D3D12_CPU_DESCRIPTOR_HANDLE visibility_targets[]{descriptors.RenderTarget(kVisibilityRtvOffset),
                descriptors.RenderTarget(kVisibilityRtvOffset + 1)};
            list->OMSetRenderTargets(2, visibility_targets, FALSE, &descriptors.dsv);
        }
        else list->OMSetRenderTargets(descriptors.surface_target_count, descriptors.surface_rtvs.data(), FALSE, &descriptors.dsv);
        if (auto drawn = renderer.DrawClusterGeometry(list, frame_slot, 0, true); !drawn) return drawn;
        if (!static_scene || !renderer.static_gpu_scene) return Result::Success();
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->SetGraphicsRootShaderResourceView(
            12, renderer.static_gpu_scene->instances.resource->GetGPUVirtualAddress());
        for (std::size_t asset = 0; asset < static_draws.ranges.size(); ++asset)
        {
            if (static_draws.ranges[asset].second == 0 ||
                geometry.retest_ranges[asset].count == 0) continue;
            list->SetGraphicsRoot32BitConstant(
                6, (renderer.material_parameter_bases[render_data::EnvironmentGeometryMaterialOrdinal(static_cast<std::uint32_t>(EnvironmentBucketOrdinal(asset)))] << 1) | 1u, 1);
            list->SetGraphicsRootShaderResourceView(
                14, frame.static_retest_refs.resource->GetGPUVirtualAddress());
            if (auto result = renderer.DrawGeometry(list, frame_slot,
                    EnvironmentPipeline(setup, asset, false), *bucket_pages[asset],
                    geometry.retest_passes[asset], frame.static_retest_args.resource.Get(),
                    asset * kGeometryArgumentStride); !result)
                return result;
        }
        return Result::Success();
    });

    auto final_depth_pyramid_pass = renderer.graph.AddPass(21,
        kRenderPassNames[21], QueueHint::Direct);
    final_depth_pyramid_pass.Read(versions.depth, Access::ComputeRead);
    versions.current_hzb = final_depth_pyramid_pass.ReadWrite(versions.current_hzb, Access::UnorderedWrite);
    if (resources.ssr_hierarchy_allocation)
        versions.ssr_hierarchy = final_depth_pyramid_pass.Write(versions.ssr_hierarchy, Access::UnorderedWrite);
    final_depth_pyramid_pass.SetExecute([&setup, &descriptors, &resources](RenderPassContext &context) {
        RecordDepthPyramid(setup, descriptors, resources, context,
            resources.ssr_hierarchy_allocation ? resources.ssr_hierarchy_allocation->resource.Get() : nullptr, resources.ssr_hierarchy);
    });
    WriteSurfaceDescriptors(view_heaps, {
        .base = owned_view.targets.gbuffer_base.resource.Get(),
        .normal = owned_view.targets.gbuffer_normal.resource.Get(),
        .material = owned_view.targets.gbuffer_material.resource.Get(),
    });
    timings.cpu.graph_base_passes_us = timings.clock.Lap(timings.graph_lap);
    return Result::Success();
}

Result AddMaterialResolvePasses(const FrameSetup &setup, const FrameHistory &history, const FrameScene &scene,
    const FrameInstances &instances, const FrameGeometry &geometry, const FrameDescriptors &descriptors,
    const FrameResources &resources, FrameVersions &versions)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &visibility_frame = setup.visibility_frame;
    const auto &view_bindings = descriptors.bindings;
    const auto surface_versions = versions.Surface(renderer.material_sidecar_layout.plane_count);
    auto &hlod_graph = geometry.hlod_graph;
    auto &cluster_graph = geometry.cluster_graph;
    auto records = renderer.graph.AddPass(26, "RasterDrawRecords",
        QueueHint::Direct);
    records.Read(versions.geometry_records, Access::ComputeRead);
    records.Read(versions.static_visible_refs, Access::ComputeRead);
    records.Read(versions.dynamic_visible_refs, Access::ComputeRead);
    records.Read(versions.static_retest_refs, Access::ComputeRead);
    versions.raster_records = records.ReadWrite(versions.raster_records, Access::UnorderedWrite);
    records.SetExecute([&renderer, &visibility_frame, &view_bindings](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindCompute(list, view_bindings);
        list->SetPipelineState(renderer.raster_records_pipeline.Get());
        for (std::uint32_t i = 0; i < visibility_frame.ranges_cpu.size(); ++i)
        {
            const auto groups = (visibility_frame.ranges_cpu[i].instance_capacity + 63u) / 64u;
            list->SetComputeRoot32BitConstant(6, i, 0);
            list->Dispatch(std::min(groups, 65535u), (groups + 65534u) / 65535u, 1);
        }
    });
    auto count = renderer.graph.AddPass(27, "MaterialCount",
        QueueHint::Direct);
    count.Read(versions.geometry_records, Access::ComputeRead);
    count.Read(versions.mesh_material_bindings, Access::ComputeRead);
    for (const auto &page : resources.geometry_pages) count.Read(page.version, Access::ComputeRead);
    count.Read(versions.visibility_ids, Access::ComputeRead);
    count.Read(versions.raster_records, Access::ComputeRead);
    versions.visibility_counts = count.ReadWrite(versions.visibility_counts, Access::UnorderedWrite);
    versions.gbuffer_metadata = count.ReadWrite(versions.gbuffer_metadata, Access::UnorderedWrite);
    count.SetExecute([&renderer, &owned_view, &view_bindings](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindCompute(list, view_bindings);
        list->SetPipelineState(renderer.visibility_count_pipeline.Get());
        list->Dispatch((owned_view.render_width + 7) / 8, (owned_view.render_height + 7) / 8, 1);
    });
    auto prefix = renderer.graph.AddPass(28, "MaterialPrefix",
        QueueHint::Direct);
    versions.visibility_counts = prefix.ReadWrite(versions.visibility_counts, Access::UnorderedWrite);
    versions.visibility_args = prefix.Write(versions.visibility_args, Access::UnorderedWrite);
    prefix.SetExecute([&renderer, &view_bindings](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindCompute(list, view_bindings);
        list->SetPipelineState(renderer.visibility_prefix_pipeline.Get());
        list->Dispatch(1, 1, 1);
    });
    auto scatter = renderer.graph.AddPass(29, "MaterialScatter",
        QueueHint::Direct);
    scatter.Read(versions.geometry_records, Access::ComputeRead);
    scatter.Read(versions.mesh_material_bindings, Access::ComputeRead);
    for (const auto &page : resources.geometry_pages) scatter.Read(page.version, Access::ComputeRead);
    scatter.Read(versions.visibility_ids, Access::ComputeRead);
    scatter.Read(versions.raster_records, Access::ComputeRead);
    versions.visibility_counts = scatter.ReadWrite(versions.visibility_counts, Access::UnorderedWrite);
    versions.visibility_pixels = scatter.Write(versions.visibility_pixels, Access::UnorderedWrite);
    DeclareSurfacePlaneWrites(scatter, surface_versions, Access::UnorderedWrite, true);
    scatter.SetExecute([&renderer, &owned_view, &view_bindings](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindCompute(list, view_bindings);
        list->SetPipelineState(renderer.visibility_scatter_pipeline.Get());
        list->Dispatch((owned_view.render_width + 7) / 8, (owned_view.render_height + 7) / 8, 1);
    });
    auto resolve = renderer.graph.AddPass(30, "Material.Resolve",
        QueueHint::Direct);
    DeclareMaterialSampling(resolve, resources.material_sampling, scene.authored_materials, MaterialSampling::Surface,
        Access::ComputeRead);
    renderer.ReadClusterFrame(resolve, cluster_graph, false);
    renderer.ReadHlodFrame(resolve, hlod_graph, false);
    resolve.Read(versions.visibility_ids, Access::ComputeRead);
    resolve.Read(versions.visibility_face, Access::ComputeRead);
    resolve.Read(versions.depth, Access::ComputeRead);
    resolve.Read(versions.raster_records, Access::ComputeRead);
    resolve.Read(versions.geometry_records, Access::ComputeRead);
    resolve.Read(versions.material_parameters, Access::ComputeRead);
    resolve.Read(versions.mesh_material_bindings, Access::ComputeRead);
    resolve.Read(versions.visibility_pixels, Access::ComputeRead);
    resolve.Read(versions.visibility_counts, Access::ComputeRead);
    resolve.Read(versions.visibility_args, Access::IndirectArgs);
    resolve.Read(versions.static_visible_refs, Access::ComputeRead);
    resolve.Read(versions.dynamic_visible_refs, Access::ComputeRead);
    resolve.Read(versions.static_retest_refs, Access::ComputeRead);
    resolve.Read(versions.dynamic_instances, Access::ComputeRead);
    if (instances.separate_previous_scene)
        resolve.Read(versions.previous_instances, Access::ComputeRead);
    if (resources.static_instances) resolve.Read(versions.static_instances, Access::ComputeRead);
    if (instances.skinned) resolve.Read(versions.skin_cache, Access::ComputeRead);
    resolve.Read(versions.contact_map, Access::ComputeRead);
    if (instances.skinned && history.skin_valid)
        resolve.Read(versions.previous_skin_cache, Access::ComputeRead);
    for (const auto &page : resources.geometry_pages) resolve.Read(page.version, Access::ComputeRead);
    DeclareSurfacePlaneWrites(resolve, surface_versions, Access::UnorderedWrite, true);
    resolve.SetExecute([&renderer, &owned_view, &view_bindings, &instances](RenderPassContext &context) {
        auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        BindSurfaceCompute(list, view_bindings);
        list->SetComputeRootShaderResourceView(12, instances.scene_address);
        const auto dispatch = [&](UINT variant) {
            list->SetComputeRoot32BitConstant(6, variant, 0);
            list->ExecuteIndirect(renderer.dispatch_signature.Get(), 1,
                owned_view.targets.visibility_dispatch_args.resource.Get(),
                variant * sizeof(D3D12_DISPATCH_ARGUMENTS), nullptr, 0);
        };
        list->SetPipelineState(renderer.surface_resolve_pipeline.Get());
        dispatch(0);
        UINT variant = 1;
        for (const auto &pipeline : renderer.environment_material_resolve_pipelines)
        {
            list->SetPipelineState(pipeline.Get());
            dispatch(variant++);
        }
        list->SetPipelineState(renderer.character_resolve_pipeline.Get());
        for (; variant < kVisibilityVariantCount; ++variant)
            dispatch(variant);
    });
    return Result::Success();
}
}
