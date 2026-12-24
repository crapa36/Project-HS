#ifndef HS_VFX_EMITTERS_HLSLI
#define HS_VFX_EMITTERS_HLSLI
// Every authored effect is drawn by this one shader pair; emitters differ only in data.
#include "vfx_motion.hlsli"
#include "vfx_materials_air.hlsli"
#include "vfx_materials_ground.hlsli"

// One pixel shader per layer, so each carries only the materials it can draw.
VfxShade VfxShadeElement(VfxFragment at, uint drawn_layer)
{
    switch (at.e.material)
    {
#define HS_VFX_ENTRY(name, layer) case VfxMaterial##name: \
        if (VfxLayer##layer == drawn_layer) return VfxShade##name(at); \
        return VfxNoShade();
    HS_VFX_MATERIALS(HS_VFX_ENTRY)
#undef HS_VFX_ENTRY
    default: return VfxNoShade();
    }
}

// Metres from the element back to the scene; what covers the ground element is counted as part of the ground.
float VfxClearance(VfxEmitterOutput input, bool on_ground)
{
    const int2 pixel = HsSurfacePixel(input.Position.xy * ScreenSize.zw);
    const float depth = SurfaceDepth.Load(int3(pixel, 0));
    if (depth <= 0.0) return 1.0e6;
    const float3 scene = HsReconstructSurfaceRelative(HsSurfaceRasterUv(pixel), depth) + SurfaceViewOrigin.xyz;
    float clearance = dot(scene - input.World, CameraForwardSoftness.xyz);
    if (on_ground)
        clearance += (HsUnpackSurfaceMetadata(GBufferMetadata.Load(int3(pixel, 0))).y & HsSurfaceFoliageGrass) != 0u
            ? kVfxGrassCover : kVfxReliefCover;
    return clearance;
}

float4 VfxShadePixel(VfxEmitterOutput input, HsSixWayLight light, uint drawn_layer)
{
    const float clearance = VfxClearance(input, drawn_layer <= VfxLayerGroundMark);
    if (clearance <= 0.0) discard;
    VfxFragment at;
    at.e = VfxEmitters[input.Emitter];
    at.p = input.Local.xy;
    at.r = length(at.p);
    at.span = input.Local.z;
    at.x = saturate(input.Local.w);
    at.time = at.e.age;
    at.seed = input.Random.xy * 7.0;
    at.random = input.Random;
    at.light = light;
    const VfxShade shade = VfxShadeElement(at, drawn_layer);
    const float visible = saturate(clearance / (shade.softness > 0.0 ? shade.softness : 0.15));
    const float alpha = saturate(shade.alpha) * visible;
    const float3 emission = shade.emission * visible;
    if (max(alpha, max(emission.r, max(emission.g, emission.b))) < 0.0005) discard;
    return float4((emission + shade.lit * alpha) * input.Transmittance, alpha);
}

float4 VfxScorchPS(VfxEmitterOutput input) : SV_Target0 { return VfxShadePixel(input, (HsSixWayLight)0, VfxLayerScorch); }
float4 VfxGroundMarkPS(VfxEmitterOutput input) : SV_Target0 { return VfxShadePixel(input, (HsSixWayLight)0, VfxLayerGroundMark); }
float4 VfxSmokePS(VfxSmokeOutput input) : SV_Target0 { return VfxShadePixel(input.element, input.light, VfxLayerSmoke); }
float4 VfxSolidPS(VfxEmitterOutput input) : SV_Target0 { return VfxShadePixel(input, (HsSixWayLight)0, VfxLayerSolid); }
float4 VfxFlamePS(VfxEmitterOutput input) : SV_Target0 { return VfxShadePixel(input, (HsSixWayLight)0, VfxLayerFlame); }
float4 VfxHaloPS(VfxEmitterOutput input) : SV_Target0 { return VfxShadePixel(input, (HsSixWayLight)0, VfxLayerHalo); }
float4 VfxLightPS(VfxEmitterOutput input) : SV_Target0 { return VfxShadePixel(input, (HsSixWayLight)0, VfxLayerLight); }
#endif
