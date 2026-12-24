#include "volumetric_sampling.hlsli"
#include "light_list.hlsli"
#include "shadow_data.hlsli"
#include "local_probe_grid.hlsli"

struct VmVolume
{
    row_major float4x4 world_to_local;
    float4 density_extinction,scattering;
    uint4 identity;
};
HS_VM_LOCAL_SRVS(HS_VM_HLSL_SRV)
HS_VM_UAVS(HS_VM_HLSL_UAV)

float VmPixelDepth(int2 pixel)
{
    const float depth=VmDepth.Load(int3(pixel,0));
    if(depth<=0.0) return VmDepthRange.x;
    const float2 uv=(float2(pixel)+0.5)*VmRenderSize.zw;
    const float2 ndc=uv*float2(2.0,-2.0)+float2(-1.0,1.0);
    const float3 view_z=float3(VmWorldToView[0].z,VmWorldToView[1].z,VmWorldToView[2].z);
    const float4 numerator=float4(dot(VmInverseViewProjection[0].xyz,view_z),dot(VmInverseViewProjection[1].xyz,view_z),
        dot(VmInverseViewProjection[2].xyz,view_z),dot(VmInverseViewProjection[3].xyz,view_z));
    const float4 denominator=float4(VmInverseViewProjection[0].w,VmInverseViewProjection[1].w,
        VmInverseViewProjection[2].w,VmInverseViewProjection[3].w);
    const float4 homogeneous=float4(ndc,depth,1.0);
    return clamp(dot(homogeneous,numerator)/dot(homogeneous,denominator),VmOriginNear.w,VmDepthRange.x);
}
float3 VmFroxelWorld(uint3 froxel)
{
    const float2 uv=(float2(froxel.xy)+0.5)*VmFroxelSize.zw;
    const float depth=VmBoundaryDepth(float(froxel.z)+0.5);
    return VmRelativeAtDepth(uv,depth)+VmOriginNear.xyz;
}
float VmDirectionalVisibility(HsGpuLightRecord light,float3 world)
{
    if(light.identity.w!=0u || light.metadata.z==0u) return 1.0;
    float visibility;
    if(VmCounts.z!=0u && HsVirtualShadowLookup(world,light.identity.xy,light.identity.z,visibility)) return visibility;
    if(VmShadowIdentity.w==0u || any(VmShadowIdentity.xyz!=light.identity.xyz)) return 1.0;
    visibility=0.0;
    float remaining=1.0;
    [loop] for(int cascade=0;cascade<3;++cascade)
    {
        float4 projected=mul(float4(world,1.0),VmShadowViewProjection[cascade]);
        if(!(projected.w>0.0)) continue;
        projected.xyz/=projected.w;
        const float2 uv=projected.xy*float2(0.5,-0.5)+0.5;
        if(!(all(uv>=0.0)&&all(uv<=1.0)&&projected.z>=0.0&&projected.z<=1.0)) continue;
        const float4 tile=VmShadowAtlasScaleOffset[cascade];
        const float2 atlas_uv=uv*tile.xy+tile.zw;
        const int2 lower=int2(ceil(tile.zw/VmShadowParameters.xy));
        const int2 upper=int2(floor((tile.zw+tile.xy)/VmShadowParameters.xy))-1;
        const int2 center=int2(floor(atlas_uv/VmShadowParameters.xy));
        float sum=0.0;
        [unroll] for(int y=-1;y<=1;++y) [unroll] for(int x=-1;x<=1;++x)
        {
            const float caster=VmCompactShadow.Load(int3(clamp(center+int2(x,y),lower,upper),0));
            sum+=projected.z+VmShadowParameters.z>=caster?1.0:0.0;
        }
        const float edge=min(min(uv.x,1.0-uv.x),min(uv.y,1.0-uv.y));
        const float weight=smoothstep(0.02,0.12,edge);
        visibility+=remaining*weight*(sum/9.0);
        remaining*=1.0-weight;
        if(remaining<=0.0) break;
    }
    return visibility+remaining;
}
float4 VmEvaluateMediumAt(float3 world,float depth,out float g)
{
    const float start=VmAerialParams.z;
    const float fog_start=saturate((depth-0.8*start)/max(0.2*start,1e-3));
    float4 medium=0.0; float phase=0.0,phase_weight=0.0;
    [loop] for(uint i=0u;i<VmCounts.x;++i)
    {
        const VmVolume volume=VmVolumes[i];
        const float3 local=mul(float4(world,1.0),volume.world_to_local).xyz;
        if(volume.identity.w==1u && any(abs(local)>1.0)) continue;
        if(volume.identity.w==2u && dot(local,local)>1.0) continue;
        const float falloff=volume.density_extinction.w>0.0
            ? exp(-max(world.y-volume.scattering.w,0.0)*volume.density_extinction.w) : 1.0;
        const float density=volume.density_extinction.x*falloff*fog_start;
        const float3 scattering=volume.scattering.xyz*density;
        medium+=float4(scattering,volume.density_extinction.y*density);
        const float weight=volume.density_extinction.y*density;
        phase+=volume.density_extinction.z*weight; phase_weight+=weight;
    }
    g=phase_weight>0.0?phase/phase_weight:0.0;
    return medium;
}
[numthreads(4,4,1)]
void VolumetricColumnDepthCS(uint3 p:SV_DispatchThreadID)
{
    if(any(p.xy>=uint2(VmFroxelSize.xy))) return;
    const int2 first=int2(floor(float2(p.xy)*VmRenderSize.xy*VmFroxelSize.zw));
    const int2 last=min(int2(ceil(float2(p.xy+1u)*VmRenderSize.xy*VmFroxelSize.zw)),int2(VmRenderSize.xy));
    float nearest_device=0.0; int2 nearest_pixel=first;
    [loop] for(int y=first.y;y<last.y;++y) [loop] for(int x=first.x;x<last.x;++x)
    {
        const float device=VmDepth.Load(int3(x,y,0));
        if(device>nearest_device) { nearest_device=device; nearest_pixel=int2(x,y); }
    }
    VmDepthOutput[p.xy]=nearest_device>0.0 ? min(VmDepthRange.x,VmPixelDepth(nearest_pixel)) : VmDepthRange.x;
}
[numthreads(4,4,4)]
void VolumetricLightingCS(uint3 p:SV_DispatchThreadID)
{
    if(any(p.xy>=uint2(VmFroxelSize.xy))||p.z>=VmCounts.y) return;
    const float depth=VmBoundaryDepth(float(p.z)+0.5);
    if(VmCounts.x==0u || depth<=0.8*VmAerialParams.z)
    {
        VmRawOutput[p]=0.0;
        return;
    }
    const VmRay ray=VmPrepareRay((float2(p.xy)+0.5)*VmFroxelSize.zw);
    const float3 world=VmRayAtDepth(ray,depth)+VmOriginNear.xyz;
    float g;
    const float4 medium=VmEvaluateMediumAt(world,depth,g);
    [branch] if(all(medium.xyz==0.0))
    {
        VmRawOutput[p]=float4(0.0.xxx,medium.w);
        return;
    }
    const float3 view=-normalize(ray.per_depth);
    float3 lighting=VmSkyAmbient.xyz;
    if(VmCounts.w!=0u)
    {
        const HsProbeGridCell cell=HsLocateProbeCell(world);
        if(cell.inside && cell.border_fade>0.0)
        {
            lighting=lerp(lighting,HsLocalProbeGridIsotropicIrradiance(cell),cell.border_fade);
        }
    }
    HsLightQuery query=HsBeginLightQuery(world,HsLightAllMask,false); uint index;
    [loop] while(HsNextLight(query,index))
    {
        const HsGpuLightRecord light=HsLightRecords[index];
        float3 direction,incident;
        if(!HsLightIncident(light,world,direction,incident)) continue;
        const float visibility=light.identity.w==0u?VmDirectionalVisibility(light,world):
            (VmFrameInfo.w!=0u?HsLocalShadowVisibility(light,world,0.0.xxx):1.0);
        const float cos_theta=dot(-direction,view);
        const float phase=light.identity.w==0u
            ? lerp(VmRayleighPhase(cos_theta),VmPhaseFunction(cos_theta,max(g,VmAerialSun.w)),0.45)
            : VmPhaseFunction(cos_theta,g);
        lighting+=incident*phase*visibility;
    }
    VmRawOutput[p]=float4(medium.xyz*lighting,medium.w);
}
float4 VmPreviousSample(float3 coordinate)
{
    const int3 base=int3(floor(coordinate)); const float3 fraction=frac(coordinate); float4 value=0.0;
    const int3 maximum=int3(VmPreviousFroxelSize.xy,VmCounts.y)-1;
    [unroll] for(int z=0;z<2;++z) [unroll] for(int y=0;y<2;++y) [unroll] for(int x=0;x<2;++x)
    {
        const float weight=(x!=0?fraction.x:1.0-fraction.x)*(y!=0?fraction.y:1.0-fraction.y)*(z!=0?fraction.z:1.0-fraction.z);
        value+=VmPreviousScattering.Load(int4(clamp(base+int3(x,y,z),int3(0,0,0),maximum),0))*weight;
    }
    return value;
}
[numthreads(4,4,4)]
void VolumetricTemporalCS(uint3 p:SV_DispatchThreadID)
{
    if(any(p.xy>=uint2(VmFroxelSize.xy))||p.z>=VmCounts.y) return;
    if(VmCounts.x==0u || VmBoundaryDepth(float(min(p.z+1u,VmCounts.y-1u))+0.5)<=0.8*VmAerialParams.z)
    {
        VmTemporalOutput[p]=0.0;
        return;
    }
    const float4 current=VmRawScattering.Load(int4(p,0)); float4 resolved=current;
    if(VmFrameInfo.z!=0u)
    {
        const float2 current_uv=(float2(p.xy)+0.5)*VmFroxelSize.zw;
        const VmRay current_ray=VmPrepareRay(current_uv);
        const float froxel_depth=VmBoundaryDepth(float(p.z)+0.5);
        const float3 world=VmRayAtDepth(current_ray,froxel_depth)+VmOriginNear.xyz,previous_relative=world-VmPreviousOriginNear.xyz;
        const float4 clip=mul(float4(previous_relative,1.0),VmPreviousViewProjection);
        const float previous_z=mul(float4(previous_relative,0.0),VmPreviousWorldToView).z;
        const float2 uv=clip.xy/clip.w*float2(0.5,-0.5)+0.5;
        bool valid=clip.w>0.0 && previous_z>=VmPreviousOriginNear.w && previous_z<=VmDepthRange.z && all(uv>=0.0)&&all(uv<1.0);
        if(valid)
        {
            const int2 previous_column=clamp(int2(uv*VmPreviousFroxelSize.xy),int2(0,0),int2(VmPreviousFroxelSize.xy)-1);
            const float old_depth=VmPreviousDepth.Load(int3(previous_column,0));
            const float depth=VmColumnDepth.Load(int3(p.xy,0));
            const bool sky=depth>=VmDepthRange.x,old_sky=old_depth>=VmDepthRange.z;
            const float3 opaque_world=VmRayAtDepth(current_ray,depth)+VmOriginNear.xyz;
            const float expected_z=mul(float4(opaque_world-VmPreviousOriginNear.xyz,0.0),VmPreviousWorldToView).z;
            valid=sky==old_sky && (sky || abs(old_depth-expected_z)<=VmFilterParameters.y*max(expected_z,VmPreviousOriginNear.w));
            valid=valid && ((froxel_depth<depth)==(previous_z<old_depth));
            if(valid)
            {
                const float slice=log2(previous_z/VmPreviousOriginNear.w)*float(VmCounts.y)/VmDepthRange.w-0.5;
                float4 previous=VmPreviousSample(float3(uv*VmPreviousFroxelSize.xy-0.5,slice));
                float4 lower=current,upper=current;
                [unroll] for(int axis=0;axis<3;++axis) [unroll] for(int sign=-1;sign<=1;sign+=2)
                {
                    int3 offset=0; offset[axis]=sign;
                    const int3 neighbor=clamp(int3(p)+offset,int3(0,0,0),int3(VmFroxelSize.xy,VmCounts.y)-1);
                    const float4 value=VmRawScattering.Load(int4(neighbor,0)); lower=min(lower,value); upper=max(upper,value);
                }
                previous=clamp(previous,lower,upper);
                resolved=lerp(current,previous,VmFilterParameters.x);
            }
        }
    }
    VmTemporalOutput[p]=resolved;
}
[numthreads(4,4,4)]
void VolumetricSpatialCS(uint3 p:SV_DispatchThreadID)
{
    if(any(p.xy>=uint2(VmFroxelSize.xy))||p.z>=VmCounts.y) return;
    if(VmCounts.x==0u || VmBoundaryDepth(float(min(p.z+1u,VmCounts.y-1u))+0.5)<=0.8*VmAerialParams.z)
    {
        VmFilteredOutput[p]=0.0;
        return;
    }
    const float center_depth=VmColumnDepth.Load(int3(p.xy,0));
    const float4 center=VmTemporalScattering.Load(int4(p,0));
    float4 sum=center; float weights=1.0;
    const float edge_scale=rcp(max(center_depth,VmOriginNear.w)*max(VmFilterParameters.y,1e-6));
    [unroll] for(int y=-1;y<=1;++y) [unroll] for(int x=-1;x<=1;++x)
    {
        if(x==0&&y==0) continue;
        const int2 column=clamp(int2(p.xy)+int2(x,y),int2(0,0),int2(VmFroxelSize.xy)-1);
        const float neighbor_depth=VmColumnDepth.Load(int3(column,0));
        const float4 value=VmTemporalScattering.Load(int4(column,p.z,0));
        const float edge=abs(neighbor_depth-center_depth)*edge_scale;
        const float extinction_edge=abs(value.w-center.w)/max(max(value.w,center.w),1e-6);
        const float weight=exp(-float(x*x+y*y)*0.5-edge-extinction_edge*4.0);
        sum+=value*weight; weights+=weight;
    }
    VmFilteredOutput[p]=sum/weights;
}
[numthreads(8,8,1)]
void VolumetricIntegrateCS(uint3 p:SV_DispatchThreadID)
{
    if(any(p.xy>=uint2(VmFroxelSize.xy))) return;
    HsVolumetricTransport integrated=HsVolumetricIdentity();
    VmCumulativeTransportOutput[uint3(p.xy,0)]=float4(0.0,0.0,0.0,1.0);
    if(VmCounts.y!=0u)
    {
        if(VmCounts.x==0u)
        {
            [loop] for(uint slice=0u;slice<VmCounts.y;++slice)
                VmCumulativeTransportOutput[uint3(p.xy,slice+1u)]=float4(0.0,0.0,0.0,1.0);
            return;
        }
        const float2 uv=(float2(p.xy)+0.5)*VmFroxelSize.zw;
        const VmRayMetric ray_metric=VmPrepareRayMetric(uv);
        float near_depth=VmBoundaryDepth(0.0);
        const float slice_ratio=VmBoundaryDepth(1.0)/VmOriginNear.w;
        const float active_start=0.8*VmAerialParams.z;
        [loop] for(uint slice=0u;slice<VmCounts.y;++slice)
        {
            const float far_depth=near_depth*slice_ratio;
            if(VmBoundaryDepth(float(min(slice+1u,VmCounts.y-1u))+0.5)<=active_start)
            {
                VmCumulativeTransportOutput[uint3(p.xy,slice+1u)]=float4(0.0,0.0,0.0,1.0);
            }
            else
            {
                const float4 source=VmFilteredScattering.Load(int4(p.xy,slice,0));
                if(any(source!=0.0))
                    integrated=VmCompose(integrated,VmIntegrateCoefficient(source,
                        VmSegmentMeters(ray_metric,near_depth,far_depth)));
                VmCumulativeTransportOutput[uint3(p.xy,slice+1u)]=float4(integrated.radiance,integrated.transmittance);
            }
            near_depth=far_depth;
        }
    }
}
[numthreads(8,8,1)]
void VolumetricResolveCS(uint3 p:SV_DispatchThreadID)
{
    if(any(p.xy>=uint2(VmRenderSize.xy))) return;
    const float4 hdr=VmHdr.Load(int3(p.xy,0)); const float2 uv=(float2(p.xy)+0.5)*VmRenderSize.zw;
    const HsVolumetricTransport transport=HsSampleVolumetricTransport(uv,VmPixelDepth(int2(p.xy)));
    VmResolvedOutput[p.xy]=float4(HsApplyVolumetricTransport(hdr.xyz,transport),hdr.w);
}
