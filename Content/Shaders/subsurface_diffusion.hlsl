#include "material_parameters.hlsli"
#include "material_sidecar.hlsli"
#include "deferred_materials.generated.hlsli"
#include "surface_metadata.hlsli"

#include "subsurface_abi.hlsli"

struct SssGuide
{
    float3 position, normal;
    uint material;
    bool valid;
};
// Unprojection without its depth term. It is affine in the pixel, so taps
// along one axis add a constant step instead of a full 4x4 multiply.
float4 SssRayHomogeneous(float2 pixel)
{
    const float2 uv=(pixel+0.5)*SssRenderSize.zw;
    return mul(float4(uv*float2(2.0,-2.0)+float2(-1.0,1.0),0.0,1.0),SssInverseViewProjection);
}
float3 SssPosition(float4 ray_homogeneous,float depth)
{
    const float4 p=ray_homogeneous+depth*SssInverseViewProjection[2];
    return p.xyz/p.w;
}
// required_material 0 accepts any material. Kernel taps reject every other
// material anyway, so they skip its normal fetch and unprojection here.
SssGuide SssLoadGuide(int2 pixel,uint required_material,float4 ray_homogeneous)
{
    SssGuide guide=(SssGuide)0;
    if(any(pixel<0) || any(pixel>=int2(SssRenderSize.xy))) return guide;
    const float depth=SssDepth.Load(int3(pixel,0));
    guide.material=HsUnpackSurfaceMetadata(SssMetadata.Load(int3(pixel,0))).x;
    guide.valid=depth>0.0 && guide.material!=0u &&
        (required_material==0u || guide.material==required_material);
    if(guide.valid)
    {
        guide.position=SssPosition(ray_homogeneous,depth);
        guide.normal=HsSidecarDecodeTangent(SssNormal.Load(int3(pixel,0)));
        guide.valid=all(isfinite(guide.position)) && all(isfinite(guide.normal));
    }
    return guide;
}
HsSurfaceClosure SssLoadProfile(uint material)
{
    HsSurfaceClosure profile=HsMaterialMakeSurfaceClosure(0.0,float3(0,0,1),0.5,0.0,1.0,1.0);
    HsMaterialContext ctx=(HsMaterialContext)0;
    const uint environment=material-0x10000000u,hero=material-0x20000000u;
    if(environment<HsAuthoredMaterialCount)
    {
        ctx.parameter_base=SssMaterialParameterBases[environment/4u][environment%4u];
        profile=HsMaterialApplyDeferredLayers(profile,ctx,environment);
    }
    else if(hero<7u && hero!=5u)
    {
        ctx.parameter_base=SssCharacterMaterialParameterBases[hero/4u][hero%4u];
        profile=HsHeroApplyDeferredLayers(profile,ctx,hero);
    }
    return profile;
}

