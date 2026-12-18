#include "renderer_local_shadow_storage.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>
#include <tuple>
#include <utility>

namespace hs
{
namespace
{
using local_shadow_detail::ChangedCaster;
using local_shadow_detail::Failure;
using local_shadow_detail::IndexedCommand;
using local_shadow_detail::MeshCommand;
using local_shadow_detail::RankedLight;
using local_shadow_detail::SelectedLight;

bool Sphere(DirectX::XMFLOAT4 p)
{return std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z)&&std::isfinite(p.w)&&p.w>=0.0f;}
bool StaticCaster(const VirtualShadowCaster &c,bool previous=false)
{return previous?c.previous_present&&c.previous_immutable_source&&!c.previous_skin:
    c.present&&c.immutable_source&&!c.skin;}
bool SameShadowProjection(const LightView &a,const LightView &b)
{
    return a.type==b.type&&
        a.position.x==b.position.x&&a.position.y==b.position.y&&a.position.z==b.position.z&&a.range==b.range&&
        (a.type!=LightType::Spot||(a.direction.x==b.direction.x&&a.direction.y==b.direction.y&&
            a.direction.z==b.direction.z&&a.outer_cone_radians==b.outer_cone_radians));
}
UINT FaceCount(const LightView &light)
{return light.type==LightType::Spot?1u:6u;}
bool Supported(const LightView &light)
{
    const auto &p=light.position;const auto &d=light.direction;
    const bool spot=light.type==LightType::Spot;
    if((!spot&&light.type!=LightType::Point)||!light.stable_id||!light.generation||!light.revision||
        !std::isfinite(p.x)||!std::isfinite(p.y)||!std::isfinite(p.z)||!std::isfinite(light.range)||light.range<=0.02f||
        !std::isfinite(light.quantity)||light.quantity<0||!std::isfinite(light.color.x)||light.color.x<0||
        !std::isfinite(light.color.y)||light.color.y<0||!std::isfinite(light.color.z)||light.color.z<0||
        (light.unit!=LightUnit::Lumen&&
         !(light.type==LightType::Point&&light.unit==LightUnit::RadiantIntensity)))return false;
    if(spot&&(!std::isfinite(d.x)||!std::isfinite(d.y)||!std::isfinite(d.z)||
        !(std::hypot(double(d.x),double(d.y),double(d.z))>0)))return false;
    if(spot&&(!std::isfinite(light.inner_cone_radians)||!std::isfinite(light.outer_cone_radians)||
        light.inner_cone_radians<0||light.inner_cone_radians>=light.outer_cone_radians||
        light.outer_cone_radians>=DirectX::XM_PIDIV2))return false;
    if(!std::isfinite(light.emitter_radius)||light.emitter_radius<0)return false;
    const double influence=double(light.range);
    return std::isfinite(influence)&&influence*influence<=std::numeric_limits<float>::max();
}
double Priority(const LightView &light,DirectX::XMFLOAT3 camera)
{
    const double x=double(light.position.x)-camera.x,y=double(light.position.y)-camera.y,z=double(light.position.z)-camera.z;
    const double distance2=x*x+y*y+z*z;
    const double luminance=std::max(0.0,double(light.color.x)*0.2126+double(light.color.y)*0.7152+double(light.color.z)*0.0722);
    const double flux=light.unit==LightUnit::RadiantIntensity?double(light.quantity)*kRgbReferenceLumensPerWatt*4.0*std::numbers::pi_v<double>:
        double(light.quantity);
    const double importance=flux*luminance,bound=light.emitter_radius,influence=double(light.range);
    const double contribution=std::min(1.0,influence*influence/std::max(distance2,0.0001));
    return importance*contribution/std::max(distance2,bound*bound+0.01);
}
struct ClipPlane
{
    float x,y,z,w,normal_length;
};
using FacePlanes=std::array<ClipPlane,6>;

FacePlanes ShadowFacePlanes(const DirectX::XMFLOAT4X4 &matrix,float guard)
{
    // Row-vector clip planes are matrix columns. Only XY expands into the atlas guard.
    const auto plane=[&](int axis,float sign,float w)
    {
        const auto coefficient=[&](int row){return sign*matrix.m[row][axis]+w*matrix.m[row][3];};
        const float x=coefficient(0),y=coefficient(1),z=coefficient(2);
        return ClipPlane{x,y,z,coefficient(3),std::sqrt(x*x+y*y+z*z)};
    };
    return {plane(0,1,guard),plane(0,-1,guard),plane(1,1,guard),plane(1,-1,guard),
        plane(2,1,0),plane(2,-1,1)};
}
bool Overlap(const DirectX::XMFLOAT4 &sphere,const FacePlanes &planes)
{
    for(const auto &p:planes)
        if(sphere.x*p.x+sphere.y*p.y+sphere.z*p.z+p.w < -sphere.w*p.normal_length)return false;
    return true;
}
} // namespace

