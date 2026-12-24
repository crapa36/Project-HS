#ifndef HS_VFX_EMITTERS_HLSLI
#define HS_VFX_EMITTERS_HLSLI
// Every authored effect is drawn by this one shader pair; emitters differ only in data.
#include "vfx_motion.hlsli"
#include "vfx_materials_air.hlsli"
#include "vfx_materials_ground.hlsli"

VfxShade VfxShadeElement(VfxFragment at)
{
    switch (at.e.material)
    {
#define HS_VFX_ENTRY(name, layer) case VfxMaterial##name: return VfxShade##name(at);
    HS_VFX_MATERIALS(HS_VFX_ENTRY)
#undef HS_VFX_ENTRY
    default: return VfxNoShade();
    }
}

float4 VfxEmitterPS(VfxEmitterOutput input) : SV_Target0
{
    VfxFragment at;
    at.e = VfxEmitters[PassValue];
    at.p = input.Local.xy;
    at.r = length(at.p);
    at.span = input.Local.z;
    at.x = saturate(input.Local.w);
    at.time = at.e.age;
    at.seed = input.Random.xy * 7.0;
    at.random = input.Random;
    at.world = input.World;
    VfxShade shade = VfxShadeElement(at);

    shade.alpha = saturate(shade.alpha);
    const HsSurfaceSample surface = HsLoadSurface(input.Position.xy * ScreenSize.zw);
    if (HsSurfaceValid(surface))
    {
        const float scene_depth = dot(HsSurfaceWorldPosition(surface) - CameraTime.xyz, CameraForwardSoftness.xyz);
        const float clearance = scene_depth - dot(input.World - CameraTime.xyz, CameraForwardSoftness.xyz);
        // Ground elements accept the grass and relief standing on the surface they cover.
        const float cover = (surface.metadata.y & HsSurfaceFoliageGrass) != 0u ? 1.5 : 0.45;
        const float visible = shade.softness > 0.0 ? saturate(clearance / shade.softness) : saturate((clearance + cover) / 0.15);
        shade.emission *= visible;
        shade.alpha *= visible;
    }
    if (max(shade.alpha, max(shade.emission.r, max(shade.emission.g, shade.emission.b))) < 0.0005) discard;
    return float4(HsFogEmission(shade.emission + shade.lit * shade.alpha, input.World, input.Position.xy), shade.alpha);
}
#endif
