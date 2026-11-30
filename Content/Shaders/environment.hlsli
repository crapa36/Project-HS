// Environment colors use sRGB views; the Gaussian terrain source stays linear.
#include "material_surface.hlsli"
#include "bsdf_metallic_roughness.hlsli"
#include "light_list.hlsli"
#include "probe_ibl.hlsli"
#include "local_probe_sampling.hlsli"
Texture2D<float4> EnvironmentBrdfLut : register(t4, space2);
Texture2DArray<float4> RockBase : register(t5, space2);
Texture2DArray<float4> RockSurface : register(t6, space2);
Texture2DArray<float4> RockNormal : register(t7, space2);
Texture2DArray<float4> RockDetail : register(t8, space2);
Texture2DArray<float4> BarkBase : register(t9, space2);
Texture2DArray<float4> BarkSurface : register(t10, space2);
Texture2DArray<float4> BarkNormal : register(t11, space2);
Texture2DArray<float4> BarkDetail : register(t12, space2);
Texture2DArray<float4> GrassBase : register(t13, space2);
Texture2DArray<float4> GrassNormal : register(t14, space2);
Texture2DArray<float> GrassRoughness : register(t15, space2);
Texture2DArray<float4> LeafBase : register(t16, space2);
Texture2DArray<float4> LeafNormal : register(t17, space2);
Texture2DArray<float> LeafRoughness : register(t18, space2);
Texture2DArray<float2> MeadowWaterNormal : register(t20, space2);
Texture2D<float4> GBufferMaterial : register(t21, space2);
Texture2D<float2> GBufferMotion : register(t22, space2);
SamplerState EnvironmentWrap : register(s3);
SamplerState FoliageClamp : register(s4);
uint EnvHash(uint x) { x ^= x >> 16; x *= 0x7feb352d; x ^= x >> 15; x *= 0x846ca68b; return x ^ (x >> 16); }
uint EnvCell(float2 p, uint seed) { return EnvHash(asuint((int)p.x) ^ EnvHash(asuint((int)p.y)) ^ seed); }
float3 EnvDecode(float2 rg) { float2 xy=rg*2-1; return float3(xy,sqrt(saturate(1-dot(xy,xy)))); }
float3 EnvRNM(float3 n,float3 d) { float3 t=n+float3(0,0,1),u=d*float3(-1,-1,1); return normalize(t*dot(t,u)/max(t.z,0.001)-u); }
struct EnvMaterial { float3 color; float3 normal; float3 detail; float roughness; float ao; float height; };
#ifndef HS_GENERATED_ENVIRONMENT_MATERIAL
// The generic PSOs retain the same context contract as authored material PSOs.
HsMaterialSurface HsMaterialEvaluateSurface(HsMaterialContext ctx)
{
    HsMaterialSurface material = (HsMaterialSurface)0;
    material.base_color = ctx.sampled_base_color;
    material.normal = ctx.normal;
    material.roughness = saturate(ctx.sampled_roughness * ctx.roughness_scale);
    material.metallic = ctx.metallic;
    material.ao = ctx.sampled_ao;
    material.opacity = ctx.sampled_alpha;
    material.normal_is_world = false;
    return material;
}
float HsMaterialEvaluateOpacity(HsMaterialContext ctx) { return ctx.sampled_alpha; }
#endif
EnvMaterial EnvOpaque(float2 uv,float2 dx,float2 dy,uint layer,bool rock,float distanceToEye)
{
    EnvMaterial m=(EnvMaterial)0;
    float3 p=float3(uv,layer);
    m.color=rock?RockBase.SampleGrad(EnvironmentWrap,p,dx,dy).rgb:BarkBase.SampleGrad(EnvironmentWrap,p,dx,dy).rgb;
    float2 ra=rock?RockSurface.SampleGrad(EnvironmentWrap,p,dx,dy).rg:BarkSurface.SampleGrad(EnvironmentWrap,p,dx,dy).rg;
    float3 n=EnvDecode(rock?RockNormal.SampleGrad(EnvironmentWrap,p,dx,dy).rg:BarkNormal.SampleGrad(EnvironmentWrap,p,dx,dy).rg);
    float3 d=EnvDecode(rock?RockDetail.SampleGrad(EnvironmentWrap,p,dx,dy).rg:BarkDetail.SampleGrad(EnvironmentWrap,p,dx,dy).rg);
    m.normal=EnvRNM(n,normalize(lerp(float3(0,0,1),d,1-smoothstep(35,55,distanceToEye))));
    m.roughness=ra.x;m.ao=ra.y;
    return m;
}
void EnvironmentLodClip(SceneOutput input)
{
    if(((input.Mesh<16 || input.Mesh>19) && input.Mesh!=21) || (input.EnvironmentFlags&0x10000)==0) return;
    // Both LOD surfaces use the same coverage decision at a raster sample,
    // even when decimation changes their interpolated world positions.
    uint2 cell=(uint2)input.Position.xy;
    uint hash=EnvHash(cell.x^EnvHash(cell.y));
    float sampleValue=(hash&0xffffff)/16777216.0;
    bool below=sampleValue<saturate(input.EnvironmentFade);
    bool complement=(input.EnvironmentFlags&0x20000)!=0;
    clip(below!=complement?1.0:-1.0);
}
static const float4 GrassRects[30] = {
float4(48,48,690,575),
float4(834,48,676,538),
float4(834,682,631,463),
float4(48,719,605,377),
float4(48,1192,540,573),
float4(1606,48,355,564),
float4(1561,708,419,555),
float4(684,1359,428,555),
float4(1208,1359,459,512),
float4(1763,1359,203,500),
float4(48,48,481,325),
float4(48,469,183,470),
float4(48,1035,275,454),
float4(327,469,191,450),
float4(419,1015,403,442),
float4(419,1553,364,441),
float4(48,1585,177,412),
float4(879,1553,226,404),
float4(614,469,171,387),
float4(881,48,215,369),
float4(881,513,218,360),
float4(1192,48,330,342),
float4(625,48,106,320),
float4(918,969,166,318),
float4(1180,969,119,306),
float4(1195,486,259,295),
float4(1618,48,280,290),
float4(1618,434,158,277),
float4(1550,807,168,276),
float4(1872,434,93,273)
};
static const uint GrassPages[30] = {0,0,0,0,0,0,0,0,0,0,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1};
static const float4 LeafRects[18] = {
float4(48,48,737,525),
float4(881,48,688,439),
float4(881,583,609,470),
float4(48,669,591,372),
float4(48,1137,589,498),
float4(733,1149,453,584),
float4(1282,1149,432,570),
float4(48,48,569,458),
float4(713,48,565,491),
float4(48,602,547,523),
float4(1374,48,547,455),
float4(1374,599,533,540),
float4(691,635,484,515),
float4(48,1221,493,515),
float4(1271,1235,502,304),
float4(637,1246,483,443),
float4(48,48,446,453),
float4(1586,583,397,404)
};
static const uint LeafPages[18] = {0,0,0,0,0,0,0,1,1,1,1,1,1,1,1,1,2,0};
// Group lists keep a single leaf species on every canopy instance.
// One packed list (maple [0,3), oak [3,7), oval [7,18)) costs a single indexed fetch per corner.
static const uint FoliageSpeciesEntries[18]={0,9,11, 2,4,7,12, 1,3,5,6,8,10,13,14,15,16,17};
uint FoliageEntry(uint mesh,uint seed_hash,uint seed,uint card)
{
    uint h=EnvHash(seed+card*137);
    if(mesh==19) return h%30;
    uint species=seed_hash%3;
    return FoliageSpeciesEntries[species==0?h%3:species==1?3+h%4:7+h%11];
}
// Per-card terms of a mesh 17/19 foliage card. A card is six consecutive
// vertices, so the visibility resolve prepares them once per triangle; the
// raster VS and the resolve share these exact expressions.
struct HsFoliageCard
{
    uint entry;
    float sine_angle, cosine_angle, height, aspect;
    float3 center, tangent;
};
HsFoliageCard HsPrepareFoliageCard(uint mesh,uint seed,uint card)
{
    HsFoliageCard result;
    // The card-angle random and the leaf species share one seed hash.
    const uint seed_hash=EnvHash(seed);
    result.entry=FoliageEntry(mesh,seed_hash,seed,card);
    float angle=card*2.399963+((seed_hash&0xffffff)/16777216.0)*6.2831853;
    sincos(angle,result.sine_angle,result.cosine_angle);
    result.tangent=float3(result.cosine_angle,0,result.sine_angle);
    const float4 rect=mesh==19?GrassRects[result.entry]:LeafRects[result.entry];
    result.aspect=rect.z/rect.w;
    result.height=mesh==19?0.65:0.68;
    result.center=mesh==19?float3(0,-0.5,0):float3(result.cosine_angle*0.28,0.18+(card%3)*0.22,result.sine_angle*0.28);
    return result;
}
// Corner table {(0,0),(1,0),(0,1),(0,1),(1,0),(1,1)} as bit masks: no indexed constant fetch.
float2 HsFoliageCornerUv(uint corner) { return float2(float((0x32u>>corner)&1u),float((0x2Cu>>corner)&1u)); }
void HsFoliageCardVertex(inout SceneInput input,uint corner,HsFoliageCard card,out uint entry)
{
    const float2 uv=HsFoliageCornerUv(corner);
    entry=card.entry;
    input.Position=card.center+card.tangent*((uv.x-0.5)*card.height*card.aspect)+float3(0,uv.y*card.height,0);
    input.Normal=float3(-card.sine_angle,0,card.cosine_angle); input.Tangent=float4(card.tangent,-1);
    input.Uv=float2(uv.x,1-uv.y);
}
void EnvironmentVertex(inout SceneInput input,InstanceData instance,uint vertex,uint seed,out uint entry)
{
    uint mesh=instance.Mesh&255;entry=0;
    if((instance.Mesh&0x10000)!=0) {entry=input.Material;return;}
    if(mesh!=16 && mesh!=17 && mesh!=19) return;
    uint card=vertex/6,corner=vertex%6;
    if(mesh==16)
    {
        const float2 uv=HsFoliageCornerUv(corner);
        float u=(card+uv.x)/6.0,theta=u*6.2831853;float radius=lerp(0.36,0.21,uv.y);
        input.Position=float3(cos(theta)*radius,uv.y-0.5,sin(theta)*radius);
        input.Normal=normalize(float3(cos(theta),0.15,sin(theta)));
        input.Tangent=float4(-sin(theta),0,cos(theta),-1);
        input.Uv=float2(u*max(1,round(3.14159265*0.57*(instance.Scale.x+instance.Scale.z)*0.5)),uv.y*instance.Scale.y);
        return;
    }
    HsFoliageCardVertex(input,corner,HsPrepareFoliageCard(mesh,seed,card),entry);
}
Texture2D<float4> SceneAmbientOcclusion : register(t5, space9);
Texture2D<float> SceneContactShadow : register(t6, space9);

