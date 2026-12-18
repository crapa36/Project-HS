#include "renderer_frame_shadows.hpp"

#include "renderer_caster_storage.hpp"
#include "renderer_frame_scene.hpp"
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
    // This existing forward-only draw has no material-table geometry bucket.
    return source.mesh == RenderMesh::EnemyProjectile;
}

// Camera shadow queries originate at raster surfaces, independently of
// shadow-caster eligibility.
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
    if(proxy_bounds) merge_local(*proxy_bounds); // HLOD pages contain baked world-space vertices.
    else if(environment)
    {
        const auto &box=inputs.environment_bounds[render_data::EnvironmentGeometryOrdinal(source.mesh, source.environment_variant)];
        for(unsigned axis=0;axis<3;++axis) { lo[axis]=box[axis];hi[axis]=box[axis+3]; }
    }
    else if(source.mesh==RenderMesh::Archer)
    {
        // The exact prepared palette is the SkinCache input. Every
        // nonnegative weighted matrix result is inside this bone/AABB
        // envelope; the source codec admits weight sums 1 +/- .001.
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
        merge_local(source.mesh==RenderMesh::EnemyProjectile?inputs.projectile_bounds:inputs.procedural_bounds);
        if(source.mesh==RenderMesh::Area||source.mesh==RenderMesh::Ground) { lo[1]*=.1;hi[1]*=.1; }
        else if(source.mesh==RenderMesh::DirtPatch) { lo[1]*=.035;hi[1]*=.035; }
        else if(source.mesh==RenderMesh::PlayerProjectile) { lo[1]*=.55;hi[1]*=.55; }
        else if(source.mesh==RenderMesh::Pickup)
        {
            const double extent=std::max(std::abs(lo[0]),std::abs(hi[0]))+std::max(std::abs(lo[1]),std::abs(hi[1]));
            lo[0]=lo[1]=-extent;hi[0]=hi[1]=extent;
        }
        // Other placeholder operations only shrink the source box.
    }
    const double wind=render_data::HasEnvironmentWind(source.mesh,source.environment_variant)?inputs.wind_radius:0;
    const auto receiver=TransformShadowSurfaceBounds(lo,hi,{scale.x,scale.y,scale.z},
        {center.x,center.y,center.z},yaw,wind);
    if(!receiver)
        return Result::Failure(ErrorCode::InvalidState,"hs_renderer_d3d12","Camera shadow receiver bounds are unbounded.");
    destination.push_back(*receiver);
    // Translucent surfaces do not appear in opaque-depth page feedback.
    if (HasTranslucentSurface(inputs.material_domains, source))
        forward_receivers.push_back({
            {receiver->minimum.x, receiver->minimum.y, receiver->minimum.z, 0},
            {receiver->maximum.x, receiver->maximum.y, receiver->maximum.z, 1}});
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
    geometry.ordinal = geometry.environment ? render_data::EnvironmentGeometryMaterialOrdinal(geometry.bucket / 3)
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
    const auto binding_slot = ShadowCasterGroupSelector(geometry.bucket, kGpuVisibilityBucketCount, geometry.terrain);
    return ResolveShadowCasterGroup(table.indices[immutable ? 1u : 0u][binding_slot], table.groups, binding_key, [&] {
        // The pipeline belongs to the draw group, not each static instance.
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
} // namespace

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
        const auto shape = geometry.environment ? geometry.bucket / 3 : StaticShadowCasterBatch::kGeometryCount - 1;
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
    // Unique current keys matching every previous key prove that no caster was removed.
    if (inputs.new_session || matched_previous == inputs.previous.size()) return Result::Success();
    std::vector<const ShadowCasterMap::value_type *> removed;
    removed.reserve(inputs.previous.size() - matched_previous);
    for (const auto &entry : inputs.previous)
        if (!outputs.current.contains(entry.first)) removed.push_back(&entry);
    // Keep the former ordered-map order when removed casters invalidate cached pages.
    std::ranges::sort(removed, {}, [](const auto *entry) { return entry->first; });
    for (const auto *entry : removed)
    {
        auto &caster = outputs.casters.emplace_back(entry->second.caster);
        AdvanceShadowCasterHistory(caster);
        caster.present = false;
    }
    return Result::Success();
}
} // namespace hs
