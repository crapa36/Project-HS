#ifndef HS_VOLUMETRIC_SAMPLING_HLSLI
#define HS_VOLUMETRIC_SAMPLING_HLSLI

// Camera matrices use camera-relative row vectors.
#include "volumetrics_abi.hlsli"

struct HsVolumetricTransport { float3 radiance; float transmittance; };
HsVolumetricTransport HsVolumetricIdentity()
{
    HsVolumetricTransport result; result.radiance=0.0; result.transmittance=1.0; return result;
}
float VmBoundaryDepth(float boundary)
{
    return VmOriginNear.w*exp2(VmDepthRange.y*boundary/float(VmCounts.y));
}
// A camera-relative position is affine in view depth for a fixed UV: unproject
// once per UV, then evaluate any depth as a + per_depth*(depth-za).
struct VmRay { float3 a; float3 per_depth; float za; };
VmRay VmPrepareRay(float2 uv)
{
    const float2 ndc=uv*float2(2.0,-2.0)+float2(-1.0,1.0);
    float4 a=mul(float4(ndc,1.0,1.0),VmInverseViewProjection);
    float4 b=mul(float4(ndc,0.5,1.0),VmInverseViewProjection);
    a.xyz/=a.w; b.xyz/=b.w;
    const float za=mul(float4(a.xyz,0.0),VmWorldToView).z;
    const float zb=mul(float4(b.xyz,0.0),VmWorldToView).z;
    VmRay ray; ray.a=a.xyz; ray.per_depth=(b.xyz-a.xyz)/(zb-za); ray.za=za; return ray;
}
float3 VmRayAtDepth(VmRay ray,float view_depth) { return ray.a+ray.per_depth*(view_depth-ray.za); }
float3 VmRelativeAtDepth(float2 uv,float view_depth) { return VmRayAtDepth(VmPrepareRay(uv),view_depth); }
struct VmRayMetric { float meters_per_view_depth; };
VmRayMetric VmPrepareRayMetric(float2 uv)
{
    VmRayMetric metric; metric.meters_per_view_depth=length(VmPrepareRay(uv).per_depth); return metric;
}
float VmSegmentMeters(VmRayMetric metric,float near_depth,float far_depth)
{
    return abs(far_depth-near_depth)*metric.meters_per_view_depth;
}
// Stable Beer-Lambert integral, including the zero-extinction limit. A short
// series avoids cancellation of 1-exp(-tau) for optically thin intervals.
float VmOneMinusExp(float tau)
{
    return tau<0.001 ? tau*(1.0-tau*(0.5-tau/6.0)) : 1.0-exp(-tau);
}
HsVolumetricTransport VmIntegrateCoefficient(float4 source,float meters)
{
    HsVolumetricTransport result;
    const float tau=max(source.w,0.0)*meters;
    result.transmittance=exp(-tau);
    // tau>=0.001 here, so 1-exp(-tau) is the transmittance complement.
    const float integral=tau<0.001 ? meters*(1.0-tau*(0.5-tau/6.0)) : (1.0-result.transmittance)/source.w;
    result.radiance=max(source.xyz,0.0)*integral; return result;
}
HsVolumetricTransport VmCompose(HsVolumetricTransport near_segment,HsVolumetricTransport far_segment)
{
    near_segment.radiance+=near_segment.transmittance*far_segment.radiance;
    near_segment.transmittance*=far_segment.transmittance; return near_segment;
}
// A ray's per-depth step is affine in UV (perspective and orthographic alike),
// so one unprojected ray and two one-column steps give the step, and with it
// the metric, of every neighbouring column without unprojecting each column.
struct VmColumnBasis { VmRay ray; float3 step_x,step_y; float2 column; };
void VmCompleteColumnBasis(inout VmColumnBasis basis,float2 uv)
{
    basis.step_x=VmPrepareRay(uv+float2(VmFroxelSize.z,0.0)).per_depth-basis.ray.per_depth;
    basis.step_y=VmPrepareRay(uv+float2(0.0,VmFroxelSize.w)).per_depth-basis.ray.per_depth;
    basis.column=uv*VmFroxelSize.xy;
}
VmRayMetric VmColumnMetric(VmColumnBasis basis,int2 column)
{
    const float2 offset=float2(column)+0.5-basis.column;
    VmRayMetric metric;
    metric.meters_per_view_depth=length(basis.ray.per_depth+basis.step_x*offset.x+basis.step_y*offset.y);
    return metric;
}
float VmTransportCoordinate(float depth)
{
    return clamp(log2(min(depth,VmDepthRange.x)/VmOriginNear.w)*float(VmCounts.y)/VmDepthRange.y,0.0,float(VmCounts.y));
}
// The partial-slice condition depends only on depth, so it is shared by all columns.
bool VmTransportHasPartial(float depth)
{
    if(depth<=VmOriginNear.w) return false;
    const float coordinate=VmTransportCoordinate(depth);
    const uint lower=min((uint)floor(coordinate),VmCounts.y);
    return lower<VmCounts.y && coordinate>float(lower);
}
HsVolumetricTransport VmColumnTransport(int2 column,float depth,VmColumnBasis basis)
{
    HsVolumetricTransport result=HsVolumetricIdentity();
    if(depth<=VmOriginNear.w) return result;
    const float coordinate=VmTransportCoordinate(depth);
    const uint lower=min((uint)floor(coordinate),VmCounts.y);
    const float4 cumulative=VmCumulativeTransport.Load(int4(column,lower,0));
    result.radiance=cumulative.rgb;
    result.transmittance=cumulative.a;
    if(lower<VmCounts.y && coordinate>float(lower))
    {
        // Integrate the actual partial physical interval; interpolating L/T
        // linearly in logarithmic texture Z produces incorrect optical depths.
        const float4 source=VmFilteredScattering.Load(int4(column,lower,0));
        result=VmCompose(result,VmIntegrateCoefficient(source,
            VmSegmentMeters(VmColumnMetric(basis,column),VmBoundaryDepth(float(lower)),min(depth,VmDepthRange.x))));
    }
    return result;
}
// Henyey-Greenstein and Rayleigh phases shared by froxel lighting and aerial perspective.
float VmPhaseFunction(float cosine,float g)
{
    const float denominator=max(1.0+g*g-2.0*g*clamp(cosine,-1.0,1.0),1e-4);
    // One rsqrt of denominator^3 instead of sqrt and divide; denominator lies in [1e-4,4].
    return (1.0-g*g)*0.07957747154594767*rsqrt(denominator*denominator*denominator);
}
float VmRayleighPhase(float cosine) { return 0.0596831*(1.0+cosine*cosine); }
bool VmAerialActive(float depth)
{
    return !(VmSkyAmbient.w<=0.0 || depth>=VmDepthRange.x*0.999 || depth<=VmAerialParams.z);
}
// The caller has prepared this pixel's ray; samplers share it with their columns.
HsVolumetricTransport VmAerialAlongRay(VmRay ray,float depth)
{
    HsVolumetricTransport result=HsVolumetricIdentity();
    if(!VmAerialActive(depth)) return result;
    const float sigma_t=VmSkyAmbient.w;
    const float start_z=VmAerialParams.z;
    const float3 p0=VmRayAtDepth(ray,start_z);
    const float3 p1=VmRayAtDepth(ray,depth);
    const float3 seg=p1-p0;
    const float dist=length(seg);
    if(dist<=1e-3) return result;
    const float3 ray_dir=seg/dist;
    const float world_y0=p0.y+VmOriginNear.y;
    const float falloff=max(VmAerialParams.x,0.0);
    const float h0=max(world_y0-VmAerialParams.y,0.0);
    const float dh=falloff*seg.y;
    const float height_avg=abs(dh)<1e-3
        ? exp(-h0*falloff)*(1.0-0.5*dh)
        : exp(-h0*falloff)*((1.0-exp(-dh))/dh);
    const float tau=sigma_t*dist*saturate(height_avg);
    if(tau<=1e-6) return result;
    result.transmittance=exp(-tau);
    const float cos_sun=dot(ray_dir,normalize(VmAerialSun.xyz));
    const float mie=VmPhaseFunction(cos_sun,VmAerialSun.w);
    const float rayleigh=VmRayleighPhase(cos_sun);
    const float3 in_scatter=VmSkyAmbient.xyz*float3(0.76,0.92,1.18)*(0.55+4.5*rayleigh)
        +VmSkyAmbient.xyz*float3(1.15,1.02,0.82)*(mie*VmAerialParams.w*0.55);
    result.radiance=max(in_scatter,0.0)*VmOneMinusExp(tau);
    return result;
}
HsVolumetricTransport HsEvaluateAerialPerspective(float2 uv,float depth)
{
    if(!VmAerialActive(depth)) return HsVolumetricIdentity();
    return VmAerialAlongRay(VmPrepareRay(uv),depth);
}
// Depth-aware four-column reconstruction. Depth is positive camera view-Z in
// meters. The caller supplies the actual fragment depth, including OIT layers.
HsVolumetricTransport HsSampleVolumetricTransport(float2 uv,float depth)
{
    HsVolumetricTransport result=HsVolumetricIdentity();
    if(VmCounts.y==0u || depth<=VmOriginNear.w) return result;
    // One unprojection serves the aerial term and all four column metrics.
    const bool partial=VmTransportHasPartial(depth);
    VmColumnBasis basis=(VmColumnBasis)0;
    [branch] if(partial || VmAerialActive(depth)) basis.ray=VmPrepareRay(uv);
    [branch] if(partial) VmCompleteColumnBasis(basis,uv);
    const float2 coordinate=saturate(uv)*VmFroxelSize.xy-0.5;
    const int2 base=int2(floor(coordinate)); const float2 fraction=frac(coordinate);
    const int2 extent=int2(VmFroxelSize.xy);
    float3 sum_l=0.0; float sum_t=0.0,sum_weight=0.0;
    [unroll] for(int y=0;y<2;++y) [unroll] for(int x=0;x<2;++x)
    {
        const int2 column=clamp(base+int2(x,y),int2(0,0),extent-1);
        const float2 component=float2(x!=0?fraction.x:1.0-fraction.x,y!=0?fraction.y:1.0-fraction.y);
        const float opaque_depth=VmColumnDepth.Load(int3(column,0));
        // Only an opaque boundary in front of this fragment is incompatible.
        // Clear farther columns remain usable for transparent fragments.
        const float gap=max(depth-opaque_depth,0.0)/max(depth,VmOriginNear.w);
        const float weight=component.x*component.y*exp(-gap/max(VmFilterParameters.y,1e-6));
        const HsVolumetricTransport value=VmColumnTransport(column,depth,basis);
        sum_l+=value.radiance*weight; sum_t+=value.transmittance*weight; sum_weight+=weight;
    }
    if(sum_weight>0.0) { result.radiance=sum_l/sum_weight; result.transmittance=sum_t/sum_weight; }
    else
    {
        const int2 nearest=clamp(int2(round(coordinate)),int2(0,0),extent-1);
        result=VmColumnTransport(nearest,depth,basis);
    }
    return VmCompose(result,VmAerialAlongRay(basis.ray,depth));
}
HsVolumetricTransport VmColumnInterval(int2 column,float near_depth,float far_depth,VmColumnBasis basis)
{
    HsVolumetricTransport result=HsVolumetricIdentity();
    const float first=max(near_depth,VmOriginNear.w),last=min(far_depth,VmDepthRange.x);
    if(last<=first) return result;
    const uint first_slice=min((uint)floor(log2(first/VmOriginNear.w)*float(VmCounts.y)/VmDepthRange.y),VmCounts.y-1u);
    const VmRayMetric ray_metric=VmColumnMetric(basis,column);
    float slice_start=VmBoundaryDepth(float(first_slice));
    [loop] for(uint slice=first_slice;slice<VmCounts.y;++slice)
    {
        const float start=max(first,slice_start);
        const float slice_end=VmBoundaryDepth(float(slice+1u));
        const float end=min(last,slice_end);
        if(end>start) result=VmCompose(result,VmIntegrateCoefficient(VmFilteredScattering.Load(int4(column,slice,0)),
            VmSegmentMeters(ray_metric,start,end)));
        slice_start=slice_end;
        if(end>=last) break;
    }
    return result;
}
HsVolumetricTransport HsSampleVolumetricInterval(float2 uv,float near_depth,float far_depth)
{
    if(VmCounts.y==0u || far_depth<=near_depth) return HsVolumetricIdentity();
    // Every column metric (both partial slices and the interval fallback) needs
    // the interval to overlap the froxel range; both aerial terms share the ray.
    const bool overlaps=far_depth>VmOriginNear.w && near_depth<VmDepthRange.x;
    VmColumnBasis basis=(VmColumnBasis)0;
    [branch] if(overlaps || VmAerialActive(near_depth) || VmAerialActive(far_depth)) basis.ray=VmPrepareRay(uv);
    [branch] if(overlaps) VmCompleteColumnBasis(basis,uv);
    const float2 coordinate=saturate(uv)*VmFroxelSize.xy-0.5;
    const int2 base=int2(floor(coordinate)); const float2 fraction=frac(coordinate);
    HsVolumetricTransport result;
    result.radiance=0.0; result.transmittance=0.0;
    float sum_weight=0.0;
    [unroll] for(int y=0;y<2;++y) [unroll] for(int x=0;x<2;++x)
    {
        const int2 column=clamp(base+int2(x,y),int2(0,0),int2(VmFroxelSize.xy)-1);
        const float opaque_depth=VmColumnDepth.Load(int3(column,0));
        const float gap=max(far_depth-opaque_depth,0.0)/max(far_depth,VmOriginNear.w);
        const float weight=(x!=0?fraction.x:1.0-fraction.x)*(y!=0?fraction.y:1.0-fraction.y)*
            exp(-gap/max(VmFilterParameters.y,1e-6));
        const HsVolumetricTransport near_value=VmColumnTransport(column,near_depth,basis);
        HsVolumetricTransport value;
        if(near_value.transmittance>=0.001)
        {
            const HsVolumetricTransport far_value=VmColumnTransport(column,far_depth,basis);
            value.transmittance=saturate(far_value.transmittance/near_value.transmittance);
            value.radiance=max(far_value.radiance-near_value.radiance,0.0)/near_value.transmittance;
        }
        else value=VmColumnInterval(column,near_depth,far_depth,basis);
        result.radiance+=value.radiance*weight; result.transmittance+=value.transmittance*weight;
        sum_weight+=weight;
    }
    if(sum_weight>0.0) { result.radiance/=sum_weight; result.transmittance/=sum_weight; }
    else result=VmColumnInterval(clamp(int2(round(coordinate)),int2(0,0),int2(VmFroxelSize.xy)-1),near_depth,far_depth,basis);
    // Match HsSampleVolumetricTransport: the aerial term of this sub-interval is
    // its camera-to-far transport divided by the camera-to-near prefix.
    const HsVolumetricTransport aerial_near=VmAerialAlongRay(basis.ray,near_depth);
    HsVolumetricTransport aerial=VmAerialAlongRay(basis.ray,far_depth);
    if(aerial_near.transmittance>=0.001)
    {
        aerial.radiance=max(aerial.radiance-aerial_near.radiance,0.0)/aerial_near.transmittance;
        aerial.transmittance=saturate(aerial.transmittance/aerial_near.transmittance);
    }
    else aerial=HsVolumetricIdentity();
    return VmCompose(result,aerial);
}
float3 HsApplyVolumetricTransport(float3 scene_linear_radiance,HsVolumetricTransport transport)
{
    return transport.radiance+transport.transmittance*scene_linear_radiance;
}
#endif