float HsSpecularOcclusion(float no_v, float ao, float roughness)
{
    return saturate(pow(max(no_v + ao, 1e-4), exp2(-16.0 * roughness - 1.0)) - 1.0 + ao);
}
float3 HsMultiBounceAo(float ao, float3 albedo)
{
    const float3 a = 2.0404 * albedo - 0.3324;
    const float3 b = -4.7951 * albedo + 0.6417;
    const float3 c = 2.7552 * albedo + 0.6903;
    return max(ao.xxx, ((ao * a + b) * ao + c) * ao);
}

// The no-probe fallback is one linear hemispherical sky for every lobe.
static const float3 HsFallbackSkyBottom=float3(0.055,0.065,0.045);
static const float3 HsFallbackSkyTop=float3(0.24,0.31,0.42);
float3 EnvironmentSkyRadiance(float3 direction)
{
    return ProbeOptions.w>0.0 ? HsProbeRadiance(direction) :
        lerp(HsFallbackSkyBottom,HsFallbackSkyTop,saturate(direction.y*0.5+0.5));
}

float3 HsSceneProbeRadiance(float3 world,float3 direction,HsLocalProbeBlend blend)
{
#ifdef HS_LOCAL_PROBE_CAPTURE
    return HsProbeRadiance(direction);
#else
    return HsLocalProbeRadiance(world,direction,blend);
#endif
}
float3 HsSceneProbeIrradiance(float3 world,float3 normal)
{
#ifdef HS_LOCAL_PROBE_CAPTURE
    return RenderOptions.w>0.0 ? HsLocalProbeIrradiance(world,normal) : HsProbeIrradiance(normal);
#else
    return HsLocalProbeIrradiance(world,normal);
#endif
}
void EnvironmentIndirectLightingComponents(bool diffuse_consumed,HsSurfaceClosure closure, float3 world,
    float base_fresnel_override, bool indirect_diffuse_enabled, bool indirect_specular_enabled,
    HsBsdfDirectView prepared, float3 bent_normal,
    out float3 ambient_diffuse, out float3 ambient_specular)
{
#ifdef HS_CAPTURE_TRANSLUCENCY_DIAGNOSTICS
    HsTranslucencyDiagnosticsAdd(19u);
    if(IndirectArguments.Load(28u)!=0u)
    { HsTranslucencyDiagnosticsAdd(26u); ambient_diffuse=0.0; ambient_specular=0.0; return; }
#endif
    float3 v=prepared.view;
    float3 n=prepared.normal,base=closure.base_color;
    float3 irr_n=(dot(bent_normal,n)>0.0 && HsBsdfThinTransmissionWeight(closure)<=0.0) ? normalize(bent_normal) : n;
    float nv=prepared.no_v;
    float ao=saturate(closure.ao);
    float3 diffuse_ao=HsMultiBounceAo(ao,base);
    float metallic=saturate(closure.metallic),dielectric=1-metallic;
    float3 F0=prepared.f0;
    ambient_diffuse=0.0;
    ambient_specular=0.0;
    [branch] if(HsBsdfCanUseCoatedIbl(closure))
    {
        // The sampled lobe rejects a non-facing view; positive grazing uses the validated LUT.
        if(nv<=0.0) return;
#ifdef HS_CAPTURE_TRANSLUCENCY_DIAGNOSTICS
        HsTranslucencyDiagnosticsAdd(28u);
#endif
        const float roughness=saturate(closure.roughness),coat_roughness=saturate(closure.coat_roughness);
        const float lut_no_v=sqrt(saturate(nv));
        const float4 base_dfg=EnvironmentBrdfLut.SampleLevel(LinearClamp,float2(lut_no_v,roughness),0);
        const float2 coat_dfg=EnvironmentBrdfLut.SampleLevel(LinearClamp,float2(lut_no_v,coat_roughness),0).xy;
        float3 diffuse_factor,base_specular_factor; float coat_specular_factor;
        HsBsdfCoatedIblFactors(closure,nv,base_dfg,coat_dfg,base_fresnel_override,
            prepared.f0,prepared.coat_entry,
            diffuse_factor,base_specular_factor,coat_specular_factor);
        const float3 kernel=diffuse_consumed?HsBsdfCoatedDiffuseKernel(closure.coat_weight):0.0;
        const float3 sky_bottom=HsFallbackSkyBottom,sky_top=HsFallbackSkyTop;
        const float3 reflected=reflect(-v,n);
        float3 base_sky,coat_sky,irradiance;
        float sky_spec_occ=1.0;
        if(ProbeOptions.w>0.0)
        {
#ifdef HS_LOCAL_PROBE_CAPTURE
            base_sky=HsProbePrefiltered(reflected,roughness);
            coat_sky=HsProbePrefiltered(reflected,coat_roughness);
            irradiance=0.0;
            if(diffuse_consumed)
            {
                irradiance=RenderOptions.w>0.0 ?
                    HsLocalProbeIrradiance(world,irr_n,kernel) : HsProbeIrradiance(irr_n,kernel);
                if(RenderOptions.w>0.0)
                    sky_spec_occ=lerp(1.0,saturate(HsBsdfLuminance(irradiance)/max(HsBsdfLuminance(HsProbeIrradiance(irr_n,kernel)),1e-4)),0.85);
            }
            base_sky*=sky_spec_occ;
            coat_sky*=sky_spec_occ;
#else
            HsLocalProbeEvaluateIbl(world,irr_n,reflected,float2(roughness,coat_roughness),
                coat_specular_factor>0.0,diffuse_consumed,indirect_specular_enabled,indirect_diffuse_enabled,kernel,
                base_sky,coat_sky,irradiance);
#endif
            irradiance*=HsBsdfInvPi;
        }
        else
        {
            const float sky_t=saturate(reflected.y*.5+.5);
            base_sky=lerp(sky_bottom,sky_top,lerp(sky_t,.5,roughness*roughness));
            coat_sky=lerp(sky_bottom,sky_top,lerp(sky_t,.5,coat_roughness*coat_roughness));
            irradiance=(sky_bottom+sky_top)*(.5*kernel.x)+(sky_top-sky_bottom)*(irr_n.y*kernel.y/3.0);
        }
        const float bent_align=lerp(0.65,1.0,saturate(dot(reflected,irr_n)*0.5+0.5));
        const float spec_ao_base=HsSpecularOcclusion(nv,ao,roughness)*bent_align;
        const float spec_ao_coat=HsSpecularOcclusion(nv,ao,coat_roughness)*bent_align;
        if(diffuse_consumed)ambient_diffuse=diffuse_factor*irradiance*diffuse_ao;
        ambient_specular=base_specular_factor*base_sky*spec_ao_base+coat_specular_factor*coat_sky*spec_ao_coat;
        return;
    }
    if(closure.coat_weight>0.0 || closure.anisotropy!=0.0 ||
       (closure.sheen_weight>0.0 && any(closure.sheen_color>0.0)))
    {
        // Use the existing matched mixture and its exact sample sequence;
        // component separation changes neither PDFs nor null-sample accounting.
#ifdef HS_CAPTURE_TRANSLUCENCY_DIAGNOSTICS
        HsTranslucencyDiagnosticsAdd(20u);
        uint valid_work_samples=0u;
#endif
        const uint sample_count=32u;
        const bool local_diffuse=ProbeOptions.w>0.0 && diffuse_consumed && indirect_diffuse_enabled;
        const bool local_specular=ProbeOptions.w>0.0 && indirect_specular_enabled;
        const bool baseline_needed=!local_specular || (diffuse_consumed && !local_diffuse);
#ifdef HS_LOCAL_PROBE_CAPTURE
        const HsLocalProbeBlend local_probe_blend=(HsLocalProbeBlend)0;
        const float3 diffuse_field=local_diffuse?HsSceneProbeIrradiance(world,irr_n)*HsBsdfInvPi:0;
#else
        // One grid cell lookup serves both the specular blend and the diffuse field.
        HsProbeGridCell sampled_probe_cell=(HsProbeGridCell)0;
        if(local_specular || local_diffuse) sampled_probe_cell=HsLocateProbeCell(world);
        HsLocalProbeBlend local_probe_blend=(HsLocalProbeBlend)0;
        local_probe_blend.global_weight=1;
        if(local_specular) local_probe_blend=HsLocalProbePrepareBlend(world,sampled_probe_cell);
        const float3 diffuse_field=local_diffuse?HsLocalProbeIrradiance(sampled_probe_cell,irr_n,1.0.xxx)*HsBsdfInvPi:0;
#endif
        // The oriented closure's direct view supplies the sampler's frame and Smith terms.
        const HsBsdfSamplingContext bsdf_sampling=HsBsdfPrepareSamplingView(closure,prepared);
        [loop] for(uint index=0u;index<sample_count;++index)
        {
            float u_lobe=frac((float(index)+0.5)*0.6180339887498948482);
            float2 u_dir=float2((float(index)+0.5)/float(sample_count),
                float(HsBsdfReverseBits(index))*2.3283064365386962890625e-10);
            HsBsdfSampleResult sample=HsBsdfSamplePrepared(closure,v,bsdf_sampling,u_lobe,u_dir);
            if(!sample.valid || sample.pdf<=0.0) continue;
#ifdef HS_CAPTURE_TRANSLUCENCY_DIAGNOSTICS
            ++valid_work_samples;
#endif
            float3 sample_diffuse,sample_specular;
            HsBsdfEvaluateComponentsOpticalView(closure,v,n,sample.wi,
                base_fresnel_override,prepared,sample_diffuse,sample_specular);
            float3 baseline_sky=0.0;
            [branch] if(baseline_needed) baseline_sky=EnvironmentSkyRadiance(sample.wi);
            const float3 local_sky=local_specular ?
                HsSceneProbeRadiance(world,sample.wi,local_probe_blend) : 0.0;
            // The local diffuse field is constant over the samples, so it scales the sum once after the loop.
            const float3 diffuse_sky=local_diffuse ? 1.0.xxx : baseline_sky;
            float3 specular_sky=local_specular ? local_sky : baseline_sky;
            float3 weight=abs(dot(n,sample.wi))/sample.pdf;
            if(diffuse_consumed)ambient_diffuse+=sample_diffuse*diffuse_sky*weight;
            ambient_specular+=sample_specular*specular_sky*weight;
        }
#ifdef HS_CAPTURE_TRANSLUCENCY_DIAGNOSTICS
        // Publish per-invocation totals instead of serializing every sample on global atomics.
        HsTranslucencyDiagnosticsAdd(21u,sample_count);
        HsTranslucencyDiagnosticsAdd(22u,valid_work_samples);
        HsTranslucencyDiagnosticsAdd(23u,sample_count-valid_work_samples);
#endif
        const float inv_samples=rcp(float(sample_count));
        if(local_diffuse) ambient_diffuse*=diffuse_field;
        ambient_diffuse*=diffuse_ao*inv_samples;
        ambient_specular*=HsSpecularOcclusion(nv,ao,saturate(closure.roughness))*inv_samples;
        return;
    }
#ifdef HS_CAPTURE_TRANSLUCENCY_DIAGNOSTICS
    HsTranslucencyDiagnosticsAdd(24u);
#endif
    float thinWeight=HsBsdfThinTransmissionWeight(closure);
#ifndef HS_LOCAL_PROBE_CAPTURE
    HsProbeGridCell basic_probe_cell=(HsProbeGridCell)0;
    if(ProbeOptions.w>0.0 && (indirect_specular_enabled || (diffuse_consumed && indirect_diffuse_enabled)))
        basic_probe_cell=HsLocateProbeCell(world);
    const bool paired_irradiance=diffuse_consumed && thinWeight>0.0 && ProbeOptions.w>0.0 && indirect_diffuse_enabled;
    float3 front_irradiance=0,back_irradiance=0;
    if(paired_irradiance)
        HsLocalProbeIrradiancePair(basic_probe_cell,n,front_irradiance,back_irradiance);
#endif
    float sky_spec_occ=1.0;
    if(diffuse_consumed)
    {
        const float3 irradiance=ProbeOptions.w>0.0 ?
#ifdef HS_LOCAL_PROBE_CAPTURE
            HsSceneProbeIrradiance(world,irr_n)*HsBsdfInvPi :
#else
            (indirect_diffuse_enabled ? (paired_irradiance ? front_irradiance : HsLocalProbeIrradiance(basic_probe_cell,irr_n,1.0.xxx)) : HsProbeIrradiance(irr_n))*HsBsdfInvPi :
#endif
            (HsFallbackSkyBottom+HsFallbackSkyTop)*0.5+(HsFallbackSkyTop-HsFallbackSkyBottom)*irr_n.y/3.0;
        if(ProbeOptions.w>0.0)
        {
#ifdef HS_LOCAL_PROBE_CAPTURE
            if(RenderOptions.w>0.0)
                sky_spec_occ=lerp(1.0,saturate(HsBsdfLuminance(irradiance)/max(HsBsdfLuminance(HsProbeIrradiance(irr_n)*HsBsdfInvPi),1e-4)),0.85);
#endif
        }
        // Entry/exit Schlick transmission, with cosine exit average20/21.
        const float3 albedo=base*(1-HsBsdfSchlickFresnel(F0,nv))*(1-F0)*(20.0/21.0)*dielectric;
        ambient_diffuse=albedo*irradiance*diffuse_ao;
    }
    if(diffuse_consumed && thinWeight>0.0)
    {
        // A linear hemispherical sky integrates exactly over a cosine sheet
        // lobe: E[wi.y] = -2*n.y/3. Dense vegetation needs no sample loop.
        float3 backSky=ProbeOptions.w>0.0 ?
#ifdef HS_LOCAL_PROBE_CAPTURE
            HsSceneProbeIrradiance(world,-n)*HsBsdfInvPi :
#else
            (indirect_diffuse_enabled ? back_irradiance : HsProbeIrradiance(-n))*HsBsdfInvPi :
#endif
            (HsFallbackSkyBottom+HsFallbackSkyTop)*0.5-(HsFallbackSkyTop-HsFallbackSkyBottom)*n.y/3.0;
        ambient_diffuse=ambient_diffuse*(1.0-thinWeight)+HsBsdfThinTransmissionColor(closure)*
            thinWeight*backSky*diffuse_ao;
    }
    // The basic lobe uses the same sampled DFG as the authored GGX cube mips.
    float2 AB=EnvironmentBrdfLut.SampleLevel(LinearClamp,
        float2(sqrt(saturate(nv)),saturate(closure.roughness)),0).xy;
    float3 reflected=reflect(-v,n);float skyT=lerp(saturate(reflected.y*0.5+0.5),0.5,closure.roughness*closure.roughness);
    float3 sky=ProbeOptions.w>0.0 ?
#ifdef HS_LOCAL_PROBE_CAPTURE
        HsProbePrefiltered(reflected,saturate(closure.roughness))*sky_spec_occ :
#else
        (indirect_specular_enabled ? HsLocalProbePrefiltered(world,basic_probe_cell,reflected,saturate(closure.roughness))*sky_spec_occ :
            HsProbePrefiltered(reflected,saturate(closure.roughness))) :
#endif
        lerp(HsFallbackSkyBottom,HsFallbackSkyTop,skyT);
    const float3 integrated_fresnel=base_fresnel_override>=0.0 ?
        lerp(F0*AB.x+AB.y,saturate(base_fresnel_override).xxx*(AB.x+AB.y),saturate(closure.solid_transmission_weight)) :
        F0*AB.x+AB.y;
    const float spec_ao=HsSpecularOcclusion(nv,ao,saturate(closure.roughness))*lerp(0.65,1.0,saturate(dot(reflected,irr_n)*0.5+0.5));
    ambient_specular=sky*integrated_fresnel*spec_ao*(1.0-thinWeight);
}

