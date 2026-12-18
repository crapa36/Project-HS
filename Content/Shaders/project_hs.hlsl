#include "render_binding_contract.hlsli"
#include "environment_wind.hlsli"
#include "shader_random.hlsli"

#include "frame_constants.hlsli"

#include "geometry_records.hlsli"
#include "material_parameters.hlsli"
#include "material_sidecar.hlsli"
#include "temporal_reconstruction.hlsli"
#include "display_transform.hlsli"
#include "volumetric_sampling.hlsli"

// Transparent transmission samples the opaque radiance before its camera
// prefix. The native frame publishes this alongside the volumetric textures.
Texture2D<float4> VmRawOpaqueHdr : register(t1, space24);

bool HsFogEnabled()
{
#ifdef HS_LOCAL_PROBE_CAPTURE
    return false;
#else
    return VmCounts.y != 0u;
#endif
}
float HsFogViewDepth(float3 world)
{
    return mul(float4(world - VmOriginNear.xyz, 0.0), VmWorldToView).z;
}
HsVolumetricTransport HsFogPrefix(float3 world, float2 pixel)
{
    if (!HsFogEnabled()) return HsVolumetricIdentity();
    return HsSampleVolumetricTransport(pixel * ScreenSize.zw, HsFogViewDepth(world));
}
float3 HsFogSurface(float3 raw, float3 world, float2 pixel)
{
    return HsApplyVolumetricTransport(raw, HsFogPrefix(world, pixel));
}
float3 HsFogEmission(float3 raw, float3 world, float2 pixel)
{
    return HsFogPrefix(world, pixel).transmittance * raw;
}

// Terrain helper defaults remain usable by standalone material consumers.
#define HS_MATERIAL_POM_STEPS uint(MaterialQualityOptions.x)
#define HS_MATERIAL_POM_REFINEMENT_STEPS uint(MaterialQualityOptions.y)
#define HS_MATERIAL_DETAIL_FADE_RANGE float2(f16tof32(asuint(MaterialQualityOptions.z) & 0xffffu), f16tof32(asuint(MaterialQualityOptions.z) >> 16u))

#ifndef HS_SURFACE_SIDECAR_PLANES
#define HS_SURFACE_SIDECAR_PLANES 0
#endif

#include "gpu_scene_tables.hlsli"
ByteAddressBuffer SkinPreviousVertices : register(t3, space3);
ByteAddressBuffer HsPreviousSceneTables : register(t4, space3);
ByteAddressBuffer SkinCurrentVertices : register(t5, space3);

struct FresnelShellGpu
{
    float4 CurrentTransform[4];
    float4 PreviousTransform[4];
    float4 Color;
    float4 Geometry;
    float4 Motion;
    float4 Signature;
    uint4 Metadata;
    uint4 Identity;
};
StructuredBuffer<FresnelShellGpu> FresnelShellCommands : register(t25, space3);

