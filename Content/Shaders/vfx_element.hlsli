#ifndef HS_VFX_ELEMENT_HLSLI
#define HS_VFX_ELEMENT_HLSLI
#include "vfx_emitter_abi.hlsli"

StructuredBuffer<VfxEmitter> VfxEmitters : register(t12);
Texture2D<float> VfxNoiseBasis : register(t8, space3);

struct VfxEmitterOutput
{
    float4 Position : SV_Position;
    float4 Local : TEXCOORD0; // xy: element space in [-1, 1]; z: metres along a path; w: element age in [0, 1]
    float3 World : TEXCOORD1;
    float Transmittance : TEXCOORD3;
    nointerpolation float4 Random : TEXCOORD2;
    nointerpolation uint Emitter : TEXCOORD10;
};

// Ground elements accept the grass and relief standing on the surface they cover.
static const float kVfxGrassCover = 1.5, kVfxReliefCover = 0.45;

bool VfxLiesOnGround(uint material)
{
    switch (material)
    {
#define HS_VFX_ENTRY(name, layer) case VfxMaterial##name: return VfxLayer##layer <= VfxLayerGroundMark;
    HS_VFX_MATERIALS(HS_VFX_ENTRY)
#undef HS_VFX_ENTRY
    default: return false;
    }
}

struct VfxSmokeOutput
{
    VfxEmitterOutput element;
    HsSixWayLight light;
};

float4 VfxRandom4(uint seed, uint index)
{
    const uint a = HsLowbias32(seed + index * 0x9e3779b9u);
    const uint b = HsLowbias32(a);
    return float4(a & 0xffffu, a >> 16u, b & 0xffffu, b >> 16u) / 65535.0;
}

// The point of an element that a material shades.
struct VfxFragment
{
    VfxEmitter e;
    float2 p;      // Element space in [-1, 1].
    float r;       // Length of p.
    float span;    // Metres along a path; half length of a ground shape.
    float x;       // Element age in [0, 1].
    float time;
    float2 seed;
    float4 random;
    HsSixWayLight light; // Only smoke receives it.
};
struct VfxShade
{
    float3 emission;
    float alpha;
    float3 lit;     // Reflected light, weighted by alpha.
    float softness; // Metres over which it fades into the scene; 0 for what lies on the ground.
};
VfxShade VfxNoShade()
{
    VfxShade shade = (VfxShade)0;
    shade.softness = 0.12;
    return shade;
}

float VfxNoise(float2 uv)
{
    return VfxNoiseBasis.SampleLevel(MaterialSampler, uv, 0.0);
}

float VfxFbm(float2 uv)
{
    return VfxNoise(uv) * 0.55 + VfxNoise(uv * 2.13 + 0.37) * 0.3 + VfxNoise(uv * 4.31 + 0.71) * 0.15;
}

// Cooling ramp: the hot colour survives only where the energy is dense and young.
float3 VfxHeat(VfxEmitter e, float heat)
{
    const float3 body = lerp(e.cool * 0.35, e.cool, saturate(heat * 2.0));
    return lerp(body, e.hot, smoothstep(0.55, 1.0, heat)) * e.intensity;
}
#endif
