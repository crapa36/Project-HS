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
// Separate 176-byte hero metadata; the cooked VmVolume ABI remains 112 bytes.
struct VmHeroVolume
{
    row_major float4x4 world_to_local;
    float4 optical,albedo,emission;
    uint4 sampling,effect_source,owner_event,episode_output;
};
HS_VM_LOCAL_SRVS(HS_VM_HLSL_SRV)
Texture2D<float4> VmHeroGradient : register(HS_VM_JOIN(t,HS_VM_GRADIENT_REGISTER),HS_VM_JOIN(space,HS_VM_GRADIENT_SPACE));
SamplerState VmWrapSampler : register(s2);
HS_VM_UAVS(HS_VM_HLSL_UAV)

uint VmHash(uint value)
{
    value^=value>>16; value*=0x7feb352du; value^=value>>15; value*=0x846ca68bu; return value^(value>>16);
}
float VmPixelDepth(int2 pixel)
{
    const float depth=VmDepth.Load(int3(pixel,0));
    if(depth<=0.0) return VmDepthRange.x;
    const float2 uv=(float2(pixel)+0.5)*VmRenderSize.zw;
    const float2 ndc=uv*float2(2.0,-2.0)+float2(-1.0,1.0);
    // dot(unproject(ndc,depth).xyz/w, view_z) folded into the matrix rows: view Z is
    // a ratio of two affine forms, with uniform coefficients hoisted out of pixel loops.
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
    // Equivalent to lerping coarse-to-fine from 1.0; walking fine-to-coarse with the
    // remaining weight skips coarser cascades once a cascade fully covers the point.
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
float3 VmHeroSeedOffset(uint seed)
{
    return float3(VmHash(seed^0x9e3779b9u)&0xffffu,
                  VmHash(seed^0x243f6a88u)&0xffffu,
                  VmHash(seed^0xb7e15162u)&0xffffu) * (1.0/65536.0);
}
float VmHeroFbm(float3 coordinate,uint seed)
{
    // Five authored octaves sample the production RGBA8 3D basis. R carries
    // low-frequency mass, G carries Worley erosion/void, B carries breakup,
    // and A carries phase/decorrelation noise. The seed only offsets wrapped
    // coordinates, keeping the authored channel meaning intact.
    const float3 seed_offset=VmHeroSeedOffset(seed);
    float sum=0.0,weight=0.5,total=0.0;
    [unroll] for(uint octave=0u;octave<5u;++octave)
    {
        const float scale=0.5*exp2(float(octave));
        const float3 uv=frac(coordinate*scale+seed_offset+
            float(octave)*float3(0.173,0.317,0.541));
        const float4 authored=VmHeroNoiseVolume.SampleLevel(VmWrapSampler,uv,0.0);
        float value=octave==0u?authored.r:octave==1u?(1.0-authored.g):
            octave==2u?authored.b:octave==3u?authored.a:authored.b;
        sum+=weight*value;total+=weight;weight*=0.5;
    }
    return saturate(sum/total);
}
float VmHeroDensity(VmHeroVolume volume,float3 world)
{
    const float3 local=mul(float4(world,1.0),volume.world_to_local).xyz;
    if(any(abs(local)>1.0))return 0.0;
    if(volume.sampling.w==0u)
    {
        const float radius=length(local);if(radius>=1.0)return 0.0;
        // Low-frequency buoyant turbulent flow, in canonical component space.
        const float3 flow=local*2.0+float3(0.12*sin(volume.optical.w*0.4),-volume.optical.w*0.22,0.0);
        const float noise=VmHeroFbm(flow,volume.sampling.z);
        return smoothstep(0.0,0.2,1.0-radius)*smoothstep(0.24,0.72,noise);
    }
    // A bounded annular crown with an inward curling density field. Geometry
    // constants describe this visual canonical shape, never the boss hitbox.
    const float radius=length(local.xz),angle=atan2(local.z,local.x);
    const float curl=angle+volume.optical.w*0.3+local.y*1.5+(1.0-radius)*4.0;
    const float outer=0.92+0.08*cos(6.0*angle);
    const float annulus=smoothstep(0.50,0.68,radius)*(1.0-smoothstep(outer-0.12,outer,radius));
    const float crest=0.35+0.65*pow(0.5+0.5*cos(6.0*angle),2.0);
    const float vertical=smoothstep(-1.0,-0.75,local.y)*(1.0-smoothstep(crest-0.2,crest,local.y));
    return annulus*vertical*(0.35+0.65*pow(0.5+0.5*sin(curl*3.0),2.0));
}
bool VmHeroIntersection(VmHeroVolume volume,float3 near_world,float3 far_world,out float2 interval)
{
    const float3 origin=mul(float4(near_world,1.0),volume.world_to_local).xyz;
    const float3 direction=mul(float4(far_world-near_world,0.0),volume.world_to_local).xyz;
    interval=float2(0.0,1.0);
    if(volume.sampling.w==0u)
    {
        const float a=dot(direction,direction);if(a<=0.0)return false;
        const float closest=-dot(origin,direction)/a;
        const float3 closest_point=origin+direction*closest;
        const float chord_squared=1.0-dot(closest_point,closest_point);
        if(chord_squared<0.0)return false;
        const float half_chord=sqrt(chord_squared/a);
        interval=float2(max(0.0,closest-half_chord),min(1.0,closest+half_chord));
    }
    else
    {
        [unroll] for(uint axis=0u;axis<3u;++axis)
        {
            if(direction[axis]==0.0)
            {if(abs(origin[axis])>1.0)return false;}
            else
            {
                const float2 face=float2(-1.0-origin[axis],1.0-origin[axis])/direction[axis];
                interval.x=max(interval.x,min(face.x,face.y));interval.y=min(interval.y,max(face.x,face.y));
            }
        }
    }
    return interval.y>interval.x;
}
float VmHeroCellAverage(VmHeroVolume volume,uint3 cell)
{
    const float2 uv=(float2(cell.xy)+0.5)*VmFroxelSize.zw;
    const float near_depth=VmOriginNear.w,far_depth=VmDepthRange.x;
    const VmRay ray=VmPrepareRay(uv);
    const float3 near_world=VmRayAtDepth(ray,near_depth)+VmOriginNear.xyz;
    const float3 far_world=VmRayAtDepth(ray,far_depth)+VmOriginNear.xyz;
    float2 interval;if(!VmHeroIntersection(volume,near_world,far_world,interval))return 0.0;
    const float depth_span=far_depth-near_depth;
    const float opaque_fraction=(VmColumnDepth.Load(int3(cell.xy,0))-near_depth)/depth_span;
    interval.y=min(interval.y,opaque_fraction);if(interval.y<=interval.x)return 0.0;
    const float2 cell_interval=(float2(VmBoundaryDepth(float(cell.z)),VmBoundaryDepth(float(cell.z)+1.0))-near_depth)/depth_span;
    if(cell_interval.y<=interval.x||cell_interval.x>=interval.y)return 0.0;
    const uint seed=volume.sampling.z;
    const uint2 noise_pixel=(cell.xy+uint2(seed,seed>>8))&63u;
    // The sample offset is shared by every cell on this ray. Exactly the
    // authored 12/18 bins cover the whole clipped hero interval; no per-froxel
    // multiplication of the authored integration budget.
    const float jitter=min(VmHeroBlueNoise.Load(int4(noise_pixel,VmFrameInfo.x&63u,0)),0.999999);
    const float step_size=(interval.y-interval.x)/float(volume.sampling.x);float integral=0.0;
    [loop] for(uint sample=0u;sample<volume.sampling.x;++sample)
    {
        const float begin=interval.x+float(sample)*step_size,end=begin+step_size;
        const float overlap=max(0.0,min(cell_interval.y,end)-max(cell_interval.x,begin));
        if(overlap==0.0)continue;
        const float t=begin+jitter*step_size;
        integral+=VmHeroDensity(volume,lerp(near_world,far_world,t))*overlap;
    }
    // Depth parameter and physical metres differ by a constant factor on the
    // ray, so this is the conservative physical cell-average coefficient.
    return integral/(cell_interval.y-cell_interval.x);
}
float VmHeroGradientAlpha(VmHeroVolume volume)
{
    uint width,rows;VmHeroGradient.GetDimensions(width,rows);
    const float x=volume.albedo.w*float(width-1u);const uint left=uint(floor(x)),row=uint(volume.emission.w);
    return max(0.0,lerp(VmHeroGradient.Load(int3(left,row,0)).a,
        VmHeroGradient.Load(int3(min(left+1u,width-1u),row,0)).a,frac(x)));
}
// Authored media at one froxel. Without hero volumes the lighting pass
// evaluates this in place: it reads only its own froxel, so writing medium and
// phase volumes for it to read back was a full froxel-volume round trip.
float4 VmEvaluateMediumAt(float3 world,float depth,out float g)
{
    // Like a fog start distance: media fade in only around the aerial start (the camera
    // focus), so zooming out does not fill the camera-to-ground column with haze.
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
float4 VmEvaluateMedium(uint3 p,out float g)
{
    const float depth=VmBoundaryDepth(float(p.z)+0.5);
    const float3 world=VmRelativeAtDepth((float2(p.xy)+0.5)*VmFroxelSize.zw,depth)+VmOriginNear.xyz;
    return VmEvaluateMediumAt(world,depth,g);
}
[numthreads(4,4,4)]
void VolumetricDensityCS(uint3 p:SV_DispatchThreadID)
{
    if(any(p.xy>=uint2(VmFroxelSize.xy))||p.z>=VmCounts.y) return;
    if(VmHeroInfo.x!=0u)
    {
        float g;
        VmMediumOutput[p]=VmEvaluateMedium(p,g); VmPhaseOutput[p]=g;
        VmRawOutput[p]=0.0;
    }
    if(p.z==0u)
    {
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
}
[numthreads(4,4,4)]
void VolumetricHeroDensityCS(uint3 p:SV_DispatchThreadID)
{
    if(any(p.xy>=uint2(VmFroxelSize.xy))||p.z>=VmCounts.y)return;
    float4 medium=VmMediumOutput[p];float phase=VmPhaseOutput[p]*medium.w;float3 emission=0.0;
    [loop] for(uint index=0u;index<VmHeroInfo.x;++index)
    {
        const VmHeroVolume volume=VmHeroes[index];
        const float density=volume.optical.x*VmHeroGradientAlpha(volume)*VmHeroCellAverage(volume,p);
        const float extinction=density*volume.optical.y;
        medium+=float4(volume.albedo.xyz*extinction,extinction);
        phase+=extinction*volume.optical.z;emission+=density*volume.emission.xyz;
    }
    VmMediumOutput[p]=medium;VmPhaseOutput[p]=medium.w>0.0?phase/medium.w:0.0;
    VmRawOutput[p]+=float4(emission,0.0);
}
[numthreads(4,4,4)]
void VolumetricLightingCS(uint3 p:SV_DispatchThreadID)
{
    if(any(p.xy>=uint2(VmFroxelSize.xy))||p.z>=VmCounts.y) return;
    const float depth=VmBoundaryDepth(float(p.z)+0.5);
    if(VmHeroInfo.x==0u && (VmCounts.x==0u || depth<=0.8*VmAerialParams.z))
    {
        VmRawOutput[p]=0.0;
        return;
    }
    float g=0.0;float4 medium;
    const float2 uv=(float2(p.xy)+0.5)*VmFroxelSize.zw;
    VmRay ray=(VmRay)0;
    [branch] if(VmHeroInfo.x!=0u){medium=VmMedium.Load(int4(p,0));g=VmPhase.Load(int4(p,0));}
    else {ray=VmPrepareRay(uv);medium=VmEvaluateMediumAt(VmRayAtDepth(ray,depth)+VmOriginNear.xyz,depth,g);}
    const float3 emission=VmHeroInfo.x!=0u?VmRawOutput[p].xyz:0.0;
    // Zero scattering still carries absorption and independent hero emission.
    [branch] if(all(medium.xyz==0.0))
    {
        VmRawOutput[p]=float4(emission,medium.w);
        return;
    }
    [branch] if(VmHeroInfo.x!=0u) ray=VmPrepareRay(uv);
    const float3 world=VmRayAtDepth(ray,depth)+VmOriginNear.xyz;
    // ray(near)-ray(far) = per_depth*(near-far), with near<far.
    const float3 view=-normalize(ray.per_depth);
    float3 lighting=VmSkyAmbient.xyz;
    if(VmCounts.w!=0u)
    {
        const HsProbeGridCell cell=HsLocateProbeCell(world);
        if(cell.inside && cell.border_fade>0.0)
        {
            // Cosine-convolved SH L0 times Y00/pi is mean radiance; isotropic phase integrates to one.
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
            (VmHeroInfo.z!=0u?HsLocalShadowVisibility(light,world,0.0.xxx):1.0);
        const float cos_theta=dot(-direction,view);
        const float phase=light.identity.w==0u
            ? lerp(VmRayleighPhase(cos_theta),VmPhaseFunction(cos_theta,max(g,VmAerialSun.w)),0.45)
            : VmPhaseFunction(cos_theta,g);
        lighting+=incident*phase*visibility;
    }
    VmRawOutput[p]=float4(medium.xyz*lighting+emission,medium.w);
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
    if(VmHeroInfo.x==0u && (VmCounts.x==0u || VmBoundaryDepth(float(min(p.z+1u,VmCounts.y-1u))+0.5)<=0.8*VmAerialParams.z))
    {
        VmTemporalOutput[p]=0.0;
        return;
    }
    const float4 current=VmRawScattering.Load(int4(p,0)); float4 resolved=current;
    if(VmFrameInfo.z!=0u)
    {
        // VmFroxelWorld and the opaque reconstruction share this column's ray.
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
            // Geometry in front of only one endpoint is an occlusion change.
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
    if(VmHeroInfo.x==0u && (VmCounts.x==0u || VmBoundaryDepth(float(min(p.z+1u,VmCounts.y-1u))+0.5)<=0.8*VmAerialParams.z))
    {
        VmFilteredOutput[p]=0.0;
        return;
    }
    const float center_depth=VmColumnDepth.Load(int3(p.xy,0));
    const float4 center=VmTemporalScattering.Load(int4(p,0));
    // The centre tap has unit weight and is the already loaded centre value.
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
        if(VmHeroInfo.x==0u && VmCounts.x==0u)
        {
            [loop] for(uint slice=0u;slice<VmCounts.y;++slice)
                VmCumulativeTransportOutput[uint3(p.xy,slice+1u)]=float4(0.0,0.0,0.0,1.0);
            return;
        }
        const float2 uv=(float2(p.xy)+0.5)*VmFroxelSize.zw;
        const VmRayMetric ray_metric=VmPrepareRayMetric(uv);
        float near_depth=VmBoundaryDepth(0.0);
        // Boundaries are geometric: one multiply per slice instead of exp2.
        const float slice_ratio=VmBoundaryDepth(1.0)/VmOriginNear.w;
        const bool skip_empty_prefix=VmHeroInfo.x==0u;
        const float active_start=0.8*VmAerialParams.z;
        [loop] for(uint slice=0u;slice<VmCounts.y;++slice)
        {
            const float far_depth=near_depth*slice_ratio;
            if(skip_empty_prefix && VmBoundaryDepth(float(min(slice+1u,VmCounts.y-1u))+0.5)<=active_start)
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
