#ifndef HS_DEFERRED_SURFACE_HLSLI
#define HS_DEFERRED_SURFACE_HLSLI

// Include after FrameConstants, compact surface resources, and the generated
// deferred evaluators. This reconstructs the authored closure without sampling
// author textures again. All consumers receive the same resolved decal Surface;
// its emission is appended after authored sidecars, exactly once.

#include "decal_surface_abi.hlsli"
Texture2D<float4> HsDecalSurfaceEmission : register(HS_DECAL_JOIN(t,HS_DECAL_EMISSION_REGISTER), HS_DECAL_JOIN(space,HS_DECAL_SPACE));
HsSurfaceClosure HsApplyDecalSurfaceEmission(HsSurfaceClosure closure,uint2 activePixel)
{
    // Empty frames retain capacity but do not write or read the export images.
    if(VfxDecalCount.x>0u)
        closure.emission+=HsDecalSurfaceEmission.Load(int3(activePixel,0)).rgb;
    return closure;
}

// This auxiliary is exactly the environment-specular term included in opaque
// lighting. SSR subtracts it once before composing its replacement.
float4 HsDeferredEnvironmentSpecular(float3 ambient_specular)
{
    return float4(ambient_specular,1.0);
}

void HsConditionDeferredClosure(inout HsSurfaceClosure closure, uint2 metadata, float liquid_film,
    float3 view, float normal_variance)
{
    if ((metadata.y & (HsSurfaceFoliageLeaf | HsSurfaceFoliageGrass)) != 0u && closure.transmission_weight == 0.0)
    {
        const float greenness = saturate((closure.base_color.g - max(closure.base_color.r, closure.base_color.b) * 0.85) * 4.5);
        closure.transmission_weight = 0.30 * greenness;
        closure.transmission_color = float3(0.78, 1.00, 0.46);
    }
    if (HsBsdfThinTransmissionWeight(closure) == 0.0)
    {
        if (normal_variance > 0.0)
            closure.roughness = sqrt(saturate(closure.roughness * closure.roughness + normal_variance * 0.35));
        if (liquid_film > 0.001)
            HsApplyLiquidFilm(closure, liquid_film);
    }
    if (HsSurfaceModel(metadata) == HsSurfaceModelEnvironment)
    {
        // Fold the visible surface's shading normal toward the camera at grazing angles.
        const float normal_shift = 0.06 - 2.0 * dot(closure.normal, view);
        if (normal_shift > 0.0 && HsBsdfThinTransmissionWeight(closure) == 0.0)
            closure.normal = normalize(closure.normal + normal_shift * view);
    }
}

#ifdef HS_GENERATED_DEFERRED_MATERIALS
HsSurfaceClosure HsReflectionDecodeClosure(uint2 metadata,float4 base,float2 packed_normal,float4 material,
    uint4 plane0,uint4 plane1,uint2 activePixel)
{
    HsSurfaceClosure closure = HsMaterialMakeSurfaceClosure(base.rgb,
        HsDecodeSurfaceNormal(packed_normal),
        material.r, material.g, material.b, 1.0, base.a);
    closure.normal_is_world = true;
    HsMaterialContext ctx = (HsMaterialContext)0;
    uint varying_mask = 0u;
    const uint environment = metadata.x - HS_ENVIRONMENT_MATERIAL_ID_BASE;
    const uint hero = metadata.x - HsCharacterMaterialIdBase;
    if (environment < HsAuthoredMaterialCount)
    {
        // The diagnostic grid terrain is produced without authored layers.
        if (!((LodClock.w & HS_FRAME_GRID_FLOOR_PROBE) != 0u && environment == 14u))
        {
            ctx.parameter_base = MaterialParameterBases[environment / 4u][environment % 4u];
            closure = HsMaterialApplyDeferredLayers(closure, ctx, environment);
            varying_mask = MaterialVaryingMasks[environment / 4u][environment % 4u];
        }
    }
    else if (HsCharacterOpaqueOrdinalValid(hero))
    {
        ctx.parameter_base = CharacterMaterialParameterBases[hero / 4u][hero % 4u];
        closure = HsHeroApplyDeferredLayers(closure, ctx, hero);
        varying_mask = CharacterMaterialVaryingMasks[hero / 4u][hero % 4u];
    }
    if (varying_mask != 0u)
    {
        closure = HsApplyMaterialSidecars(closure, varying_mask,
            MaterialSidecarOffsets[0], MaterialSidecarOffsets[1], plane0, plane1);
    }
    return HsApplyDecalSurfaceEmission(closure,activePixel);
}

HsSurfaceClosure HsReflectionLoadClosure(uint2 activePixel,uint2 metadata,float4 base,float2 packed_normal,float4 material)
{
    uint4 plane0=0u,plane1=0u;
    if(MaterialSidecarInfo.z>0u) plane0=SurfaceSidecar0.Load(int3(activePixel,0));
    if(MaterialSidecarInfo.z>1u) plane1=SurfaceSidecar1.Load(int3(activePixel,0));
    return HsReflectionDecodeClosure(metadata,base,packed_normal,material,plane0,plane1,activePixel);
}

HsSurfaceClosure HsReflectionLoadClosure(uint2 activePixel)
{
    return HsReflectionLoadClosure(activePixel,HsUnpackSurfaceMetadata(GBufferMetadata.Load(int3(activePixel,0))),
        GBufferBase.Load(int3(activePixel,0)),GBufferNormal.Load(int3(activePixel,0)),
        GBufferMaterial.Load(int3(activePixel,0)));
}
#endif

#endif
