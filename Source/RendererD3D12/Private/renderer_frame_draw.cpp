#include "renderer_frame_draw.hpp"

#include <stdexcept>
#include <string>

namespace hs
{
ID3D12PipelineState *EnvironmentPipeline(const FrameSetup &setup, std::size_t asset, bool shadow_draw)
{
    auto &renderer = setup.renderer;
    const bool use_visibility = setup.use_visibility;
    if (renderer.geometry_material_domains[asset].binding_set != 0)
        return shadow_draw ? renderer.hero_shadow_pipeline.Get()
            : use_visibility ? renderer.hero_visibility_pipeline.Get() : renderer.hero_scene_pipeline.Get();
    const auto material = render_data::EnvironmentGeometryMaterialOrdinal(static_cast<std::uint32_t>(EnvironmentBucketOrdinal(asset)));
    return shadow_draw
        ? renderer.environment_material_shadow_pipelines[material].Get()
        : (use_visibility ? renderer.EnvironmentVisibilityPipeline(EnvironmentBucketOrdinal(asset), false)
                          : renderer.environment_material_scene_pipelines[material].Get());
}

void DrawTranslucencyGeometry(const SceneDraw &scene_draw, const FrameTranslucency &translucency,
    ID3D12GraphicsCommandList *list, ID3D12PipelineState *pipeline, bool filter_water, bool want_water)
{
    auto &renderer = scene_draw.setup.renderer;
    auto &frame = scene_draw.setup.frame;
    const auto frame_slot = scene_draw.setup.frame_slot;
    const auto translucency_draws = std::span{scene_draw.geometry.visibility.translucency_storage}.first(scene_draw.geometry.visibility.translucency_count);
    auto &bucket_pages = scene_draw.geometry.pages;
    int bound_source = -1;
    for (const auto &draw : translucency_draws)
    {
        if (filter_water && IsWaterBucket(draw.bucket) != want_water) continue;
        const auto coverage_bucket = draw.bucket < kEnvironmentVisibilityBucketCount
            ? draw.bucket - EnvironmentBucketLod(draw.bucket) : draw.bucket;
        if (!translucency.coverage.source_visible[draw.immutable][coverage_bucket] &&
            !translucency.capture_diagnostics) continue;
        const auto &passes = draw.immutable ? scene_draw.geometry.static_passes : scene_draw.geometry.dynamic_passes;
        const auto &arguments = draw.immutable ? frame.static_draw_args : frame.dynamic_draw_args;
        if (filter_water && !want_water)
        {
            constexpr std::uint64_t kMlabLocalNodeCount = 1ull << 28;
            const auto &record = frame.geometry_draw_records_cpu[passes[draw.bucket][0] >> 2];
            if (draw.immutable || record.index_count < 3u ||
                std::uint64_t{record.instance_count} * (record.index_count / 3u) > kMlabLocalNodeCount ||
                (record.flags & render_data::kGeometryMeshEligible) != 0)
                throw std::runtime_error("Translucency MLAB draw exceeds its node identity range.");
        }
        if (bound_source != draw.immutable)
        {
            list->SetGraphicsRootShaderResourceView(12, draw.immutable
                ? renderer.static_gpu_scene->instances.resource->GetGPUVirtualAddress() : scene_draw.instances.scene_address);
            list->SetGraphicsRootShaderResourceView(14, draw.immutable
                ? frame.static_visible_refs.resource->GetGPUVirtualAddress()
                : frame.dynamic_visible_refs.resource->GetGPUVirtualAddress());
            bound_source = draw.immutable;
        }
        if (auto drawn = renderer.DrawGeometry(list, frame_slot, pipeline, *bucket_pages[draw.bucket],
                passes[draw.bucket][0], arguments.resource.Get(), draw.bucket * kGeometryArgumentStride); !drawn)
            throw std::runtime_error(std::string(drawn.Message()));
    }
}

void DrawSceneInstances(const SceneDraw &scene_draw, ID3D12GraphicsCommandList *list, bool shadow_draw,
    std::uint32_t cascade)
{
    auto &renderer = scene_draw.setup.renderer;
    auto &frame = scene_draw.setup.frame;
    const auto frame_slot = scene_draw.setup.frame_slot;
    const bool use_visibility = scene_draw.setup.use_visibility;
    auto &prepared_scene = renderer.prepared_scene_package;
    const auto &instance_ranges = prepared_scene.order->ranges;
    auto &static_draws = *scene_draw.scene.static_draws;
    const auto &view_bindings = scene_draw.descriptors.bindings;
    auto &bucket_pages = scene_draw.geometry.pages;
    const auto base = scene_draw.instances.scene_address;
    auto *generic_pipeline = shadow_draw ? renderer.shadow_pipeline.Get()
        : (use_visibility ? renderer.visibility_pipeline.Get() : renderer.scene_pipeline.Get());
    auto *hero_pipeline = shadow_draw ? renderer.hero_shadow_pipeline.Get()
        : (use_visibility ? renderer.hero_visibility_pipeline.Get() : renderer.hero_scene_pipeline.Get());
    list->SetPipelineState(generic_pipeline);
    const auto bind_dynamic_draws = [&](std::size_t begin) {
        list->SetGraphicsRootShaderResourceView(12, base);
        list->SetGraphicsRootShaderResourceView(
            14, scene_draw.descriptors.upload_address +
                    scene_draw.frame_upload.dynamic_ref_data_offset + begin * sizeof(GpuStaticDrawRef));
        BindSceneDeformationRoots(list, view_bindings, true, !shadow_draw);
        list->SetGraphicsRoot32BitConstant(
            6, kDefaultSceneDrawMaterial | 1u, 1);
    };
    bind_dynamic_draws(0);
    const auto set_environment_material = [&](std::size_t asset, UINT static_mode) {
        list->SetGraphicsRoot32BitConstant(
            6, (renderer.material_parameter_bases[render_data::EnvironmentGeometryMaterialOrdinal(static_cast<std::uint32_t>(EnvironmentBucketOrdinal(asset)))] << 1) | static_mode, 1);
    };
    const auto visibility_view = shadow_draw ? cascade + 1u : 0u;
    const auto bind_visible_draws = [&] {
        bind_dynamic_draws(0);
        list->SetGraphicsRootShaderResourceView(
            14, frame.dynamic_visible_refs.resource->GetGPUVirtualAddress());
    };
    const auto draw_bucket = [&](std::size_t bucket, bool static_draw,
                                  ID3D12PipelineState *pipeline) {
        const auto &passes = static_draw ? scene_draw.geometry.static_passes : scene_draw.geometry.dynamic_passes;
        auto *arguments = static_draw ? frame.static_draw_args.resource.Get()
                                      : frame.dynamic_draw_args.resource.Get();
        if (auto result = renderer.DrawGeometry(list, frame_slot, pipeline,
                *bucket_pages[bucket], passes[bucket][visibility_view], arguments,
                (visibility_view * kGpuVisibilityBucketCount + bucket) *
                    kGeometryArgumentStride); !result)
            throw std::runtime_error(std::string(result.Message()));
    };
    bool visible_draws_bound = false;
    if (scene_draw.scene.archer_range.second != 0 &&
        (shadow_draw || renderer.geometry_material_domains[kArcherVisibilityBucket].opaque))
    {
        bind_visible_draws();
        visible_draws_bound = true;
        draw_bucket(kArcherVisibilityBucket, false, hero_pipeline);
    }
    for (std::size_t asset = 0; asset < scene_draw.scene.monster_ranges.size(); ++asset)
    {
        const auto [begin, count] = scene_draw.scene.monster_ranges[asset];
        if (count == 0 || (!shadow_draw && !renderer.geometry_material_domains[kMonsterVisibilityBucketBegin + asset].opaque)) continue;
        if (!visible_draws_bound) bind_visible_draws();
        else list->SetGraphicsRoot32BitConstant(6, kDefaultSceneDrawMaterial | 1u, 1);
        visible_draws_bound = true;
        draw_bucket(kMonsterVisibilityBucketBegin + asset, false, hero_pipeline);
    }
    for (std::size_t asset = 0; asset < scene_draw.scene.environment_ranges.size(); ++asset)
    {
        const auto [begin, count] = scene_draw.scene.environment_ranges[asset];
        if (count == 0 || !renderer.geometry_material_domains[asset].opaque) continue;
        set_environment_material(asset, 1);
        if (!visible_draws_bound)
        {
            list->SetGraphicsRootShaderResourceView(12, base);
            list->SetGraphicsRootShaderResourceView(
                14, frame.dynamic_visible_refs.resource->GetGPUVirtualAddress());
            visible_draws_bound = true;
        }
        draw_bucket(asset, false, EnvironmentPipeline(scene_draw.setup, asset, shadow_draw));
    }
    list->SetPipelineState(generic_pipeline);
    if (!static_draws.refs.empty())
    {
        const auto ref_base = scene_draw.descriptors.static_ref_resource->GetGPUVirtualAddress();
        list->SetGraphicsRootShaderResourceView(
            12, renderer.static_gpu_scene->instances.resource->GetGPUVirtualAddress());
        list->SetGraphicsRoot32BitConstant(6, kDefaultSceneDrawMaterial | 1u, 1);
        bool static_refs_bound = false;
        for (std::size_t asset = 0; asset < static_draws.ranges.size(); ++asset)
        {
            const auto [begin, count] = static_draws.ranges[asset];
            if (count == 0 || scene_draw.geometry.visibility.static_ranges[asset].count == 0 || !renderer.geometry_material_domains[asset].opaque) continue;
            set_environment_material(asset, 1);
            if (!static_refs_bound)
                list->SetGraphicsRootShaderResourceView(
                    14, frame.static_visible_refs.resource->GetGPUVirtualAddress());
            static_refs_bound = true;
            draw_bucket(asset, true, EnvironmentPipeline(scene_draw.setup, asset, shadow_draw));
        }
        list->SetPipelineState(generic_pipeline);
        if (static_draws.ground_range.second != 0)
        {
            list->SetGraphicsRoot32BitConstant(
                6, kDefaultSceneDrawMaterial | 1u, 1);
            list->SetGraphicsRootShaderResourceView(
                14, ref_base);
            list->SetGraphicsRoot32BitConstant(6, scene_draw.geometry.terrain_material, 1);
            auto *ground_pipeline = shadow_draw ? generic_pipeline : scene_draw.geometry.terrain_pipeline;
            if (auto result = renderer.DrawGeometry(list, frame_slot, ground_pipeline,
                    renderer.procedural_geometry, scene_draw.geometry.ground_passes[visibility_view]); !result)
                throw std::runtime_error(std::string(result.Message()));
        }
    }
    if (instance_ranges[kInstanceTerrainBucket].second != 0)
    {
        bind_dynamic_draws(0);
        list->SetGraphicsRoot32BitConstant(6, scene_draw.geometry.terrain_material, 1);
        auto *ground_pipeline = shadow_draw ? generic_pipeline : scene_draw.geometry.terrain_pipeline;
        if (auto result = renderer.DrawGeometry(list, frame_slot, ground_pipeline,
                renderer.procedural_geometry, scene_draw.geometry.dynamic_terrain_passes[visibility_view]); !result)
            throw std::runtime_error(std::string(result.Message()));
    }
    if (instance_ranges[kInstanceOtherBucket].second != 0)
    {
        bind_dynamic_draws(0);
        if (auto result = renderer.DrawGeometry(list, frame_slot, generic_pipeline,
                renderer.procedural_geometry, scene_draw.geometry.procedural_passes[visibility_view]); !result)
            throw std::runtime_error(std::string(result.Message()));
    }
    for (std::size_t shape = 0; shape < kItemShapeCount; ++shape)
    {
        if (instance_ranges[kInstanceItemBucketBegin + shape].second == 0) continue;
        bind_dynamic_draws(0);
        if (auto result = renderer.DrawGeometry(list, frame_slot, generic_pipeline,
                renderer.item_geometry[shape], scene_draw.geometry.item_passes[shape][visibility_view]); !result)
            throw std::runtime_error(std::string(result.Message()));
    }
}

void BindSceneRoots(const SceneDraw &scene_draw, ID3D12GraphicsCommandList *list, bool cached_skin, bool history)
{
    auto &renderer = scene_draw.setup.renderer;
    const auto &static_scene = scene_draw.scene.static_scene;
    const auto &view_bindings = scene_draw.descriptors.bindings;
    BindSceneDeformationRoots(list, view_bindings, cached_skin, history);
    list->SetGraphicsRootShaderResourceView(
        12, static_scene && renderer.static_gpu_scene
                ? renderer.static_gpu_scene->instances.resource->GetGPUVirtualAddress()
                : scene_draw.instances.scene_address);
    list->SetGraphicsRootShaderResourceView(
        14, scene_draw.descriptors.static_ref_resource->GetGPUVirtualAddress());
}
}