StructuredBuffer<InstanceData> Instances : register(t0);
StructuredBuffer<StaticDrawRef> StaticSceneDraws : register(t29, space3);
#include "particle_bindings.hlsli"
StructuredBuffer<float> GroundGapAngles : register(t11, space3);
StructuredBuffer<uint> DrawAliveIndices : register(t13);
RWByteAddressBuffer IndirectArguments : register(u1);
#ifdef HS_CAPTURE_TRANSLUCENCY_DIAGNOSTICS
// Diagnostic PS only: root4 is rebound to a separate bounded UAV, never the
// particle indirect buffer. Layout is paired with renderer_translucency_diagnostics_math.hpp.
void HsTranslucencyDiagnosticsAdd(uint counter,uint amount=1u)
{
    uint previous;
    IndirectArguments.InterlockedAdd(32u+counter*4u,amount,previous);
    if(previous>0xffffffffu-amount) IndirectArguments.InterlockedOr(24u,1u,previous);
}
void HsTranslucencyDiagnosticsPixel(float2 position,bool accepted)
{
    const uint width=IndirectArguments.Load(8u),height=IndirectArguments.Load(12u);
    const uint2 pixel=uint2(position);
    uint previous;
    if(any(position<0.0) || pixel.x>=width || pixel.y>=height)
    { IndirectArguments.InterlockedOr(24u,2u,previous); return; }
    const uint index=pixel.y*width+pixel.x;
    const uint words=IndirectArguments.Load(16u),capacity=IndirectArguments.Load(20u);
    if(index>=capacity || (index>>5u)>=words)
    { IndirectArguments.InterlockedOr(24u,2u,previous); return; }
    const uint mask=1u<<(index&31u);
    IndirectArguments.InterlockedOr(256u+(accepted?words*4u:0u)+(index>>5u)*4u,mask,previous);
    if((previous&mask)==0u) HsTranslucencyDiagnosticsAdd(accepted?17u:2u);
}
void HsTranslucencyDiagnosticsEntry(float2 position,uint coverage)
{ HsTranslucencyDiagnosticsAdd(0u); HsTranslucencyDiagnosticsAdd(1u,countbits(coverage)); HsTranslucencyDiagnosticsPixel(position,false); }
void HsTranslucencyDiagnosticsAccepted(float2 position,uint coverage)
{ HsTranslucencyDiagnosticsAdd(15u); HsTranslucencyDiagnosticsAdd(16u,countbits(coverage)); HsTranslucencyDiagnosticsPixel(position,true); }
#define HS_TRANSLUCENCY_DIAGNOSTICS_COVERAGE ,uint hsHeroCoverage:SV_Coverage
#define HS_TRANSLUCENCY_DIAGNOSTICS_ENTRY(position) HsTranslucencyDiagnosticsEntry(position,hsHeroCoverage)
#define HS_TRANSLUCENCY_DIAGNOSTICS_ACCEPT(position) HsTranslucencyDiagnosticsAccepted(position,hsHeroCoverage)
#define HS_TRANSLUCENCY_DIAGNOSTICS_COUNT(counter) HsTranslucencyDiagnosticsAdd(counter)
#else
#define HS_TRANSLUCENCY_DIAGNOSTICS_COVERAGE
#define HS_TRANSLUCENCY_DIAGNOSTICS_ENTRY(position)
#define HS_TRANSLUCENCY_DIAGNOSTICS_ACCEPT(position)
#define HS_TRANSLUCENCY_DIAGNOSTICS_COUNT(counter)
#endif

Texture2D<float4> GBufferBase : register(t2);
Texture2D<float2> GBufferNormal : register(t3);
Texture2D<uint> GBufferMetadata : register(t4);
Texture2D<float> SurfaceDepth : register(t0, space6);
Texture2D<float2> SurfaceHistory : register(t1, space6);
Texture2D<uint4> SurfaceSidecar0 : register(t2, space6);
Texture2D<uint4> SurfaceSidecar1 : register(t3, space6);
Texture2D<float> ShadowMap : register(t5);
Texture2D<float4> HdrColor : register(t6);
Texture2D<float4> OitAccumulation : register(t7);
Texture2D<float2> OitRevealage : register(t8);
Texture2D<float4> PostA : register(t9);
Texture2D<float4> PostB : register(t10);
Texture2D<float4> BloomHalf : register(t22, space3);
Texture2D<float4> BloomQuarter : register(t23, space3);
Texture2D<float4> BloomHalfCombined : register(t24, space3);
Texture2D<float4> TemporalInput : register(t26, space3);
Texture2D<float4> TemporalOutput : register(t27, space3);
Texture2D<float4> CompositeHdr : register(t0, space9);
Texture2D<float4> DisplayLinear : register(t1, space9);
StructuredBuffer<float> CurrentExposure : register(t2, space9);
Texture2D<float> VfxScreenReactive : register(t1, space32);
Texture2D<float4> UiTexture : register(t11);
Texture2DArray<float4> ArcherDiffuse : register(t14);
Texture2DArray<float4> ArcherNormal : register(t15);
Texture2DArray<float> VfxMasks : register(t16);
Texture2D<float4> VfxGradientLut : register(t1, space3);
Texture2DArray<float> VfxStbnScalar : register(t17, space3);
Texture2DArray<float> VfxAuthoredMask : register(t7, space3);
Texture2D<float4> MonsterBasecolor : register(t0, space1);
Texture2D<float4> MonsterEmissive : register(t1, space1);
Texture2D<float4> MonsterRam : register(t2, space1);
Texture2DArray<float4> FamilyDiffuse : register(t3, space1);
Texture2DArray<float4> FamilyNormal : register(t4, space1);
SamplerComparisonState ShadowCompare : register(s1);
SamplerState MaterialSampler : register(s2);

