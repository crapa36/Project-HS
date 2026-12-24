#include "renderer_frame_shadows.hpp"

#include "renderer_caster_storage.hpp"
#include "renderer_frame_draw.hpp"
#include "renderer_frame_scene.hpp"
#include "renderer_frame_stages.hpp"
#include "renderer_shadow_demand.hpp"
#include "renderer_view_bindings.hpp"
#include "visibility_encoding.hpp"

#include <hs/render_data/static_shadow.hpp>

#include <algorithm>
#include <cassert>
#include <cfloat>
#include <cmath>
#include <ranges>
#include <unordered_map>

namespace hs
{
namespace
{
void NoteShadowMaterial(ShadowBinding &binding, bool environment, UINT ordinal)
{
    constexpr auto kNoShadowMaterial = UINT32_MAX;
    constexpr auto kAmbiguousShadowMaterial = UINT32_MAX - 1u;
    auto &source_material = binding.source_material;
    if (!environment) source_material = kAmbiguousShadowMaterial;
    else if (source_material == kNoShadowMaterial) source_material = ordinal;
    else if (source_material != ordinal) source_material = kAmbiguousShadowMaterial;
}

bool HasTranslucentSurface(std::span<const GeometryMaterialDomains, kGpuVisibilityBucketCount> domains,
    const RenderInstance &source)
{
    if (render_data::IsEnvironmentMesh(source.mesh))
        return domains[render_data::EnvironmentGeometryOrdinal(source.mesh, source.environment_variant) *
            render_data::kEnvironmentGeometryLodCount].translucent;
    if (source.mesh == RenderMesh::Archer)
        return domains[kArcherVisibilityBucket].translucent;
    if (IsMonsterMesh(source.mesh))
        return domains[kMonsterVisibilityBucketBegin +
            static_cast<std::size_t>(source.mesh) - static_cast<std::size_t>(RenderMesh::MonsterMelee)].translucent;
    return source.mesh == RenderMesh::EnemyProjectile;
}

Result AppendShadowSurface(const ShadowSurfaceInputs &inputs, const RenderInstance &source, const GpuInstance *draw,
    std::size_t dynamic_index, std::vector<ShadowSurfaceReceiver> &destination,
    std::vector<VirtualShadowReceiver> &forward_receivers, const render_data::GeometryBounds *proxy_bounds = nullptr)
{
    const bool environment=render_data::IsEnvironmentMesh(source.mesh);
    const auto scale=draw?draw->scale:DirectX::XMFLOAT4{source.scale.x,source.scale.y,source.scale.z,1};
    const auto center=draw?draw->position:DirectX::XMFLOAT4{source.position.x,
        source.position.y+(environment?0.0f:source.scale.y*0.5f),source.position.z,0};
    const double yaw=draw?draw->yaw:source.yaw;
    if(!std::isfinite(center.x)||!std::isfinite(center.y)||!std::isfinite(center.z)||
       !std::isfinite(scale.x)||!std::isfinite(scale.y)||!std::isfinite(scale.z)||!std::isfinite(yaw))
        return Result::Failure(ErrorCode::InvalidState,"hs_renderer_d3d12","Camera shadow receiver transform is nonfinite.");
    std::array<double,3> lo{INFINITY,INFINITY,INFINITY},hi{-INFINITY,-INFINITY,-INFINITY};
    const auto merge_local=[&](const auto &bounds) {
        for(unsigned axis=0;axis<3;++axis)
        { lo[axis]=std::min(lo[axis],double(bounds.minimum[axis]));hi[axis]=std::max(hi[axis],double(bounds.maximum[axis])); }
    };
    if(proxy_bounds) merge_local(*proxy_bounds);
    else if(environment)
    {
        const auto &box=inputs.environment_bounds[render_data::EnvironmentGeometryOrdinal(source.mesh, source.environment_variant)];
        for(unsigned axis=0;axis<3;++axis) { lo[axis]=box[axis];hi[axis]=box[axis+3]; }
    }
    else if(source.mesh==RenderMesh::Archer)
    {
        const auto &slots=inputs.archer_palettes.slots;
        if(dynamic_index>=slots.size()||slots[dynamic_index]==UINT32_MAX)
        return Result::Success();
        const auto &bounds=inputs.archer_bounds;
        const auto &palette=inputs.prepared_archer_palettes[inputs.archer_palettes.sources[slots[dynamic_index]]].bones;
        lo={0,0,0};hi={0,0,0};std::array<double,3> magnitude{};
        double source_l1{};
        for(unsigned column=0;column<3;++column)
            source_l1+=std::max(std::abs(double(bounds.minimum[column])),std::abs(double(bounds.maximum[column])));
        for(unsigned bone=0;bone<inputs.archer_bone_count;++bone)
        {
            const auto &matrix=palette[bone];
            for(unsigned axis=0;axis<3;++axis)
            {
                double minimum{},maximum{},absolute{};
                for(unsigned column=0;column<3;++column)
                {
                    const double coefficient=matrix.m[axis][column];
                    const double a=coefficient*bounds.minimum[column],b=coefficient*bounds.maximum[column];
                    minimum+=std::min(a,b);
                    maximum+=std::max(a,b);
                    absolute+=std::max(std::abs(a),std::abs(b));
                }
                const double translation=matrix.m[axis][3];
                lo[axis]=std::min(lo[axis],minimum+translation);
                hi[axis]=std::max(hi[axis],maximum+translation);
                magnitude[axis]=std::max(magnitude[axis],absolute+std::abs(translation));
            }
        }
        constexpr double gamma64=(64*0x1p-24)/(1-64*0x1p-24);
        for(unsigned axis=0;axis<3;++axis)
        {
            const double pad=gamma64*magnitude[axis]*1.0011+64*double(FLT_MIN)*(1+source_l1);
            lo[axis]=lo[axis]*1.0011-pad;hi[axis]=hi[axis]*1.0011+pad;
        }
    }
    else if(IsMonsterMesh(source.mesh))
    {
        const auto &asset=inputs.monster_assets[static_cast<UINT>(source.mesh)-static_cast<UINT>(RenderMesh::MonsterMelee)];
        const auto &skin=inputs.dynamic_skin;
        if(!(asset.deformation_flags&render_data::kMonsterBoundsPositionEnclosure)||
           dynamic_index>=skin.pose_times.size())
        return Result::Success();
        const auto clip=std::min((skin.pose_flags[dynamic_index]>>kInstanceMeshVariantShift)&0xfu,4u);
        const auto meta=asset.clip_meta[clip];
        if(!meta.y) return Result::Success();
        if(!std::isfinite(skin.pose_times[dynamic_index]))
            return Result::Failure(ErrorCode::InvalidState,"hs_renderer_d3d12","Camera skin receiver time is nonfinite.");
        const float frame_position=std::clamp(skin.pose_times[dynamic_index],0.0f,1.0f)*float(meta.y-1u);
        const auto frame0=std::min(static_cast<UINT>(std::floor(frame_position)),meta.y-1u);
        const auto selected_lod=dynamic_index<inputs.ordered_monster_lods.size()?inputs.ordered_monster_lods[dynamic_index]:0u;
        const auto *found=asset.IntervalBound(selected_lod,
            static_cast<CharacterAnimationClip>(clip),frame0);
        if(!found) return Result::Success();
        for(unsigned axis=0;axis<3;++axis) { lo[axis]=found->minimum[axis];hi[axis]=found->maximum[axis]; }
    }
    else
    {
        merge_local(source.mesh==RenderMesh::EnemyProjectile?inputs.projectile_bounds:
            IsItemMesh(source.mesh)?inputs.items[ItemShapeOrdinal(source)].metadata.bounds:inputs.procedural_bounds);
        if(source.mesh==RenderMesh::Area||source.mesh==RenderMesh::Ground) { lo[1]*=.1;hi[1]*=.1; }
        else if(source.mesh==RenderMesh::DirtPatch) { lo[1]*=.035;hi[1]*=.035; }
    }
    const double wind=render_data::HasEnvironmentWind(source.mesh,source.environment_variant)?inputs.wind_radius:0;
    const auto receiver=TransformShadowSurfaceBounds(lo,hi,{scale.x,scale.y,scale.z},
        {center.x,center.y,center.z},yaw,wind);
    if(!receiver)
        return Result::Failure(ErrorCode::InvalidState,"hs_renderer_d3d12","Camera shadow receiver bounds are unbounded.");
    destination.push_back(*receiver);
    if (HasTranslucentSurface(inputs.material_domains, source))
        forward_receivers.push_back(VirtualShadowReceiver::CameraSurface(receiver->minimum, receiver->maximum));
    return Result::Success();
}

struct ShadowCasterGeometry
{
    std::uint32_t bucket{};
    const GeometryPageGpu *page{};
    std::uint32_t pass{};
    UINT ordinal{};
    UINT material{};
    bool environment{}, terrain{};
    std::optional<std::size_t> item;
};

ShadowCasterGeometry ResolveShadowCasterGeometry(const ShadowCasterGeometryInputs &inputs,
    const RenderInstance &source, bool immutable, std::uint32_t monster_lod)
{
    ShadowCasterGeometry geometry;
    geometry.environment = render_data::IsEnvironmentMesh(source.mesh);
    geometry.terrain = source.mesh == RenderMesh::Ground || source.mesh == RenderMesh::DirtPatch;
    const auto monster_family = static_cast<UINT>(source.mesh) - static_cast<UINT>(RenderMesh::MonsterMelee);
    geometry.bucket = geometry.environment ? render_data::EnvironmentShadowPage(static_cast<UINT>(
            render_data::EnvironmentGeometryOrdinal(source.mesh, source.environment_variant)))
        : source.mesh == RenderMesh::Archer ? kArcherVisibilityBucket
        : IsMonsterMesh(source.mesh) ? kMonsterVisibilityBucketBegin +
            (monster_lod == 0 ? monster_family : 6u + 2u * monster_family + monster_lod - 1u)
        : UINT32_MAX;
    geometry.page = geometry.bucket != UINT32_MAX ? inputs.pages[geometry.bucket] : &inputs.procedural;
    geometry.pass = geometry.bucket != UINT32_MAX
        ? (immutable ? inputs.static_passes[geometry.bucket][1] : inputs.dynamic_passes[geometry.bucket][1])
        : immutable ? inputs.ground_pass : geometry.terrain ? inputs.dynamic_terrain_pass : inputs.procedural_pass;
    if (IsItemMesh(source.mesh))
    {
        geometry.item = ItemShapeOrdinal(source);
        geometry.page = &inputs.items[*geometry.item];
        geometry.pass = inputs.item_passes[*geometry.item][1];
    }
    geometry.ordinal = geometry.environment ? render_data::EnvironmentGeometryMaterialOrdinal(EnvironmentBucketOrdinal(geometry.bucket))
        : geometry.terrain ? kTerrainMaterialOrdinal : UINT32_MAX;
    geometry.material = geometry.ordinal < kAuthoredMaterialNames.size()
        ? (inputs.material_parameter_bases[geometry.ordinal] << 1) | 1u : kDefaultSceneDrawMaterial | 1u;
    return geometry;
}

std::uint32_t ResolveShadowGroup(ShadowGroupTable &table, const ShadowCasterGeometryInputs &inputs,
    const ShadowCasterGeometry &geometry, bool immutable)
{
    const auto binding_key = (std::uint64_t(geometry.material) << 32) | (immutable ? 0x80000000u : 0u) |
        geometry.page->page_slot;
    const auto binding_slot = geometry.item ? kGpuVisibilityBucketCount + 2 + *geometry.item
        : ShadowCasterGroupSelector(geometry.bucket, kGpuVisibilityBucketCount, geometry.terrain);
    return ResolveShadowCasterGroup(table.indices[immutable ? 1u : 0u][binding_slot], table.groups, binding_key, [&] {
        const auto &group = inputs.group_templates[geometry.bucket != UINT32_MAX ? geometry.bucket : kGpuVisibilityBucketCount];
        table.groups.push_back({binding_key, group.frontend, geometry.page->index_count, 0, 0,
            geometry.page->meshlet_count});
        table.bindings.push_back({geometry.page, group.pipeline, geometry.material, immutable});
    });
}

DirectX::XMFLOAT4 StaticCasterSphere(const GeometryPageGpu &page, const RenderInstance &source, bool environment)
{
    const auto &sphere = page.metadata.bounds.sphere;
    const float sx = sphere[0] * source.scale.x, sy = sphere[1] * source.scale.y, sz = sphere[2] * source.scale.z;
    const float sine = std::sin(source.yaw), cosine = std::cos(source.yaw);
    const float radius = sphere[3] * std::max({std::abs(source.scale.x), std::abs(source.scale.y), std::abs(source.scale.z)});
    return {source.position.x + cosine * sx + sine * sz,
        source.position.y + (environment ? 0.0f : source.scale.y * 0.5f) + sy,
        source.position.z - sine * sx + cosine * sz, radius};
}

void InheritShadowCasterHistory(VirtualShadowCaster &caster, const VirtualShadowCaster &old)
{
    caster.previous_bounds = old.current_bounds;
    caster.previous_revisions = old.current_revisions;
    caster.previous_cut_revision = old.current_cut_revision;
    caster.previous_generation = old.instance_generation;
    caster.previous_present = true;
    caster.previous_immutable_source = old.immutable_source;
    caster.previous_skin = old.skin;
}
}

void CollectCsmLodWindows(std::span<const RenderViewSample> views,
    DirectX::XMFLOAT3 sun_direction, float distance, std::uint32_t resolution,
    std::vector<MonsterLodShadowWindow> &windows)
{
    windows.clear();
    for (const auto &view : views)
    {
        const DirectX::XMFLOAT3 center{view.camera.target.x, view.camera.target.y, view.camera.target.z};
        CascadedShadowViewFacts facts;
        if (!PrepareCascadedShadowViewFacts(sun_direction, center, distance, resolution, facts))
        {
            windows.clear();
            return;
        }
        for (std::size_t level = 0; level < 3; ++level)
        {
            const auto &m = facts.light_view; const auto &b = facts.bounds[level];
            const double guard = 2.0 * facts.texels[level];
            windows.push_back({{m._11, m._21, m._31}, {m._12, m._22, m._32},
                double(b.x) - m._41 - guard, double(b.y) - m._42 - guard,
                double(b.z) - m._41 + guard, double(b.w) - m._42 + guard, facts.texels[level]});
        }
    }
}

void DeclareCascadedShadowSceneReads(PassBuilder &pass, const CascadedShadowSceneReads &reads)
{
    pass.Read(reads.geometry_records, Access::ShaderRead);
    pass.Read(reads.material_parameters, Access::ShaderRead);
    pass.Read(reads.hero_bindings, Access::ShaderRead);
    pass.Read(reads.dynamic_instances, Access::ShaderRead);
    if (reads.skinned_instances) pass.Read(reads.skin_cache, Access::ShaderRead);
    pass.Read(reads.contact_map, Access::ShaderRead);
    if (reads.static_instances_buffer) pass.Read(reads.static_instances, Access::ShaderRead);
    if (reads.static_refs_buffer) pass.Read(reads.static_refs, Access::ShaderRead);
    pass.Read(reads.static_visible_refs, Access::ShaderRead);
    pass.Read(reads.static_draw_args, Access::IndirectArgs);
    pass.Read(reads.dynamic_visible_refs, Access::ShaderRead);
    pass.Read(reads.dynamic_draw_args, Access::IndirectArgs);
}

EnvironmentSurfaceBounds MergeEnvironmentSurfaceBounds(std::span<const EnvironmentMeshGpu> meshes)
{
    EnvironmentSurfaceBounds merged;
    for (std::size_t ordinal = 0; ordinal < merged.size(); ++ordinal)
    {
        auto &box = merged[ordinal];
        const auto &first = meshes[ordinal * 3].metadata.bounds;
        for (unsigned axis = 0; axis < 3; ++axis)
        { box[axis] = first.minimum[axis]; box[axis + 3] = first.maximum[axis]; }
        for (unsigned lod = 1; lod < 3; ++lod)
        {
            const auto &bounds = meshes[ordinal * 3 + lod].metadata.bounds;
            for (unsigned axis = 0; axis < 3; ++axis)
            { box[axis] = std::min(box[axis], bounds.minimum[axis]); box[axis + 3] = std::max(box[axis + 3], bounds.maximum[axis]); }
        }
    }
    return merged;
}

Result CollectStaticShadowSurfaces(const StaticShadowSurfaceInputs &inputs, StaticShadowCasterBatch &batch)
{
    batch.surface_receivers.clear();
    batch.receivers.clear();
    batch.surface_aggregate.reset();
    for (const auto &reference : inputs.leaf_refs)
        if (auto added = AppendShadowSurface(inputs.surfaces, inputs.instances[reference.instance_index], nullptr,
                SIZE_MAX, batch.surface_receivers, batch.receivers); !added) return added;
    for (std::size_t index = 0; index < inputs.hlod_instances.size(); ++index)
        if (auto added = AppendShadowSurface(inputs.surfaces, inputs.hlod_instances[index], nullptr, SIZE_MAX,
                batch.surface_receivers, batch.receivers, &inputs.hlod_proxies->at(index).bounds); !added)
            return added;
    for (const auto &surface : batch.surface_receivers)
    {
        auto &aggregate = batch.surface_aggregate;
        if (!aggregate) aggregate = surface;
        else
        {
            aggregate->minimum.x = std::min(aggregate->minimum.x, surface.minimum.x);
            aggregate->minimum.y = std::min(aggregate->minimum.y, surface.minimum.y);
            aggregate->minimum.z = std::min(aggregate->minimum.z, surface.minimum.z);
            aggregate->maximum.x = std::max(aggregate->maximum.x, surface.maximum.x);
            aggregate->maximum.y = std::max(aggregate->maximum.y, surface.maximum.y);
            aggregate->maximum.z = std::max(aggregate->maximum.z, surface.maximum.z);
        }
    }
    return Result::Success();
}

StaticShadowCasterBatch MakeStaticShadowSignature(const StaticShadowSignatureInputs &inputs)
{
    StaticShadowCasterBatch signature;
    signature.source=inputs.scene; signature.generation=inputs.generation;
    signature.receiver_hlod_scene=inputs.receiver_hlod_scene;
    signature.density=inputs.density; signature.wind_radius=inputs.wind_radius;
    signature.mesh_shader=inputs.mesh_shader;
    for(std::size_t ordinal=0;ordinal<kEnvironmentMaterialNames.size();++ordinal)
    {
        const auto bucket=render_data::EnvironmentShadowPage(static_cast<UINT>(ordinal));
        if (inputs.environment_ranges[bucket].second == 0) continue;
        const auto *page=inputs.pages[bucket];
        signature.geometry[ordinal]=page ? (std::uint64_t(page->generation)<<32)|page->page_slot : 0;
        signature.passes[ordinal]=inputs.static_passes[bucket][1];
        if (page) signature.caster_spheres[ordinal]=page->metadata.bounds.sphere;
        signature.receiver_bounds[ordinal]=inputs.environment_bounds[ordinal];
    }
    if (inputs.ground_range.second != 0)
    {
        signature.geometry.back()=(std::uint64_t(inputs.procedural.generation)<<32)|inputs.procedural.page_slot;
        signature.passes.back()=inputs.ground_pass;
        const auto &bounds=inputs.procedural.metadata.bounds;
        signature.caster_spheres.back()=bounds.sphere;
        for(unsigned axis=0;axis<3;++axis)
        { signature.receiver_bounds.back()[axis]=bounds.minimum[axis]; signature.receiver_bounds.back()[axis+3]=bounds.maximum[axis]; }
    }
    return signature;
}

Result CollectStaticShadowCasters(const StaticShadowCasterInputs &inputs, std::span<StaticDrawData::ShadowBase> bases,
    ShadowGroupTable &groups, StaticShadowCasterBatch &batch, std::vector<VirtualShadowCaster> &removed)
{
    std::unordered_map<ShadowCasterKey, std::size_t, ShadowCasterKeyHash> previous_indices, indices;
    indices.reserve(inputs.leaf_refs.size());
    if (inputs.previous)
        for (std::size_t i = 0; i < inputs.previous->keys.size(); ++i) previous_indices.emplace(inputs.previous->keys[i], i);
    for (std::size_t index = 0; index < inputs.leaf_refs.size(); ++index)
    {
        const auto &reference = inputs.leaf_refs[index];
        const auto &source = inputs.instances[reference.instance_index];
        if (!render_data::IsShadowCasterMesh(source)) continue;
        const auto geometry = ResolveShadowCasterGeometry(inputs.geometry, source, true, 0);
        if (!geometry.page || geometry.pass == 0) return Result::Failure(ErrorCode::InvalidState,
            "hs_renderer_d3d12", "Virtual caster has no complete geometry record.");
        const auto draw_group = ResolveShadowGroup(groups, inputs.geometry, geometry, true);
        const auto &key = inputs.keys[index];
        const VirtualShadowCaster *previous{};
        if (const auto found = previous_indices.find(key); found != previous_indices.end())
            previous = &inputs.previous->records[found->second];
        const auto cut_revision = (std::uint64_t(geometry.page->generation) << 32) | geometry.page->page_slot;
        VirtualShadowCaster caster;
        caster.skin = source.mesh == RenderMesh::Archer || IsMonsterMesh(source.mesh);
        caster.grass = source.mesh == RenderMesh::Grass;
        caster.wind = render_data::HasEnvironmentWind(source.mesh, source.environment_variant);
        auto &base = bases[index];
        if (!base.valid || base.geometry_revision != cut_revision)
            base = {StaticCasterSphere(*geometry.page, source, geometry.environment), cut_revision, true};
        caster.current_bounds = base.sphere;
        if (caster.wind) caster.current_bounds.w += inputs.wind_radius;
        caster.current_revisions = source.revisions;
        caster.current_cut_revision = cut_revision;
        caster.instance_index = reference.instance_index | 0x80000000u;
        caster.instance_generation = reference.instance_generation;
        caster.source_ref = static_cast<std::uint32_t>(index);
        caster.geometry_record = geometry.pass >> 2;
        caster.draw_group = draw_group;
        caster.immutable_source = true;
        if (!indices.emplace(key, batch.records.size()).second) continue;
        batch.keys.push_back(key);
        if (previous) InheritShadowCasterHistory(caster, *previous);
        NoteShadowMaterial(groups.bindings[draw_group], geometry.environment, geometry.ordinal);
        if (geometry.environment && !caster.grass) batch.opacity_materials[geometry.ordinal] = true;
        batch.records.push_back(caster);
    }
    if (!inputs.previous) return Result::Success();
    std::vector<std::size_t> removed_indices;
    for (std::size_t i = 0; i < inputs.previous->keys.size(); ++i)
        if (!indices.contains(inputs.previous->keys[i])) removed_indices.push_back(i);
    std::ranges::sort(removed_indices, {}, [&](std::size_t i) { return inputs.previous->keys[i]; });
    for (const auto i : removed_indices)
    {
        auto &caster = removed.emplace_back(inputs.previous->records[i]);
        AdvanceShadowCasterHistory(caster);
        caster.present = false;
    }
    return Result::Success();
}

Result RebindStaticShadowCasters(const StaticShadowRebindInputs &inputs, std::span<StaticDrawData::ShadowBase> bases,
    ShadowGroupTable &groups, StaticShadowCasterBatch &batch)
{
    for (auto &caster : batch.records)
    {
        const auto &source = inputs.instances[inputs.refs[caster.source_ref].instance_index];
        const auto geometry = ResolveShadowCasterGeometry(inputs.geometry, source, true, 0);
        if (!geometry.page || geometry.pass == 0)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Virtual caster has no complete geometry record.");
        const auto cut_revision = (std::uint64_t(geometry.page->generation) << 32) | geometry.page->page_slot;
        const auto shape = geometry.environment ? EnvironmentBucketOrdinal(geometry.bucket) : StaticShadowCasterBatch::kGeometryCount - 1;
        auto &base = bases[caster.source_ref];
        if (!base.valid || base.geometry_revision != cut_revision ||
            inputs.previous.caster_spheres[shape] != batch.caster_spheres[shape])
            base = {StaticCasterSphere(*geometry.page, source, geometry.environment), cut_revision, true};
        caster.current_bounds = base.sphere;
        if (caster.wind) caster.current_bounds.w += inputs.wind_radius;
        caster.current_cut_revision = cut_revision;
        caster.draw_group = ResolveShadowGroup(groups, inputs.geometry, geometry, true);
        NoteShadowMaterial(groups.bindings[caster.draw_group], geometry.environment, geometry.ordinal);
        caster.geometry_record = geometry.pass >> 2;
        caster.current_revisions.material = source.revisions.material;
    }
    return Result::Success();
}

Result CollectDynamicShadowCasters(const DynamicShadowCasterInputs &inputs, ShadowGroupTable &groups,
    const DynamicShadowCasterOutputs &outputs)
{
    std::size_t matched_previous{}, prepared{};
    const auto &skin = inputs.surfaces.dynamic_skin;
    const auto monster_lods = inputs.surfaces.ordered_monster_lods;
    for (std::size_t index = 0; index < inputs.refs.size(); ++index)
    {
        if (skin.cooked_bounds[index] && !skin.needed[index])
            continue;
        const auto &source = inputs.instances[index];
        const auto &reference = inputs.refs[index];
        const auto &instance = inputs.scene_instances[reference.instance_index];
        const auto surface_begin = outputs.surface_receivers.size();
        if (auto added = AppendShadowSurface(inputs.surfaces, source, &instance, index,
                outputs.surface_receivers, outputs.receivers); !added) return added;
        if (!render_data::IsShadowCasterMesh(source)) continue;
        const bool hero = source.mesh == RenderMesh::Archer || IsMonsterMesh(source.mesh);
        if (IsMonsterMesh(source.mesh) && (index >= monster_lods.size() || monster_lods[index] >= 3u))
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Monster shadow reference has no valid selected LOD.");
        const auto geometry = ResolveShadowCasterGeometry(inputs.geometry, source, false,
            IsMonsterMesh(source.mesh) ? monster_lods[index] : 0u);
        if (!geometry.page || geometry.pass == 0) return Result::Failure(ErrorCode::InvalidState,
            "hs_renderer_d3d12", "Virtual caster has no complete geometry record.");
        const auto draw_group = ResolveShadowGroup(groups, inputs.geometry, geometry, false);
        const ShadowCasterKey key{false, source.stable_id, source.stable_id == 0 ? reference.instance_index + 1u : 0u};
        const auto found = inputs.previous.find(key);
        const auto cut_revision = (std::uint64_t(geometry.page->generation) << 32) | geometry.page->page_slot;
        VirtualShadowCaster caster;
        caster.skin = hero;
        caster.grass = source.mesh == RenderMesh::Grass;
        caster.wind = render_data::HasEnvironmentWind(source.mesh, source.environment_variant);
        if (hero && outputs.surface_receivers.size() > surface_begin)
        {
            const auto sphere = ShadowSurfaceCasterSphere(outputs.surface_receivers.back(), caster.packed_half_extents);
            if (!sphere)
                return Result::Failure(ErrorCode::InvalidState,"hs_renderer_d3d12","Qualified skin shadow radius is unbounded.");
            caster.current_bounds = {sphere->x, sphere->y, sphere->z, sphere->w};
        }
        else
        {
            const auto &sphere = geometry.page->metadata.bounds.sphere;
            const float sx = sphere[0] * source.scale.x, sy = sphere[1] * source.scale.y, sz = sphere[2] * source.scale.z;
            const auto center = instance.position;
            const float radius = sphere[3] * std::max({std::abs(source.scale.x), std::abs(source.scale.y), std::abs(source.scale.z)});
            if (hero)
                caster.current_bounds = {center.x, center.y, center.z, std::max(center.w, std::sqrt(sx*sx + sy*sy + sz*sz) + radius)};
            else
            {
                const float sine = std::sin(instance.yaw), cosine = std::cos(instance.yaw);
                caster.current_bounds = {center.x + cosine * sx + sine * sz, center.y + sy,
                    center.z - sine * sx + cosine * sz, radius};
            }
        }
        if (caster.wind) caster.current_bounds.w += inputs.surfaces.wind_radius;
        caster.current_revisions = inputs.scene_slots.Revisions(reference.instance_index);
        caster.current_cut_revision = cut_revision;
        caster.instance_index = reference.instance_index;
        caster.instance_generation = reference.instance_generation;
        caster.source_ref = static_cast<std::uint32_t>(index);
        caster.geometry_record = geometry.pass >> 2;
        caster.draw_group = draw_group;
        caster.immutable_source = false;
        auto &current = outputs.current.try_emplace(key).first->second;
        if (!MarkShadowCasterPrepared(current.prepared_epoch, inputs.preparation_epoch)) continue;
        ++prepared;
        if (!inputs.new_session && found != inputs.previous.end())
        {
            ++matched_previous;
            InheritShadowCasterHistory(caster, found->second.caster);
        }
        NoteShadowMaterial(groups.bindings[draw_group], geometry.environment, geometry.ordinal);
        if (geometry.environment && !caster.grass) outputs.opacity_materials[geometry.ordinal] = true;
        current.caster = caster;
        outputs.casters.push_back(caster);
    }
    PruneShadowCasterStorage(outputs.current, inputs.preparation_epoch, prepared);
    assert(outputs.current.size() == prepared);
    if (inputs.new_session || matched_previous == inputs.previous.size()) return Result::Success();
    std::vector<const ShadowCasterMap::value_type *> removed;
    removed.reserve(inputs.previous.size() - matched_previous);
    for (const auto &entry : inputs.previous)
        if (!outputs.current.contains(entry.first)) removed.push_back(&entry);
    std::ranges::sort(removed, {}, [](const auto *entry) { return entry->first; });
    for (const auto *entry : removed)
    {
        auto &caster = outputs.casters.emplace_back(entry->second.caster);
        AdvanceShadowCasterHistory(caster);
        caster.present = false;
    }
    return Result::Success();
}

Result PrepareFrameShadows(const FrameSetup &setup, const FrameLights &lights, const FrameHistory &history,
    const FrameCamera &camera, const FrameScene &scene, const FrameInstances &instances,
    const FrameGeometry &geometry, FrameShadows &shadows)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto &view_input = setup.view_input;
    const auto frame_slot = setup.frame_slot;
    const auto far_plane = setup.view_input.far_plane;
    auto &prepared_scene = renderer.prepared_scene_package;
    const auto &render_instances = prepared_scene.ordered_instances;
    const auto &static_scene = scene.static_scene;
    auto &static_draws = *scene.static_draws;
    const auto shadow_distance = renderer.config.shadow_distance_m;
    const auto persistent_instances = renderer.dynamic_scene_slots.Instances();
    auto &static_shadow_batch = shadows.static_batch;
    auto &virtual_shadow_inputs = shadows.virtual_inputs;
    const auto &primary_sun = lights.primary_sun;
    const auto &grass_contact = instances.grass_contact;
    auto &bucket_pages = geometry.pages;
    owned_view.virtual_shadows.BeginFramePolicy();
    auto &bindings = owned_view.scratch_shadow_bindings;
    bindings.clear();
    auto &groups = owned_view.scratch_shadow_groups;
    auto &casters = owned_view.scratch_shadow_caster_rows;
    auto &receivers = owned_view.scratch_shadow_receivers;
    auto &dynamic_surface_receivers = owned_view.scratch_shadow_surface_receivers;
    auto &reads = owned_view.scratch_shadow_reads;
    groups.clear(); casters.clear(); receivers.clear();
    dynamic_surface_receivers.clear(); reads.clear();
    shadows.csm_required = primary_sun.has_value();
    if ((primary_sun && owned_view.virtual_shadows.AllocatedBytes() != 0) || owned_view.local_shadows.AllocatedBytes() != 0)
    {
        const auto caster_preparation_epoch = BeginShadowCasterPreparation(
            owned_view.scratch_shadow_casters, owned_view.shadow_caster_preparation_epoch);
        shadows.current_casters = std::move(owned_view.scratch_shadow_casters);
        const auto static_caster_generation = renderer.static_gpu_scene ? renderer.static_gpu_scene->instance_generation : 0u;
        ShadowGroupTable shadow_groups{.groups = groups, .bindings = bindings};
        for (auto &indices : shadow_groups.indices) indices.fill(UINT32_MAX);
        shadows.current_casters.reserve(frame.dynamic_draw_refs_scratch.size());
        casters.reserve(frame.dynamic_draw_refs_scratch.size());
        if (owned_view.volumetrics.AllocatedBytes() != 0)
        {
            DirectX::XMFLOAT3 minimum{FLT_MAX, FLT_MAX, FLT_MAX}, maximum{-FLT_MAX, -FLT_MAX, -FLT_MAX};
            const auto inverse = DirectX::XMLoadFloat4x4(&camera.relative_inverse_view_projection);
            for (const float z : {0.0f, 1.0f})
                for (const float y : {-1.0f, 1.0f})
                    for (const float x : {-1.0f, 1.0f})
                    {
                        DirectX::XMFLOAT3 corner;
                        DirectX::XMStoreFloat3(&corner, DirectX::XMVector3TransformCoord(
                            DirectX::XMVectorSet(x, y, z, 1), inverse));
                        corner.x += camera.position.x; corner.y += camera.position.y; corner.z += camera.position.z;
                        minimum.x = std::min(minimum.x, corner.x); minimum.y = std::min(minimum.y, corner.y); minimum.z = std::min(minimum.z, corner.z);
                        maximum.x = std::max(maximum.x, corner.x); maximum.y = std::max(maximum.y, corner.y); maximum.z = std::max(maximum.z, corner.z);
                    }
            receivers.push_back(VirtualShadowReceiver::WorldQuery(minimum, maximum));
            if (setup.volumetric_data)
                receivers.insert(receivers.end(), setup.volumetric_data->receiver_bounds.begin(), setup.volumetric_data->receiver_bounds.end());
        }
        const auto previous_static_batch=owned_view.static_shadow_casters;
        const auto environment_surface_bounds = MergeEnvironmentSurfaceBounds(renderer.environment_meshes);
        auto signature = MakeStaticShadowSignature({
            .scene = static_scene, .generation = static_caster_generation,
            .receiver_hlod_scene = scene.hlod_instances.empty() ? nullptr : renderer.hlod_runtime->scene,
            .density = static_draws.foliage_density, .wind_radius = grass_contact.visibility_radius,
            .mesh_shader = renderer.mesh_shader_enabled,
            .environment_ranges = static_draws.ranges, .ground_range = static_draws.ground_range,
            .pages = bucket_pages, .static_passes = geometry.static_passes, .ground_pass = geometry.ground_passes[1],
            .procedural = renderer.procedural_geometry, .environment_bounds = environment_surface_bounds});
        const bool static_same_members=!history.new_session && previous_static_batch &&
            previous_static_batch->source==signature.source && previous_static_batch->generation==signature.generation &&
            previous_static_batch->density==signature.density;
        const bool static_same_receiver_bounds=static_same_members &&
            previous_static_batch->wind_radius==signature.wind_radius &&
            previous_static_batch->receiver_bounds==signature.receiver_bounds &&
            previous_static_batch->receiver_hlod_scene==signature.receiver_hlod_scene;
        const bool static_same_bounds=static_same_receiver_bounds &&
            previous_static_batch->caster_spheres==signature.caster_spheres;
        const bool static_warm=static_same_bounds &&
            previous_static_batch->mesh_shader==signature.mesh_shader &&
            previous_static_batch->geometry==signature.geometry &&
            previous_static_batch->passes==signature.passes;
        const bool static_rebind=static_same_members && !static_warm;
        if(static_warm) static_shadow_batch=previous_static_batch;
        else if (static_rebind)
        {
#if defined(HS_DEVELOPMENT_TOOLS)
            shadows.binding_rebind_pending = true;
#endif
            static_shadow_batch=std::make_shared<StaticShadowCasterBatch>(*previous_static_batch);
            static_shadow_batch->mesh_shader=signature.mesh_shader;
            static_shadow_batch->geometry=signature.geometry;
            static_shadow_batch->caster_spheres=signature.caster_spheres;
            static_shadow_batch->receiver_bounds=signature.receiver_bounds;
            static_shadow_batch->receiver_hlod_scene=signature.receiver_hlod_scene;
            static_shadow_batch->wind_radius=signature.wind_radius;
            static_shadow_batch->passes=signature.passes;
            static_shadow_batch->bindings.clear();
            static_shadow_batch->settled=false;
            if(owned_view.static_shadow_caster_revision>UINT64_MAX-2) throw std::runtime_error("Static shadow caster revision exhausted");
            static_shadow_batch->revision=++owned_view.static_shadow_caster_revision;
        }
        else
        {
#if defined(HS_DEVELOPMENT_TOOLS)
            shadows.membership_build_pending = true;
#endif
            static_shadow_batch=std::make_shared<StaticShadowCasterBatch>(std::move(signature));
            if(owned_view.static_shadow_caster_revision>UINT64_MAX-2) throw std::runtime_error("Static shadow caster revision exhausted");
            static_shadow_batch->revision=++owned_view.static_shadow_caster_revision;
        }
        const bool vsm_use_mesh = renderer.config.geometry_frontend == GeometryFrontend::MeshShader;
        std::array<ShadowGroupTemplate, kGpuVisibilityBucketCount + 1> shadow_group_templates{};
        for (std::size_t bucket = 0; bucket < kGpuVisibilityBucketCount; ++bucket)
            if (const auto *page = bucket_pages[bucket])
            {
                auto *pipeline = bucket < kEnvironmentVisibilityBucketCount
                    ? EnvironmentPipeline(setup, bucket, true) : renderer.hero_shadow_pipeline.Get();
                shadow_group_templates[bucket] = {pipeline,
                    vsm_use_mesh && renderer.GeometryUsesMesh(pipeline, *page, 1)
                        ? VirtualShadowFrontend::Mesh : VirtualShadowFrontend::Indexed};
            }
        shadow_group_templates.back() = {renderer.shadow_pipeline.Get(),
            vsm_use_mesh && renderer.GeometryUsesMesh(renderer.shadow_pipeline.Get(), renderer.procedural_geometry, 1)
                ? VirtualShadowFrontend::Mesh : VirtualShadowFrontend::Indexed};
        const ShadowCasterGeometryInputs caster_geometry{
            .pages = bucket_pages, .group_templates = shadow_group_templates,
            .static_passes = geometry.static_passes, .dynamic_passes = geometry.dynamic_passes,
            .ground_pass = geometry.ground_passes[1], .dynamic_terrain_pass = geometry.dynamic_terrain_passes[1],
            .procedural_pass = geometry.procedural_passes[1], .procedural = renderer.procedural_geometry,
            .item_passes = geometry.item_passes, .items = renderer.item_geometry,
            .material_parameter_bases = renderer.material_parameter_bases};
        const ShadowSurfaceInputs shadow_surfaces{
            .environment_bounds = environment_surface_bounds, .material_domains = renderer.geometry_material_domains,
            .archer_palettes = instances.archer_palettes, .prepared_archer_palettes = renderer.prepared_archer_palettes,
            .archer_bounds = renderer.archer_geometry.metadata.bounds, .archer_bone_count = renderer.archer_bone_count,
            .monster_assets = renderer.monster_assets, .dynamic_skin = frame.dynamic_skin_scratch,
            .ordered_monster_lods = prepared_scene.ordered_lods,
            .projectile_bounds = renderer.gel_projectile_geometry.metadata.bounds,
            .procedural_bounds = renderer.procedural_geometry.metadata.bounds, .items = renderer.item_geometry,
            .wind_radius = grass_contact.visibility_radius};
        const auto static_instances = static_scene ? std::span<const RenderInstance>(static_scene->instances)
            : std::span<const RenderInstance>{};
        const auto static_leaf_refs = std::span<const GpuStaticDrawRef>(static_draws.refs).first(static_draws.leaf_count);
        const StaticShadowSurfaceInputs static_surfaces{
            .surfaces = shadow_surfaces, .instances = static_instances, .leaf_refs = static_leaf_refs,
            .hlod_instances = scene.hlod_instances,
            .hlod_proxies = scene.hlod_instances.empty() ? nullptr : &renderer.hlod_runtime->scene->Value().proxies};
        auto &removed_static_casters = owned_view.scratch_removed_static_casters;
        removed_static_casters.clear();
        if(static_warm)
        {
            for(const auto &binding:static_shadow_batch->bindings)
            {
                groups.push_back({binding.key,binding.frontend,binding.page->index_count,0,0,
                    binding.page->meshlet_count});
                bindings.push_back({binding.page,binding.pipeline,binding.material,true,binding.source_material});
            }
        }
        else if (static_rebind)
        {
            if (!static_same_receiver_bounds)
                if (auto prepared = CollectStaticShadowSurfaces(static_surfaces, *static_shadow_batch); !prepared) return prepared;
            if (auto rebound = RebindStaticShadowCasters({.geometry = caster_geometry, .instances = static_instances,
                    .refs = static_draws.refs, .previous = *previous_static_batch,
                    .wind_radius = grass_contact.visibility_radius},
                    static_draws.shadow_bases, shadow_groups, *static_shadow_batch); !rebound) return rebound;
        }
        else
        {
            if (auto prepared = CollectStaticShadowSurfaces(static_surfaces, *static_shadow_batch); !prepared) return prepared;
            if (auto collected = CollectStaticShadowCasters({.geometry = caster_geometry, .instances = static_instances,
                    .leaf_refs = static_leaf_refs, .keys = static_draws.shadow_keys,
                    .previous = history.new_session ? nullptr : previous_static_batch.get(),
                    .wind_radius = grass_contact.visibility_radius},
                    static_draws.shadow_bases, shadow_groups, *static_shadow_batch, removed_static_casters); !collected)
                return collected;
        }
        if (!static_warm)
        {
            for (std::size_t i = 0; i < bindings.size(); ++i)
                static_shadow_batch->bindings.push_back({bindings[i].page, bindings[i].pipeline, bindings[i].material,
                    groups[i].frontend, groups[i].binding_key, bindings[i].source_material});
            auto &sway_casters = static_shadow_batch->sway_casters;
            sway_casters.clear();
            for (std::size_t index = 0; index < static_shadow_batch->records.size(); ++index)
                if (const auto &record = static_shadow_batch->records[index]; record.wind)
                    sway_casters.push_back({record.current_bounds.x, record.current_bounds.z,
                        static_cast<std::uint32_t>(index), record.grass});
            std::ranges::sort(sway_casters, {}, &ShadowSwayCaster::x);
        }
        {
            DirectX::XMFLOAT3 center{};
            DirectX::XMStoreFloat3(&center, camera.target);
            const float cover_radius = shadow_distance * kShadowCascadeExtentRatios[0] * 0.375f;
            const float grass_radius = std::min(cover_radius, 3.75f);
            const auto &last = owned_view.shadow_sway;
            const float mx = center.x - last.x, mz = center.z - last.y;
            const bool moved = mx * mx + mz * mz >= 1.0f || last.z != cover_radius || last.w != grass_radius;
            virtual_shadow_inputs.sway = moved ? DirectX::XMFLOAT4{center.x, center.z, cover_radius, grass_radius} : last;
            if (moved || !static_warm)
            {
                PrepareShadowSway(static_shadow_batch->sway_casters, last, virtual_shadow_inputs.sway,
                    owned_view.swaying_casters, owned_view.scratch_sway_changes);
                virtual_shadow_inputs.sway_changed = owned_view.scratch_sway_changes;
            }
            virtual_shadow_inputs.swaying = owned_view.swaying_casters;
        }
        receivers.insert(receivers.end(), static_shadow_batch->receivers.begin(), static_shadow_batch->receivers.end());
        shadows.opacity_materials |= static_shadow_batch->opacity_materials;
        dynamic_surface_receivers.reserve(frame.dynamic_draw_refs_scratch.size());
        if (auto collected = CollectDynamicShadowCasters({.geometry = caster_geometry, .surfaces = shadow_surfaces,
                .instances = render_instances, .refs = frame.dynamic_draw_refs_scratch, .scene_instances = persistent_instances,
                .scene_slots = renderer.dynamic_scene_slots, .previous = owned_view.previous_shadow_casters,
                .preparation_epoch = caster_preparation_epoch, .new_session = history.new_session},
                shadow_groups, {.current = shadows.current_casters, .casters = casters,
                .surface_receivers = dynamic_surface_receivers, .receivers = receivers,
                .opacity_materials = shadows.opacity_materials}); !collected)
            return collected;
        casters.insert(casters.end(), removed_static_casters.begin(), removed_static_casters.end());
        virtual_shadow_inputs.view_id = view_input.id;
        virtual_shadow_inputs.surface_receivers={static_shadow_batch->surface_receivers,dynamic_surface_receivers,
            static_shadow_batch->surface_aggregate?std::span<const ShadowSurfaceReceiver>(&*static_shadow_batch->surface_aggregate,1):
                std::span<const ShadowSurfaceReceiver>{}};
        if (primary_sun) virtual_shadow_inputs.light = *primary_sun;
        virtual_shadow_inputs.view_origin = camera.position;
        virtual_shadow_inputs.inverse_view_projection = camera.relative_inverse_view_projection;
        virtual_shadow_inputs.coverage_extents = VirtualShadowClipmapExtents(shadow_distance, far_plane);
        virtual_shadow_inputs.depth_span = virtual_shadow_inputs.coverage_extents.back() * 2;
        virtual_shadow_inputs.render_active = owned_view.state.render_active;
        virtual_shadow_inputs.frame_slot = frame_slot;
        virtual_shadow_inputs.rendered_frame_id = owned_view.frame_number;
        virtual_shadow_inputs.completed = renderer.graph_queue_executor.Completed();
        virtual_shadow_inputs.casters = ShadowCasterRange{static_shadow_batch->records,casters};
        virtual_shadow_inputs.stable_caster_revision=StableCasterRevision{static_shadow_batch->revision};
        virtual_shadow_inputs.stable_draw_group_count=static_cast<std::uint32_t>(static_shadow_batch->bindings.size());
        virtual_shadow_inputs.receivers = receivers; virtual_shadow_inputs.draw_groups = groups;
        if (primary_sun && owned_view.virtual_shadows.AllocatedBytes() != 0)
        {
            if (auto prepared = owned_view.virtual_shadows.PrepareFrame(virtual_shadow_inputs, shadows.virtual_plan); !prepared) return prepared;
            shadows.csm_required = false;
        }
    }
    return Result::Success();
}