struct LocalShadowFramePlanData
{
    std::shared_ptr<LocalShadowStorage> storage;
    std::shared_ptr<const void> opacity_owner;
    std::vector<LocalShadowOpacityBinding> opacity_bindings;
    std::uint32_t frame_slot{};
    std::uint64_t record_generation{};
    std::vector<LocalShadowStorage::CachedLight> cache;
    LocalShadowStatus status;
    std::vector<LocalShadowLightReference> light_records;
    std::uint32_t record_count{},draw_count{},indexed_count{},mesh_count{};
    bool consumed{};
};
namespace
{
GpuLocalShadowRecord Record(const LocalShadowStorage &s,const LightView &light)
{
    using namespace DirectX;GpuLocalShadowRecord record;
    record.identity={UINT(light.stable_id),UINT(light.stable_id>>32),light.generation,UINT(light.type)};
    record.revision={UINT(light.revision),UINT(light.revision>>32),0,FaceCount(light)};
    record.position_range={light.position.x,light.position.y,light.position.z,light.range};
    const bool spot=light.type==LightType::Spot;
    const double length=spot?std::hypot(double(light.direction.x),double(light.direction.y),double(light.direction.z)):1.0;
    const auto direction=spot?XMVectorSet(float(light.direction.x/length),float(light.direction.y/length),float(light.direction.z/length),0):XMVectorSet(0,0,1,0);
    XMStoreFloat4(&record.direction_cos_outer,direction);record.direction_cos_outer.w=std::cos(light.outer_cone_radians);
    const float near_plane=std::max(0.005f,std::min(0.05f,light.range*0.001f));
    record.parameters={near_plane,s.profile.depth_bias,s.profile.normal_bias_m,float(s.profile.filter_samples)};
    const XMFLOAT3 directions[6]{{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
    const XMFLOAT3 ups[6]{{0,1,0},{0,1,0},{0,0,-1},{0,0,1},{0,1,0},{0,1,0}};
    const float fov=spot?light.outer_cone_radians*2:XM_PIDIV2;
    // Swapping the native near/far arguments creates the established reversed Z.
    const float far_plane=float(double(light.range));
    const auto projection=XMMatrixPerspectiveFovLH(fov,1,far_plane,near_plane);
    for(UINT face=0;face<record.revision.w;++face)
    {
        const UINT cube_face=face;
        const auto position=XMVectorSet(light.position.x,light.position.y,light.position.z,0);
        auto toward=spot?direction:XMLoadFloat3(&directions[cube_face]);
        auto up=!spot?XMLoadFloat3(&ups[cube_face]):
            (std::abs(XMVectorGetY(toward))>0.99f?XMVectorSet(0,0,1,0):XMVectorSet(0,1,0,0));
        XMStoreFloat4x4(&record.world_to_clip[face],XMMatrixLookToLH(position,toward,up)*projection);
    }
    record.state.y=1;return record;
}
std::array<UINT,2> DirtyFaces(const LocalShadowStorage &s,bool reset_cache,const GpuLocalShadowRecord &record,
    const LocalShadowStorage::CachedLight *cached,const LightView &light,float expanded,
    std::span<const ChangedCaster> changed_static,std::span<const ChangedCaster> changed_dynamic,
    bool opacity_changed)
{
    const UINT all=(1u<<record.revision.w)-1;
    const UINT initial=reset_cache||!cached||!SameShadowProjection(cached->light,light)||cached->face_count!=record.revision.w||!s.initialized?
        all:all&~cached->valid_faces;
    std::array<UINT,2> dirty{initial, initial};
    if(opacity_changed) dirty={all,all};
    for(UINT layer=0;layer<2;++layer)
    {
        const auto changes=layer?changed_dynamic:changed_static;
        if(changes.empty()||dirty[layer]==all)continue;
        for(UINT face=0;face<record.revision.w;++face)
        {
            if(dirty[layer]&(1u<<face))continue;
            const auto planes=ShadowFacePlanes(record.world_to_clip[face],expanded);
            for(const auto &entry:changes)
            {
                const auto &c=*entry.source;
                const bool current=layer ? c.present&&!entry.current_static : entry.current_static;
                const bool previous=layer ? c.previous_present&&!entry.previous_static : entry.previous_static;
                if((current&&Overlap(c.current_bounds,planes))||(previous&&Overlap(c.previous_bounds,planes)))
                {dirty[layer]|=1u<<face;break;}
            }
        }
    }
    return dirty;
}
bool AppendLightDraws(const GpuLocalShadowRecord &record,const std::array<UINT,2> &dirty,
    float expanded,UINT capacity,std::span<const VirtualShadowCaster *const> casters,
    std::span<const std::size_t> bucket_offsets,UINT group_count,std::vector<GpuShadowDrawRecord> &draws)
{
    const auto begin=draws.size();
    for(UINT layer=0;layer<2;++layer)
        for(UINT face=0;face<record.revision.w;++face)
        {
            if((dirty[layer]&(1u<<face))==0)continue;
            const auto planes=ShadowFacePlanes(record.world_to_clip[face],expanded);
            for(UINT group=0;group<group_count;++group)
            {
                const auto bucket=std::size_t(layer)*group_count+group;
                for(auto index=bucket_offsets[bucket];index<bucket_offsets[bucket+1];++index)
                {
                    const auto &caster=*casters[index];
                    if(!Overlap(caster.current_bounds,planes))continue;
                    if(draws.size()==capacity)
                    {
                        draws.resize(begin);
                        return false;
                    }
                    // The slot is assigned after all surviving cached owners are known.
                    draws.push_back({caster.geometry_record,caster.source_ref,caster.instance_index,
                        caster.instance_generation,0,layer,group,face});
                }
            }
        }
    return true;
}
} // namespace

Result LocalShadowSystem::PrepareFrameRecordData(LocalShadowInputs &&in,
    LocalShadowFramePlan &plan)
{
    plan={};auto s=impl_->storage;if(!s)return Result::Success();
    if(!s->usable||impl_->pending.graph)return Failure(ErrorCode::InvalidState,"Local shadows require completion and reset after a failed graph.");
    if(in.frame_slot>=s->frames.size()||!s->frames[in.frame_slot].completion.IsSatisfiedBy(in.completed))
        return Failure(ErrorCode::InvalidArgument,"Local shadow completed frame slot is invalid.");
    LocalShadowStatus status;status.enabled=true;status.allocated_bytes=s->allocated;
    auto &ranked=impl_->scratch_ranked;ranked.clear();
    for(const auto &light:in.lights)
    {
        if(light.type==LightType::Directional||(light.shadow_flags&kLightShadowRequested)==0)continue;
        ++status.requested_lights;if(!Supported(light)){++status.unsupported_lights;continue;}
        if(std::ranges::any_of(ranked,[&](const auto &r){return r.light->stable_id==light.stable_id&&r.light->generation==light.generation;}))
            return Failure(ErrorCode::InvalidArgument,"Duplicate full local light identity.");
        ranked.push_back({&light,Priority(light,in.camera_position)});
    }
    std::ranges::sort(ranked,[](const auto &a,const auto &b){return a.priority!=b.priority?a.priority>b.priority:
        std::tie(a.light->stable_id,a.light->generation)<std::tie(b.light->stable_id,b.light->generation);});
    const auto group_count=in.draw_groups.size();
    const std::size_t stable_group_count=in.stable_draw_group_count;
    auto &changed_static=impl_->scratch_changed_static;changed_static.clear();
    auto &changed_dynamic=impl_->scratch_changed_dynamic;changed_dynamic.clear();
    auto &bucket_counts=impl_->scratch_bucket_counts;bucket_counts.clear();
    auto &bucket_offsets=impl_->scratch_bucket_offsets;bucket_offsets.clear();
    auto &bucket_cursors=impl_->scratch_bucket_cursors;bucket_cursors.clear();
    auto &ordered_casters=impl_->scratch_ordered_casters;ordered_casters.clear();
    // Empty light sets still publish empty records and invalidate old owners without reading casters.
    if(!ranked.empty())
    {
        if(in.casters.size()>s->profile.max_casters||group_count>s->profile.max_draw_groups||stable_group_count>group_count)
            return Failure(ErrorCode::InvalidArgument,"Local shadow caster/draw capacity is invalid.");
        auto &stable=impl_->stable;
        const auto stable_opacity=std::span(in.temporal_opacity_groups).first(
            std::min(stable_group_count,in.temporal_opacity_groups.size()));
        if(!in.stable_caster_owner||!in.stable_caster_revision||stable.owner!=in.stable_caster_owner||
            stable.revision!=in.stable_caster_revision||stable.count!=in.casters.stable.size()||stable.groups!=stable_group_count||
            !std::ranges::equal(stable.temporal_opacity_groups,stable_opacity))
        {
            Impl::StableClassification next;
            next.owner=in.stable_caster_owner;next.revision=in.stable_caster_revision;
            next.count=in.casters.stable.size();next.groups=stable_group_count;next.buckets.resize(stable_group_count*2);
            next.temporal_opacity_groups.assign(stable_opacity.begin(),stable_opacity.end());
            for(std::size_t index=0;index<in.casters.stable.size();++index)
            {
                const auto &c=in.casters.stable[index];
                if((c.present&&(!Sphere(c.current_bounds)||c.draw_group>=stable_group_count))||
                    (c.previous_present&&!Sphere(c.previous_bounds)))
                    return Failure(ErrorCode::InvalidArgument,"Local shadow caster bounds/group invalid.");
                if(c.grass)continue;
                const bool current_static=StaticCaster(c),previous_static=StaticCaster(c,true);
                if(LocalShadowCasterChanged(c,current_static,previous_static)&&(current_static||previous_static))
                    next.changed.push_back(index);
                if(LocalShadowDynamicCasterChanged(c,current_static,previous_static)||
                    (c.present&&!current_static&&(c.draw_group>=in.temporal_opacity_groups.size()||
                        in.temporal_opacity_groups[c.draw_group]!=0)))
                    next.dynamic_changed.push_back(index);
                if(c.present) next.buckets[(current_static?0u:1u)*stable_group_count+c.draw_group].push_back(index);
            }
            stable=std::move(next);
        }
        if(!in.reset_cache&&s->initialized) for(const auto index:stable.changed)
        {
            const auto &c=in.casters.stable[index];
            changed_static.push_back({&c,StaticCaster(c),StaticCaster(c,true)});
        }
        if(!in.reset_cache&&s->initialized) for(const auto index:stable.dynamic_changed)
        {
            const auto &c=in.casters.stable[index];
            changed_dynamic.push_back({&c,StaticCaster(c),StaticCaster(c,true)});
        }
        // Stable buckets are laid out over the stable group prefix; map them onto the live layout.
        const auto live_bucket=[&](std::size_t stable_bucket)
        { return stable_bucket/stable_group_count*group_count+stable_bucket%stable_group_count; };
        bucket_counts.assign(group_count*2,0);
        for(std::size_t bucket=0;bucket<stable.buckets.size();++bucket) bucket_counts[live_bucket(bucket)]=stable.buckets[bucket].size();
        for(const auto &c:in.casters.dynamic)
        {
            if((c.present&&(!Sphere(c.current_bounds)||c.draw_group>=group_count))||
                (c.previous_present&&!Sphere(c.previous_bounds)))
                return Failure(ErrorCode::InvalidArgument,"Local shadow caster bounds/group invalid.");
            if(c.grass)continue;
            const bool current_static=StaticCaster(c),previous_static=StaticCaster(c,true);
            if(!in.reset_cache&&s->initialized&&LocalShadowCasterChanged(c,current_static,previous_static)&&
                (current_static||previous_static)) changed_static.push_back({&c,current_static,previous_static});
            if(!in.reset_cache&&s->initialized&&(LocalShadowDynamicCasterChanged(c,current_static,previous_static)||
                (c.present&&!current_static&&(c.draw_group>=in.temporal_opacity_groups.size()||
                    in.temporal_opacity_groups[c.draw_group]!=0))))
                changed_dynamic.push_back({&c,current_static,previous_static});
            if(c.present) ++bucket_counts[(current_static?0u:1u)*group_count+c.draw_group];
        }
        bucket_offsets.assign(bucket_counts.size()+1,0);
        for(std::size_t bucket=0;bucket<bucket_counts.size();++bucket)
            bucket_offsets[bucket+1]=bucket_offsets[bucket]+bucket_counts[bucket];
        bucket_cursors.assign(bucket_offsets.begin(),bucket_offsets.end()-1);
        ordered_casters.resize(bucket_offsets.back());
        // Stable scatter preserves the legacy caster sequence inside each layer/group.
        for(std::size_t bucket=0;bucket<stable.buckets.size();++bucket)
            for(const auto index:stable.buckets[bucket]) ordered_casters[bucket_cursors[live_bucket(bucket)]++]=&in.casters.stable[index];
        for(const auto &caster:in.casters.dynamic)if(caster.present&&!caster.grass)
        {
            const auto bucket=(StaticCaster(caster)?0u:1u)*group_count+caster.draw_group;
            ordered_casters[bucket_cursors[bucket]++]=&caster;
        }
        for(std::size_t bucket=0;bucket<bucket_cursors.size();++bucket)
            assert(bucket_cursors[bucket]==bucket_offsets[bucket+1]);
    }
    auto data=std::make_shared<LocalShadowFramePlanData>();
    data->frame_slot=in.frame_slot;data->storage=s;
    auto &frame=s->frames[in.frame_slot];
    if(frame.record_generation==UINT64_MAX)
        return Failure(ErrorCode::InvalidState,"Local shadow frame record generation is exhausted.");
    data->record_generation=++frame.record_generation;
    for(UINT layer=0;layer<2;++layer)
    {
        frame.batches[layer].clear();
        frame.clears[layer].clear();
    }
    const float expanded=1.0f+2.0f*kLocalShadowGuard/s->profile.face_resolution;
    const bool opacity_changed=!in.opacity_owner||in.opacity_owner!=s->opacity_owner||
        !std::ranges::equal(in.opacity_bindings,s->opacity_bindings);
    const UINT physical_tiles=s->profile.maximum_lights*6;
    auto &selected=impl_->scratch_selected;selected.clear();UINT reserved_tiles{};
    auto &draws=impl_->scratch_draws;draws.clear();
    for(const auto &rank:ranked)
    {
        const auto &light=*rank.light;const UINT faces=FaceCount(light);
        if(selected.size()==s->cache.size()||faces>physical_tiles-reserved_tiles){++status.budget_lights;continue;}
        const auto old=std::ranges::find_if(s->cache,[&](const auto &c){return c.occupied&&
            c.light.stable_id==light.stable_id&&c.light.generation==light.generation;});
        const UINT old_slot=old==s->cache.end()?UINT_MAX:UINT(old-s->cache.begin());
        auto record=Record(*s,light);const auto dirty=DirtyFaces(*s,in.reset_cache,record,old==s->cache.end()?nullptr:&*old,
            light,expanded,changed_static,changed_dynamic,opacity_changed);
        if(!AppendLightDraws(record,dirty,expanded,s->profile.command_capacity,
                ordered_casters,bucket_offsets,static_cast<UINT>(group_count),draws))
        {++status.overflow_lights;continue;}
        selected.push_back({&light,record,old_slot,UINT_MAX,dirty,draws.size()});
        reserved_tiles+=faces;
    }
    // First reserve stable record slots and the exact tiles of every surviving
    // owner. New higher-priority lights can evict unselected owners, but cannot
    // displace a surviving light merely because it appears later in the ranking.
    auto cache=s->cache;for(auto &c:cache)c.selected=false;
    for(auto &choice:selected)if(choice.old_slot!=UINT_MAX)
    {choice.slot=choice.old_slot;cache[choice.slot].selected=true;}
    for(auto &choice:selected)if(choice.slot==UINT_MAX)
        for(UINT slot=0;slot<cache.size();++slot)if(!cache[slot].selected)
        {choice.slot=slot;cache[slot]={};cache[slot].selected=true;break;}
    auto &used_tiles=impl_->scratch_used_tiles;
    auto &records=impl_->scratch_records;
    records.clear();
    UINT indexed_count{},mesh_count{};
    if(!selected.empty())
    {
        used_tiles.assign(physical_tiles,0);
        for(auto &choice:selected)
        {
            data->record_count=std::max(data->record_count,choice.slot+1);
            auto &c=cache[choice.slot];
            if(choice.old_slot==UINT_MAX||c.face_count!=choice.record.revision.w)
            {c.face_count=0;c.face_tiles.fill(UINT_MAX);continue;}
            for(UINT face=0;face<c.face_count;++face)
            {
                const UINT tile=c.face_tiles[face];
                if(tile>=physical_tiles||used_tiles[tile])
                    return Failure(ErrorCode::InvalidState,"Local shadow cached physical tile ownership is invalid.");
                used_tiles[tile]=1;
            }
        }
        for(auto &choice:selected)
        {
            auto &c=cache[choice.slot];
            if(c.face_count==0)
            {
                UINT tile{};
                for(UINT face=0;face<choice.record.revision.w;++face)
                {
                    while(tile<physical_tiles&&used_tiles[tile])++tile;
                    if(tile==physical_tiles)return Failure(ErrorCode::InvalidState,"Local shadow preflight did not reserve the entire face bundle.");
                    c.face_tiles[face]=tile;used_tiles[tile]=1;
                }
                c.face_count=choice.record.revision.w;
            }
            const UINT tile_extent=s->profile.face_resolution+2*kLocalShadowGuard;
            for(UINT face=0;face<c.face_count;++face)
            {
                const UINT tile=c.face_tiles[face];
                choice.record.atlas_tiles[face]={float((tile%s->columns)*tile_extent),float((tile/s->columns)*tile_extent),
                    float(s->profile.face_resolution),float(kLocalShadowGuard)};
            }
        }
        records.assign(data->record_count,GpuLocalShadowRecord{});
        data->light_records.reserve(selected.size());
        std::size_t next_draw{};
        for(const auto &choice:selected)
        {
            const auto slot=choice.slot;const auto &light=*choice.light;auto &cached=cache[slot];
            data->light_records.push_back({light.stable_id,light.revision,light.generation,slot,light.type});
            auto record=choice.record;const auto dirty=choice.dirty;
            const UINT all=(1u<<record.revision.w)-1;
            while(next_draw<choice.draw_end)
            {
                const auto begin=next_draw;
                const auto &first=draws[begin];
                const auto &group=in.draw_groups[first.draw_group];
                const bool mesh_group=group.frontend==VirtualShadowFrontend::Mesh;
                const auto argument_offset=mesh_group?UINT64(mesh_count)*sizeof(MeshCommand):UINT64(indexed_count)*sizeof(IndexedCommand);
                do
                {
                    draws[next_draw].page_entry=slot;
                    if(mesh_group)
                    {
                        const MeshCommand command{kLocalShadowPassBit|static_cast<UINT>(next_draw),{group.meshlet_count,1,1}};
                        std::memcpy(frame.mapped+s->mesh_offset+mesh_count*sizeof(command),&command,sizeof(command));
                        ++mesh_count;
                    }
                    ++next_draw;
                } while(next_draw<choice.draw_end && draws[next_draw].draw_group==first.draw_group &&
                    draws[next_draw].layer==first.layer && draws[next_draw].view==first.view);
                const auto count=static_cast<UINT>(next_draw-begin);
                if(!mesh_group)
                {
                    const IndexedCommand command{kLocalShadowPassBit|static_cast<UINT>(begin),
                        {group.index_count,count,group.first_index,group.base_vertex,0}};
                    std::memcpy(frame.mapped+s->indexed_offset+argument_offset,&command,sizeof(command));
                    ++indexed_count;
                }
                frame.batches[first.layer].push_back({group,first.draw_group,mesh_group?count:1u,argument_offset});
            }
            cached.light=light;cached.occupied=true;
            for(UINT face=0;face<record.revision.w;++face)
            {
                const auto tile=record.atlas_tiles[face];const D3D12_RECT rect{LONG(tile.x),LONG(tile.y),
                    LONG(tile.x+tile.z+2*tile.w),LONG(tile.y+tile.z+2*tile.w)};
                for(UINT layer=0;layer<2;++layer)
                    if(dirty[layer]&(1u<<face))frame.clears[layer].push_back(rect);
            }
            cached.valid_faces=all;record.state.x=all;++status.selected_lights;
            records[slot]=record;
        }
    }
    for(auto &c:cache)if(!c.selected){c.valid_faces=0;c.face_count=0;c.face_tiles.fill(UINT_MAX);} // No stale cache or tile ownership after an unobserved frame.
    if(status.unsupported_lights)status.reason="Requested local raster shadow input has unsupported type or invalid authored emitter geometry.";
    if(status.budget_lights||status.overflow_lights)status.reason+=(status.reason.empty()?"":" ")+std::string("Unselected or command-overflow lights keep unshadowed lighting within the explicit budget.");
    LocalShadowMetadata metadata;metadata.counts={UINT(records.size()),status.selected_lights,s->profile.maximum_lights*6,1};
    metadata.bank={float(s->extent.width),float(s->extent.height),float(s->columns),float(s->profile.face_resolution+2*kLocalShadowGuard)};
    metadata.options={float(s->profile.face_resolution),float(kLocalShadowGuard),s->profile.depth_bias,s->profile.normal_bias_m};
    metadata.frame={UINT(in.rendered_frame_id),UINT(in.rendered_frame_id>>32),status.overflow_lights,status.unsupported_lights};
    std::memcpy(frame.mapped,&metadata,sizeof(metadata));
    if(!records.empty())std::memcpy(frame.mapped+s->record_offset,records.data(),records.size()*sizeof(records[0]));
    if(!draws.empty())std::memcpy(frame.mapped+s->draw_offset,draws.data(),draws.size()*sizeof(draws[0]));
    data->opacity_owner=std::move(in.opacity_owner);data->opacity_bindings=std::move(in.opacity_bindings);
    data->cache=std::move(cache);data->status=std::move(status);
    // Only batch-reachable prefixes are published; unused capacity has no reader.
    data->draw_count=static_cast<std::uint32_t>(draws.size());
    data->mesh_count=mesh_count;
    data->indexed_count=indexed_count;
    for(UINT layer=0;layer<2;++layer)plan.has_batches[layer]=!frame.batches[layer].empty();
    plan.data=std::move(data);
    return Result::Success();
}
Result LocalShadowSystem::Register(RenderGraphBuilder &graph,const LocalShadowGraphInputs &in,
    LocalShadowFramePlan &plan,LocalShadowOutputs &out,LocalShadowLayout *layout)
{return RegisterImpl(graph,in,plan,out,layout,nullptr);}
Result LocalShadowSystem::BindRetained(RenderGraphBuilder &graph,const LocalShadowGraphInputs &in,
    LocalShadowFramePlan &plan,const LocalShadowLayout &layout,LocalShadowOutputs &out)
{
    assert(MatchesLayout(in, plan, layout));
    return RegisterImpl(graph,in,plan,out,nullptr,&layout);
}
bool LocalShadowSystem::MatchesLayout(const LocalShadowGraphInputs &in,
    const LocalShadowFramePlan &plan,const LocalShadowLayout &layout) const noexcept
{
    if(!MatchesShape(plan,bool(in.declare_material_sampling),layout)||
        layout.native_reads.size()!=in.native_reads.size())return false;
    for(std::size_t index=0;index<in.native_reads.size();++index)
        if(layout.native_reads[index].version!=in.native_reads[index].version||
            layout.native_reads[index].access!=in.native_reads[index].access)return false;
    return true;
}
bool LocalShadowSystem::MatchesShape(const LocalShadowFramePlan &plan,bool material_sampling,
    const LocalShadowLayout &layout) const noexcept
{
    const auto &s=impl_->storage;
    if(!s||!s->usable||!plan.data||
        plan.data->storage!=s||plan.data->consumed||
        layout.storage_generation!=s->generation||
        layout.initialized!=s->initialized||
        layout.material_sampling!=material_sampling)return false;
    for(UINT layer=0;layer<2;++layer)
        if(layout.sampled_layers[layer]!=(plan.has_batches[layer]&&material_sampling))return false;
    return true;
}
Result LocalShadowSystem::RegisterImpl(RenderGraphBuilder &graph,const LocalShadowGraphInputs &in,
    LocalShadowFramePlan &plan,LocalShadowOutputs &out,LocalShadowLayout *layout,
    const LocalShadowLayout *retained)
{
    out={};auto s=impl_->storage;if(!s)return Result::Success();
    if(!in.draw)
        return Failure(ErrorCode::InvalidArgument,"Local shadow draw callback is required.");
    const auto &data=plan.data;
    if(!data||data->storage!=s||data->consumed||
        data->record_generation!=s->frames[data->frame_slot].record_generation||
        !s->usable||impl_->pending.graph)
        return Failure(ErrorCode::InvalidState,"Local shadow frame record plan changed or is already used.");
    const UINT slot=data->frame_slot;
    auto &frame=s->frames[slot];
    for(const auto &read:in.native_reads)if(!read.version.resource||!graph.Resolve(read.version.resource))
        return Failure(ErrorCode::InvalidArgument,"Local shadow canonical geometry/material graph read is missing.");
    for(auto *resource:{&frame.upload,&frame.metadata,
            &frame.records,&frame.draws,
            &frame.indexed,&frame.mesh,
            &s->static_bank,&s->dynamic_bank})
        if(auto certified=resource->EnsureNativeContract(s->device.Get());!certified)return certified;
    if(layout)
    {
        *layout={};layout->storage_generation=s->generation;
        layout->initialized=s->initialized;
        layout->material_sampling=bool(in.declare_material_sampling);
        layout->native_reads.assign(in.native_reads.begin(),in.native_reads.end());
        for(UINT layer=0;layer<2;++layer)
            layout->sampled_layers[layer]=plan.has_batches[layer]&&layout->material_sampling;
    }
    std::optional<std::uint32_t> next_pass;
    if (retained) next_pass = retained->first_pass;
    else if (layout) layout->first_pass = graph.PassCount();
    auto copy_pass = graph.AddOrBindNextPass(next_pass, 220, "LocalShadow.UploadCommands", QueueHint::Direct);
    std::array layer_passes{
        graph.AddOrBindNextPass(next_pass, 221, "LocalShadow.StaticBank"),
        graph.AddOrBindNextPass(next_pass, 222, "LocalShadow.DynamicBank")};
    auto ready_pass = graph.AddOrBindNextPass(next_pass, 223, "LocalShadow.ShadowDataReady");
    if (!copy_pass || !layer_passes[0] || !layer_passes[1] || !ready_pass)
        return Failure(ErrorCode::InvalidState, "Local shadow retained pass changed.");
    const auto draw_bytes=std::size_t(data->draw_count)*sizeof(GpuShadowDrawRecord);
    const auto indexed_bytes=std::size_t(data->indexed_count)*sizeof(IndexedCommand);
    const auto mesh_bytes=std::size_t(data->mesh_count)*sizeof(MeshCommand);
    auto &pending=impl_->pending;pending={};pending.graph=&graph;pending.slot=slot;
    pending.cache=std::move(data->cache);pending.status=std::move(data->status);
    pending.opacity_owner=std::move(data->opacity_owner);
    pending.opacity_bindings=std::move(data->opacity_bindings);
    pending.light_records=std::move(data->light_records);out.light_records=pending.light_records;
    data->consumed=true;
    bool imports_valid=true;UINT import_index{};
    auto import=[&](AllocationResource &r,std::string_view name,bool texture=false)
    {
        const UINT index=import_index++;
        const auto handle=retained?retained->imports[index]:
            (texture?graph.ImportTexture({r.resource.Get(),r.graph_completion,r.graph_queue,{},r.NativeContract()},r.graph_access,name):
                graph.ImportBuffer({r.resource.Get(),r.graph_completion,r.graph_queue,{},r.NativeContract()},r.graph_access,name));
        if(retained)
            imports_valid&=texture?graph.BindTexture(handle,{r.resource.Get(),r.graph_completion,r.graph_queue,{},r.NativeContract()},r.graph_access):
                graph.BindBuffer(handle,{r.resource.Get(),r.graph_completion,r.graph_queue,{},r.NativeContract()},r.graph_access);
        if(layout)layout->imports[index]=handle;
        pending.imports.push_back({&r,handle});return graph.Version(handle);
    };
    auto upload=import(frame.upload,"LocalShadow.Upload"),meta=import(frame.metadata,"LocalShadow.Metadata"),record=import(frame.records,"LocalShadow.Records"),
        draw=import(frame.draws,"LocalShadow.DrawRecords"),index=import(frame.indexed,"LocalShadow.Indexed"),mesh_args=import(frame.mesh,"LocalShadow.Mesh"),
        statics=import(s->static_bank,"LocalShadow.StaticBank",true),dynamics=import(s->dynamic_bank,"LocalShadow.DynamicBank",true);
    if(!imports_valid)return Failure(ErrorCode::InvalidState,"Local shadow retained resource binding changed.");
    auto &copy = *copy_pass;
    if(!retained)
    {
        copy.Read(upload,Access::CopySource);
        meta=copy.Write(meta,Access::CopyDest);record=copy.Write(record,Access::CopyDest);
        draw=copy.Write(draw,Access::CopyDest);index=copy.Write(index,Access::CopyDest);
        mesh_args=copy.Write(mesh_args,Access::CopyDest);
    }
    else
    {
        meta=retained->outputs[0];record=retained->outputs[1];draw=retained->outputs[2];
        index=retained->outputs[3];mesh_args=retained->outputs[4];
    }
    const auto record_bytes=std::size_t(data->record_count)*sizeof(GpuLocalShadowRecord);
    copy.SetExecute([s,slot,draw_bytes,indexed_bytes,mesh_bytes,record_bytes](RenderPassContext &context)
    {auto *cmd=static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());auto &f=s->frames[slot];
        cmd->CopyBufferRegion(f.metadata.resource.Get(),0,f.upload.resource.Get(),0,sizeof(LocalShadowMetadata));
        if(record_bytes)cmd->CopyBufferRegion(f.records.resource.Get(),0,f.upload.resource.Get(),s->record_offset,record_bytes);
        if(draw_bytes)cmd->CopyBufferRegion(f.draws.resource.Get(),0,f.upload.resource.Get(),s->draw_offset,draw_bytes);
        if(indexed_bytes)cmd->CopyBufferRegion(f.indexed.resource.Get(),0,f.upload.resource.Get(),s->indexed_offset,indexed_bytes);
        if(mesh_bytes)cmd->CopyBufferRegion(f.mesh.resource.Get(),0,f.upload.resource.Get(),s->mesh_offset,mesh_bytes);
    });
    out.metadata=meta;out.records=record;out.draw_records=draw;out.indexed_commands=index;out.mesh_commands=mesh_args;
    out.resources[LocalShadowSrvMetadata]=frame.metadata.resource.Get();
    out.resources[LocalShadowSrvRecords]=frame.records.resource.Get();
    out.resources[LocalShadowSrvStaticBank]=s->static_bank.resource.Get();
    out.resources[LocalShadowSrvDynamicBank]=s->dynamic_bank.resource.Get();
    out.resources[LocalShadowSrvDrawRecords]=frame.draws.resource.Get();
    for(UINT i=0;i<kLocalShadowDescriptorCount;++i)out.srvs[i]=s->Srv(slot,i);out.depth_views={s->Dsv(0),s->Dsv(1)};
    out.indexed_arguments=frame.indexed.resource.Get();out.mesh_arguments=frame.mesh.resource.Get();
    for(UINT layer=0;layer<2;++layer)
    {
        auto &pass = *layer_passes[layer];
        if(!retained)
        {
            for(auto version:{meta,record,draw})pass.Read(version,Access::ShaderRead);
            for(auto version:{index,mesh_args})pass.Read(version,Access::IndirectArgs);
            for(const auto &r:in.native_reads)pass.Read(r.version,r.access);
            if(plan.has_batches[layer]&&in.declare_material_sampling)
                in.declare_material_sampling(pass);
        }
        auto &bank=layer?dynamics:statics;
        bank=retained?retained->outputs[5+layer]:
            (s->initialized?pass.ReadWrite(bank,Access::DepthWrite):pass.Write(bank,Access::DepthWrite));
        pass.SetExecuteChecked([s,slot,layer,callback=in.draw,outputs=out,initialize=!s->initialized](RenderPassContext &context)->Result
        {
            auto *cmd=static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());const auto &f=s->frames[slot];
            // Rectangle clears cannot initialize a new placed depth subresource.
            if(initialize)cmd->ClearDepthStencilView(outputs.depth_views[layer],D3D12_CLEAR_FLAG_DEPTH,0,0,0,nullptr);
            else for(const auto &rect:f.clears[layer])cmd->ClearDepthStencilView(outputs.depth_views[layer],D3D12_CLEAR_FLAG_DEPTH,0,0,1,&rect);
            const auto &batches=f.batches[layer];
            if(batches.empty())return Result::Success();
            const auto dsv=outputs.depth_views[layer];cmd->OMSetRenderTargets(0,nullptr,FALSE,&dsv);
            const D3D12_VIEWPORT viewport{0,0,float(s->extent.width),float(s->extent.height),0,1};
            const D3D12_RECT rect{0,0,LONG(s->extent.width),LONG(s->extent.height)};
            cmd->RSSetViewports(1,&viewport);cmd->RSSetScissorRects(1,&rect);return callback(context,outputs,batches);
        });
    }
    auto &ready = *ready_pass;
    if(!retained)for(auto version:{meta,record,statics,dynamics,draw})
        ready.Read(version,Access::AllShaderRead);
    ready.SetExecute([](RenderPassContext &){});out.static_bank=statics;out.dynamic_bank=dynamics;
    if(layout)layout->outputs={meta,record,draw,index,mesh_args,statics,dynamics};
    frame.owners=in.owners;return Result::Success();
}
Result LocalShadowSystem::CompleteSubmission(const RenderGraphBuilder &graph,const CompletionSet &completion,bool success)
{
    auto &p=impl_->pending;if(!p.graph)return Result::Success();
    if(p.graph!=&graph)return Failure(ErrorCode::InvalidArgument,"Wrong local shadow completion graph.");
    auto s=impl_->storage;auto &frame=s->frames[p.slot];s->completion.Merge(completion);frame.completion.Merge(completion);
    for(auto &i:p.imports)
    {
        const auto lease=graph.ResourceCompletion(i.handle);s->completion.Merge(lease);frame.completion.Merge(lease);
        i.resource->graph_completion.Merge(completion);i.resource->graph_completion.Merge(lease);
        if(success){i.resource->graph_access=graph.FinalAccess(i.handle);i.resource->graph_queue=graph.FinalQueue(i.handle);}
    }
    if(success){s->cache=std::move(p.cache);s->opacity_owner=std::move(p.opacity_owner);
        s->opacity_bindings=std::move(p.opacity_bindings);s->initialized=true;impl_->status=std::move(p.status);}
    else{s->usable=false;impl_->status.reason="Local shadow partial submission requires drain and fresh preparation.";}
    p={};return Result::Success();
}
} // namespace hs