#include "surface_layout.hlsli"

struct SceneInput
{
    float3 Position : POSITION;
    float3 Normal : NORMAL;
    uint4 BoneIndices : BLENDINDICES;
    float4 BoneWeights : BLENDWEIGHT;
    float2 Uv : TEXCOORD;
    float4 Tangent : TANGENT;
    uint Material : MATERIAL;
    uint OpticalComponentId : OPTICAL_COMPONENT;
};

struct SceneOutput
{
    float4 Position : SV_Position;
    float3 WorldNormal : NORMAL;
    float3 WorldPosition : TEXCOORD0;
    float4 Color : COLOR0;
    nointerpolation uint Mesh : TEXCOORD1;
    float2 Uv : TEXCOORD2;
    float4 WorldTangent : TEXCOORD3;
    nointerpolation uint Material : TEXCOORD4;
    nointerpolation float Charge : TEXCOORD5;
    nointerpolation uint EnvironmentSeed : TEXCOORD6;
    float3 EnvironmentStableWorld : TEXCOORD9;
    nointerpolation uint AnimationClip : TEXCOORD10;
    nointerpolation float AnimationProgress : TEXCOORD11;
    // Projection jitter leaves z/w unchanged, so this also supplies previous device depth.
    float4 PreviousUnjitteredClipPosition : TEXCOORD12;
    nointerpolation uint MaterialId : TEXCOORD13;
    nointerpolation uint SurfaceFlags : TEXCOORD14;
    nointerpolation float HistoryConfidence : TEXCOORD15;
    nointerpolation uint RasterDrawRecordId : TEXCOORD16;
    nointerpolation uint2 InstanceKey : TEXCOORD17;
    nointerpolation uint OpticalComponentId : TEXCOORD18;
    nointerpolation uint2 MaterialBindings : TEXCOORD19;
    float4 ShadowClipDistance : SV_ClipDistance0;
};

#include "environment.hlsli"
#include "meadow_surface.hlsli"
#include "terrain_page_abi.hlsli"
#include "meadow_contact.hlsli"
#include "grass_deformation.hlsli"
#include "grass_swatches.hlsli"
#include "ground_detail_atlas.hlsli"
#define HS_TERRAIN_FOOTPRINTS(world) HsFootprints(world)
#define HS_TERRAIN_RIPPLES(world) HsRippleTilt(world)
#include "character_material.hlsli"
#include "entity_surface.hlsli"
#ifdef HS_GENERATED_ENVIRONMENT_MATERIAL
#include "environment_material.generated.hlsli"
#endif
#ifdef HS_GENERATED_DEFERRED_MATERIALS
#include "deferred_materials.generated.hlsli"
#endif
#include "deferred_surface.hlsli"

// The native temporal consumer binds the service's immutable combined table.
Texture2D<float4> LayeredTranslucencyBackground : HS_TRANSLUCENCY_SRV_REGISTER(HS_TRANSLUCENCY_SRV_BACKGROUND);
Texture2D<float> TranslucencyGuideDepth : HS_TRANSLUCENCY_SRV_REGISTER(HS_TRANSLUCENCY_SRV_GUIDE_DEPTH);
Texture2D<float2> TranslucencyGuideMotion : HS_TRANSLUCENCY_SRV_REGISTER(HS_TRANSLUCENCY_SRV_GUIDE_MOTION);
Texture2D<float2> TranslucencyGuideHistory : HS_TRANSLUCENCY_SRV_REGISTER(HS_TRANSLUCENCY_SRV_GUIDE_HISTORY);
Texture2D<float4> TranslucencyGuideClassification : HS_TRANSLUCENCY_SRV_REGISTER(HS_TRANSLUCENCY_SRV_GUIDE_CLASSIFICATION);
Texture2D<float2> TranslucencyGuideTransport : HS_TRANSLUCENCY_SRV_REGISTER(HS_TRANSLUCENCY_SRV_GUIDE_TRANSPORT);

#include "project_scene_geometry.hlsli"
#include "project_scene_surface.hlsli"
#include "project_deferred_lighting.hlsli"
#include "project_vfx_ground.hlsli"
#include "project_vfx_effects.hlsli"
#include "project_post_process.hlsli"