void PrepareCascadeConstants(const FrameSetup &setup, const FrameLights &lights, const FrameCamera &camera,
    FrameConstants &constants)
{
    auto &renderer = setup.renderer;
    const auto shadow_distance = renderer.config.shadow_distance_m;
    const auto base_shadow = CsmShadowResolution(renderer.config.shadow_resolution);
    constants.shadow_atlas_texel_size = {1.0f / float(base_shadow * 2u), 1.0f / float(base_shadow * 2u), float(base_shadow * 2u), float(renderer.QualityProfileFor(renderer.config.shadow_quality).shadow_filter_samples)};
    DirectX::XMFLOAT3 local_target;
    DirectX::XMStoreFloat3(&local_target,camera.target);
    CascadedShadowViewFacts facts;
    (void)PrepareCascadedShadowViewFacts({lights.sun.direction.x,lights.sun.direction.y,lights.sun.direction.z},
        local_target,shadow_distance,base_shadow,facts);
    for (std::size_t cascade = 0; cascade < 3; ++cascade)
    {
        constants.shadow_view_projection[cascade]=facts.projections[cascade];
        constants.shadow_atlas_scale_offset[cascade] = {0.5f, 0.5f, cascade == 1 ? 0.5f : 0.0f, cascade == 2 ? 0.5f : 0.0f};
    }
}