// The closure is already oriented to prepared.view at the shading entry point.
void EnvironmentLightingComponents(bool diffuse_consumed,HsSurfaceClosure closure, float3 world,
    uint direct_light_mask, float visibility,
    float base_fresnel_override, HsBsdfDirectView prepared, float3 bent_normal,
    out float3 diffuse, out float3 specular, out float3 ambient_specular, out float3 ambient_diffuse)
{
#ifdef HS_CAPTURE_TRANSLUCENCY_DIAGNOSTICS
    HsTranslucencyDiagnosticsAdd(25u);
#endif
    HsLightListEvaluateComponentsForView(closure,world,visibility,
        direct_light_mask,false,base_fresnel_override,prepared,diffuse,specular);
    EnvironmentIndirectLightingComponents(diffuse_consumed,closure,world,base_fresnel_override,
        LightingOptions.z>0.0,LightingOptions.w>0.0,prepared,bent_normal,ambient_diffuse,ambient_specular);
    diffuse+=ambient_diffuse;
    specular+=ambient_specular;
}

void EnvironmentLightingComponents(bool diffuse_consumed,HsSurfaceClosure closure, float3 world,
    uint direct_light_mask, float visibility,
    float base_fresnel_override, HsBsdfDirectView prepared, out float3 diffuse, out float3 specular, out float3 ambient_specular,
    out float3 ambient_diffuse)
{
    EnvironmentLightingComponents(diffuse_consumed,closure,world,direct_light_mask,visibility,
        base_fresnel_override,prepared,prepared.normal,diffuse,specular,ambient_specular,ambient_diffuse);
}