// Separable screen-space approximation, not an exact radial BSSRDF. Each
// normalized 1D kernel uses the two diffusion lengths d and 3d of the
// Christensen/Burley profile. Taking their product loses radial symmetry;
// finite support (9d) and a quality-selected maximum half-kernel sample count
// are explicit limits. The authored radius, thickness and kernel normalization
// remain independent of that quality budget.
// RGB d, blend weight and slab thickness are authored metre-valued parameters.
float SssKernel(float distance_m,float inverse_long_radius_m)
{
    // The profile's common 1/radius factor cancels during normalization. Omit
    // it so an authored sub-pixel radius cannot overflow the center weight.
    // exp(-x/d) = exp(-x/(3d))^3: one transcendental instead of two.
    const float long_term=exp(-distance_m*inverse_long_radius_m);
    return long_term*long_term*long_term+long_term;
}
float SssSampleChannel(int2 pixel,uint channel,bool vertical)
{
    return vertical ? SssHorizontal.Load(int3(pixel,0))[channel] :
        SssOriginalDiffuse.Load(int3(pixel,0))[channel];
}
float3 SssDiffuse(int2 pixel,SssGuide center,float4 center_ray,HsSurfaceClosure profile,bool vertical)
{
    const int2 axis=vertical ? int2(0,1) : int2(1,0);
    const float4 ray_step=mul(float4(float2(axis)*SssRenderSize.zw*float2(2.0,-2.0),0.0,0.0),
        SssInverseViewProjection);
    const float depth=SssDepth.Load(int3(pixel,0));
    const float pixel_m=length(SssPosition(center_ray+ray_step,depth)-center.position);
    const uint max_half_samples=clamp(SssQualityOptions.x,2u,8u);
    const int extent=vertical ? int(SssRenderSize.y) : int(SssRenderSize.x);
    // Channel-independent: per-pixel jitter hash and slab falloff reciprocal.
    const float pixel_jitter=frac(52.9829189*frac(dot(float2(pixel),float2(0.06711056,0.00583715))))-0.5;
    const float inverse_thickness=1.0/profile.thickness_m;
    float3 result=0.0;
    [unroll] for(uint channel=0u;channel<3u;++channel)
    {
        const float radius=profile.sss_radius_m[channel];
        result[channel]=SssSampleChannel(pixel,channel,vertical);
        if(radius<=0.0 || pixel_m<=0.0) continue;
        const int reach=int(min(ceil(9.0*radius/pixel_m),float(extent)));
        const int steps=min(int(max_half_samples),reach);
        if(steps==0) continue;
        const float jitter=reach>steps ? pixel_jitter : 0.0;
        const float sample_spacing=float(reach)/float(steps);
        const float inverse_long_radius=1.0/(3.0*radius);
        float total=0.0,normalization=0.0;
        [loop] for(int index=-steps;index<=steps;++index)
        {
            const float sample_pos=index==0 ? 0.0 : (float(index)+jitter)*sample_spacing;
            const int offset=int(round(sample_pos));
            const int2 neighbor_pixel=pixel+axis*offset;
            // The center guide is identical across the channel kernels.
            SssGuide neighbor=center;
            if(offset!=0) neighbor=SssLoadGuide(neighbor_pixel,center.material,center_ray+float(offset)*ray_step);
            // Same material means the same uniform radius/weight/thickness
            // profile and selected parameter base. Never cross another profile.
            if(!neighbor.valid || neighbor.material!=center.material) continue;
            const float3 delta=neighbor.position-center.position;
            const float plane_distance=abs(dot(delta,center.normal));
            const float normal_weight=saturate(dot(center.normal,neighbor.normal));
            if(plane_distance>profile.thickness_m || normal_weight==0.0) continue;
            const float weight=SssKernel(length(delta),inverse_long_radius)*normal_weight*
                exp(-plane_distance*inverse_thickness);
            total+=SssSampleChannel(neighbor_pixel,channel,vertical)*weight;
            normalization+=weight;
        }
        if(normalization>0.0) result[channel]=total/normalization;
    }
    return result;
}
bool SssProfileValid(HsSurfaceClosure profile)
{
    return !profile.unlit && profile.sss_weight>0.0 && profile.thickness_m>0.0 &&
        any(profile.sss_radius_m>0.0);
}
[numthreads(8,8,1)]
void SubsurfaceHorizontalCS(uint3 dispatch : SV_DispatchThreadID)
{
    const int2 pixel=int2(dispatch.xy);
    if(any(pixel>=int2(SssRenderSize.xy))) return;
    const float4 orig=SssOriginalDiffuse.Load(int3(pixel,0));
    float3 diffuse=orig.rgb;
    if(orig.a>0.0)
    {
        const float4 center_ray=SssRayHomogeneous(float2(pixel));
        const SssGuide guide=SssLoadGuide(pixel,0u,center_ray);
        const HsSurfaceClosure profile=SssLoadProfile(guide.material);
        if(guide.valid && SssProfileValid(profile)) diffuse=SssDiffuse(pixel,guide,center_ray,profile,false);
    }
    SssHorizontalOutput[pixel]=float4(diffuse,orig.a>0.0 ? 1.0 : 0.0);
}
[numthreads(8,8,1)]
void SubsurfaceVerticalCS(uint3 dispatch : SV_DispatchThreadID)
{
    const int2 pixel=int2(dispatch.xy);
    if(any(pixel>=int2(SssRenderSize.xy))) return;
    const float4 orig=SssOriginalDiffuse.Load(int3(pixel,0));
    float4 hdr=SssHdr.Load(int3(pixel,0));
    if(orig.a>0.0)
    {
        const float4 center_ray=SssRayHomogeneous(float2(pixel));
        const SssGuide guide=SssLoadGuide(pixel,0u,center_ray);
        const HsSurfaceClosure profile=SssLoadProfile(guide.material);
        if(guide.valid && SssProfileValid(profile))
        {
            const float3 blurred=SssDiffuse(pixel,guide,center_ray,profile,true);
            hdr.rgb+=saturate(profile.sss_weight)*(blurred-orig.rgb);
        }
    }
    SssCorrectedOutput[pixel]=hdr;
}