Result PrepareLocalShadows(const FrameSetup &setup, const FrameLights &lights, const FrameHistory &history,
    const FrameCamera &camera, FrameShadows &shadows)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto frame_slot = setup.frame_slot;
    auto &static_shadow_batch = shadows.static_batch;
    auto &bindings = owned_view.scratch_shadow_bindings;
    auto &groups = owned_view.scratch_shadow_groups;
    auto &casters = owned_view.scratch_shadow_caster_rows;
    LocalShadowInputs local_shadow_input;
    if (!static_shadow_batch)
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Local shadows have no prepared caster batch.");
    local_shadow_input.lights = lights.scene;
    local_shadow_input.camera_position = camera.position;
    local_shadow_input.rendered_frame_id = owned_view.frame_number;
    local_shadow_input.opacity_owner = renderer.resident_generation_lease;
    const bool has_local_shadow_request = std::ranges::any_of(lights.scene, [](const auto &light) {
        return light.type != LightType::Directional && (light.shadow_flags & kLightShadowRequested) != 0;
    });
    if (has_local_shadow_request)
    {
        for (const auto &texture : renderer.shadow_opacity_textures)
        {
            if ((texture.materials & shadows.opacity_materials).none()) continue;
            const auto opacity_view = renderer.texture_streaming.View(texture.id);
            local_shadow_input.opacity_bindings.push_back({opacity_view.resource, opacity_view.revision, texture.id.value,
                opacity_view.first_mip, opacity_view.resident_min_mip});
        }
        local_shadow_input.temporal_opacity_groups.reserve(bindings.size());
        for (const auto &binding : bindings)
        {
            const auto material = binding.source_material;
            local_shadow_input.temporal_opacity_groups.push_back(static_cast<std::uint8_t>(
                material >= renderer.environment_material_variants.size() ||
                renderer.environment_material_variants[material] == render_data::EnvironmentMaterialVariant::MaskedTwoSided));
        }
    }
    local_shadow_input.frame_slot = frame_slot;
    local_shadow_input.completed = renderer.graph_queue_executor.Completed();
    local_shadow_input.reset_cache = history.new_session;
    local_shadow_input.casters = ShadowCasterRange{static_shadow_batch->records, casters};
    local_shadow_input.stable_caster_snapshot = {static_shadow_batch, StableCasterRevision{static_shadow_batch->revision}};
    local_shadow_input.stable_draw_group_count = static_cast<std::uint32_t>(static_shadow_batch->bindings.size());
    local_shadow_input.draw_groups = groups;
    if (auto prepared = owned_view.local_shadows.PrepareFrameRecordData(
            std::move(local_shadow_input), shadows.local_plan); !prepared) return prepared;
    return Result::Success();
}