void EnvironmentLightingComponents(bool diffuse_consumed,HsSurfaceClosure closure, float3 world, float3 v,
    uint direct_light_mask, float visibility,
    float base_fresnel_override, float3 bent_normal,
    out float3 diffuse, out float3 specular, out float3 ambient_specular, out float3 ambient_diffuse)
{
    const float3 normalized_view=normalize(v);
    const HsSurfaceClosure oriented=HsBsdfOrientThinSurface(closure,normalized_view);
    const HsBsdfDirectView prepared=HsBsdfPrepareDirectView(oriented,normalized_view,normalize(oriented.normal));
    EnvironmentLightingComponents(diffuse_consumed,oriented,world,direct_light_mask,visibility,
        base_fresnel_override,prepared,bent_normal,diffuse,specular,ambient_specular,ambient_diffuse);
}

void EnvironmentLightingComponents(bool diffuse_consumed,HsSurfaceClosure closure, float3 world, float3 v,
    uint direct_light_mask, float visibility,
    float base_fresnel_override, out float3 diffuse, out float3 specular, out float3 ambient_specular,
    out float3 ambient_diffuse)
{
    EnvironmentLightingComponents(diffuse_consumed,closure,world,v,direct_light_mask,visibility,
        base_fresnel_override,closure.normal,diffuse,specular,ambient_specular,ambient_diffuse);
}

void EnvironmentLightingComponents(HsSurfaceClosure closure,float3 world,float visibility,
    float base_fresnel_override,out float3 diffuse,out float3 specular,out float3 ambient_specular,
    out float3 ambient_diffuse)
{
    EnvironmentLightingComponents(true,closure,world,normalize(CameraTime.xyz-world),
        HsLightDirectionalMask,visibility,base_fresnel_override,
        diffuse,specular,ambient_specular,ambient_diffuse);
}