Result AddShadowMapPasses(const FrameSetup &setup, const FrameLights &lights, const FrameScene &scene,
    const FrameInstances &instances, const FrameUploadLayout &frame_upload, const FrameDescriptors &descriptors,
    FrameShadows &shadows, FrameResources &resources, const FrameVersions &versions,
    PendingFrameEffects &pending_effects)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto &view_bindings = descriptors.bindings;
    const auto &view_heaps = descriptors.heaps;
    auto &imports = resources.imports;
    auto &virtual_shadow_outputs = shadows.virtual_outputs;
    auto &local_shadow_outputs = shadows.local_outputs;
    auto &virtual_shadow_inputs = shadows.virtual_inputs;
    const auto &primary_sun = lights.primary_sun;
    auto &reads = owned_view.scratch_shadow_reads;
    auto &bindings = owned_view.scratch_shadow_bindings;
    if ((primary_sun && owned_view.virtual_shadows.AllocatedBytes() != 0) || owned_view.local_shadows.AllocatedBytes() != 0)
    {
        reads.push_back({versions.geometry_records, Access::ShaderRead});
        reads.push_back({versions.dynamic_instances, Access::ShaderRead});
        reads.push_back({versions.material_parameters, Access::ShaderRead});
        reads.push_back({versions.mesh_material_bindings, Access::ShaderRead});
        reads.push_back({renderer.graph.Version(imports.Buffer(frame.upload, Access::ShaderRead, "ShadowFrameInputs")), Access::ShaderRead});
        if (resources.static_instances) reads.push_back({versions.static_instances, Access::ShaderRead});
        if (resources.static_refs) reads.push_back({versions.static_refs, Access::ShaderRead});
        if (instances.skinned) reads.push_back({versions.skin_cache, Access::ShaderRead});
        reads.push_back({versions.contact_map, Access::ShaderRead});
        for (const auto &entry : resources.geometry_pages)
        {
            reads.push_back({entry.version, Access::VertexShaderRead});
        }
        virtual_shadow_inputs.declare_material_sampling = [&scene, &resources](PassBuilder &pass) {
            DeclareMaterialSampling(pass, resources.material_sampling, scene.masked_materials, MaterialSampling::Opacity);
        };
        virtual_shadow_inputs.depth = versions.depth;
        virtual_shadow_inputs.native_reads = reads;
        const auto draw_shadows = [&renderer, &view_bindings, &bindings, &instances, &frame_upload, &descriptors](RenderPassContext &context, const auto &outputs,
                std::span<const VirtualShadowDrawBatch> batches) -> Result {
            if (batches.empty()) return Result::Success();
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            BindGraphicsRoots(list, view_bindings);
            list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ID3D12Resource *mesh_counts{};
            if constexpr (requires { outputs.counts_resource; })
                mesh_counts = outputs.counts_resource;
            BindSceneDeformationRoots(list, view_bindings, true, false);
            int bound_scene = -1;
            ID3D12PipelineState *bound_pipeline{};
            const GeometryPageGpu *bound_page{};
            for (const auto &batch : batches)
            {
                const auto &binding = bindings[batch.group_index];
                if (static_cast<int>(binding.immutable) != bound_scene)
                {
                    list->SetGraphicsRootShaderResourceView(12, binding.immutable
                        ? renderer.static_gpu_scene->instances.resource->GetGPUVirtualAddress() : instances.scene_address);
                    list->SetGraphicsRootShaderResourceView(14, binding.immutable
                        ? descriptors.static_ref_resource->GetGPUVirtualAddress()
                        : descriptors.upload_address + frame_upload.dynamic_ref_data_offset);
                    bound_scene = static_cast<int>(binding.immutable);
                }
                list->SetGraphicsRoot32BitConstant(6, binding.material, 1);
                const bool mesh = batch.group.frontend == VirtualShadowFrontend::Mesh;
                const auto &pipelines = batch.level_draw
                    ? (mesh ? renderer.virtual_shadow_level_mesh_pipelines : renderer.virtual_shadow_level_indexed_pipelines)
                    : (mesh ? renderer.virtual_shadow_mesh_pipelines : renderer.virtual_shadow_indexed_pipelines);
                const auto pipeline = pipelines.find(binding.pipeline);
                if (pipeline == pipelines.end()) return Result::Failure(ErrorCode::InvalidState,
                    "hs_renderer_d3d12", "Virtual draw has no zero-bias native shadow pipeline.");
                if (pipeline->second.Get() != bound_pipeline)
                {
                    bound_pipeline = pipeline->second.Get();
                    list->SetPipelineState(bound_pipeline);
                }
                if (!mesh && binding.page != bound_page)
                {
                    bound_page = binding.page;
                    list->IASetVertexBuffers(0, 1, &binding.page->vertex_view);
                    list->IASetIndexBuffer(&binding.page->index_view);
                }
                auto *count_buffer = mesh ? mesh_counts : nullptr;
                list->ExecuteIndirect(mesh
                    ? renderer.cluster_mesh_signature.Get() : renderer.indexed_geometry_signature.Get(), batch.maximum_commands,
                    mesh ? outputs.mesh_arguments : outputs.indexed_arguments,
                    batch.argument_offset, count_buffer, count_buffer ? batch.count_offset : 0);
            }
            return Result::Success();
        };
        virtual_shadow_inputs.draw = draw_shadows;
        if (primary_sun && owned_view.virtual_shadows.AllocatedBytes() != 0)
        {
            pending_effects.shadows = true;
            const auto registered_virtual_shadows = owned_view.virtual_shadows.Register(renderer.graph, virtual_shadow_inputs, shadows.virtual_plan,
                    virtual_shadow_outputs);
            if (!registered_virtual_shadows) return registered_virtual_shadows;
            auto destination = FrameCpuDescriptor(view_heaps, kVirtualShadowDescriptorOffset);
            for (const auto srv : virtual_shadow_outputs.srvs)
            {
                renderer.device->CopyDescriptorsSimple(1, destination, srv, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
                destination.ptr += renderer.srv_stride;
            }
        }
        if (owned_view.local_shadows.AllocatedBytes() != 0)
        {
            LocalShadowGraphInputs local_shadow_input;
            local_shadow_input.declare_material_sampling = virtual_shadow_inputs.declare_material_sampling;
            local_shadow_input.native_reads = reads;
            local_shadow_input.draw = draw_shadows;
            pending_effects.local_shadows = true;
            const auto registered_local_shadows = owned_view.local_shadows.Register(renderer.graph, local_shadow_input, shadows.local_plan,
                    local_shadow_outputs);
            if (!registered_local_shadows) return registered_local_shadows;
            auto destination = FrameCpuDescriptor(view_heaps, kLocalShadowDescriptorOffset);
            for (const auto srv : local_shadow_outputs.srvs)
            {
                renderer.device->CopyDescriptorsSimple(1, destination, srv, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
                destination.ptr += renderer.srv_stride;
            }
        }
    }
    return Result::Success();
}

Result AddCascadedShadowPass(const FrameSetup &setup, FrameTimings &timings, const FrameScene &scene,
    const FrameInstances &instances, const FrameGeometry &geometry, const FrameUploadLayout &frame_upload,
    FrameDescriptors &descriptors, const FrameShadows &shadows, FrameResources &resources, FrameVersions &versions)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto frame_slot = setup.frame_slot;
    const auto &view_bindings = descriptors.bindings;
    const auto &view_heaps = descriptors.heaps;
    auto &imports = resources.imports;
    const SceneDraw scene_draw{setup, scene, instances, geometry, frame_upload, descriptors};
    auto &hlod_graph = geometry.hlod_graph;
    auto &cluster_graph = geometry.cluster_graph;
    if (shadows.csm_required)
    {
        const auto shadow_initial = renderer.enhanced && owned_view.shadow_atlas.graph_access == Access::Undefined
            ? Access::Common : owned_view.TransientImportAccess(Access::DepthWrite);
        const auto shadow = imports.Texture(owned_view.shadow_atlas, shadow_initial, "Shadow");
        versions.shadow = renderer.graph.Version(shadow);
        auto shadow_pass = renderer.graph.AddPass(2, kRenderPassNames[2],
            QueueHint::Direct);
        DeclareMaterialSampling(shadow_pass, resources.material_sampling, scene.masked_materials,
            MaterialSampling::Opacity);
        DeclareGeometryPageReads(shadow_pass, resources.geometry_pages);
        renderer.ReadClusterFrame(shadow_pass, cluster_graph, true);
        renderer.ReadHlodFrame(shadow_pass, hlod_graph, true);
        DeclareCascadedShadowSceneReads(shadow_pass, {.geometry_records = versions.geometry_records,
            .material_parameters = versions.material_parameters, .hero_bindings = versions.mesh_material_bindings,
            .dynamic_instances = versions.dynamic_instances, .skin_cache = versions.skin_cache,
            .contact_map = versions.contact_map, .static_instances = versions.static_instances,
            .static_refs = versions.static_refs, .static_visible_refs = versions.static_visible_refs,
            .static_draw_args = versions.static_draw_args, .dynamic_visible_refs = versions.dynamic_visible_refs,
            .dynamic_draw_args = versions.dynamic_draw_args, .skinned_instances = instances.skinned,
            .static_instances_buffer = static_cast<bool>(resources.static_instances),
            .static_refs_buffer = static_cast<bool>(resources.static_refs)});
        versions.shadow = shadow_pass.Write(versions.shadow, Access::DepthWrite);
        shadow_pass.SetExecuteChecked([&renderer, frame_slot, &view_bindings, scene_draw, &descriptors](RenderPassContext &context) -> Result {
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            BindGraphics(list, view_bindings);
            BindSceneRoots(scene_draw, list, true, false);
            const auto shadow_size =
                static_cast<float>(CsmShadowResolution(renderer.config.shadow_resolution));
            list->SetPipelineState(renderer.shadow_pipeline.Get());
            list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            auto handle = descriptors.dsv;
            handle.ptr += renderer.dsv_stride;
            list->OMSetRenderTargets(0, nullptr, FALSE, &handle);
            list->ClearDepthStencilView(handle, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);
            for (std::uint32_t cascade = 0; cascade < 3; ++cascade)
            {
                const UINT tile = static_cast<UINT>(shadow_size);
                const UINT x = cascade == 1 ? tile : 0u;
                const UINT y = cascade == 2 ? tile : 0u;
                const D3D12_VIEWPORT tile_view{static_cast<float>(x), static_cast<float>(y), static_cast<float>(tile), static_cast<float>(tile), 0, 1};
                const D3D12_RECT tile_rect{static_cast<LONG>(x), static_cast<LONG>(y), static_cast<LONG>(x + tile), static_cast<LONG>(y + tile)};
                list->RSSetViewports(1, &tile_view );
                list->RSSetScissorRects(1, &tile_rect);
                list->SetGraphicsRoot32BitConstant(6, cascade, 0);
                DrawSceneInstances(scene_draw, list, true, cascade);
                if (auto drawn = renderer.DrawClusterGeometry(list, frame_slot, cascade + 1); !drawn)
                    return drawn;
                if (auto drawn = renderer.DrawHlodGeometry(list, frame_slot, cascade + 1); !drawn) return drawn;
            }
            list->RSSetViewports(1, &descriptors.viewport);
            list->RSSetScissorRects(1, &descriptors.scissor);
            return Result::Success();
        });
    }
    for (const auto offset : {0u,kToneMapInputDescriptorOffset,kFxaaInputDescriptorOffset})
        WriteTextureDescriptor(view_heaps, offset + 3u, shadows.csm_required ? owned_view.shadow_atlas.resource.Get() : nullptr,
            DXGI_FORMAT_R32_FLOAT);
    timings.cpu.graph_shadows_us = timings.clock.Lap(timings.graph_lap);
    return Result::Success();
}
}
