#ifndef HS_TEXTURE_STREAMING_HLSLI
#define HS_TEXTURE_STREAMING_HLSLI

#include "render_binding_contract.hlsli"

StructuredBuffer<uint4> HsTextureMipMetadata : register(t0, space32);
RWBuffer<uint> HsTextureMipRequests : register(u0, space32);
static uint HsTextureFeedbackPixelPhase = 0xffffffffu;
#define HS_TEXTURE_FEEDBACK_SET_PIXEL(pixel) \
    (HsTextureFeedbackPixelPhase = ((uint2(pixel).x & 3u) | ((uint2(pixel).y & 3u) << 2u)))
bool HsTextureFeedbackActive(uint w)
{
    const uint enabled = w & 0xffu;
    return enabled != 0u && (HsTextureFeedbackPixelPhase == 0xffffffffu ||
        HsTextureFeedbackPixelPhase == ((enabled - 1u) & 15u));
}

// Ideal trilinear MinMip: floor(LOD) without LOD clamps, footprint in texels.
// D3D11.3 functional spec 7.18.11, anisotropic LOD on the orthogonal ellipse axes.
float HsTextureFootprintLod(float2 dx, float2 dy, float max_anisotropy)
{
    const float length_x = dot(dx, dx), length_y = dot(dy, dy);
    if (max_anisotropy == 0.0) return 0.5 * log2(max(length_x, length_y));
    const float sum = length_x + length_y;
    const float determinant = abs(dx.x * dy.y - dx.y * dy.x);
    const float major = sqrt(0.5 * (sum + sqrt(max(sum * sum - 4.0 * determinant * determinant, 0.0))));
    return log2(max(determinant / major, major / max_anisotropy));
}

void HsTextureRequestMip(uint binding, float logical_lod)
{
    const uint bits = 1u << uint(min(max(logical_lod, 0.0), 31.0));
    if (WaveActiveAllEqual(binding))
    {
        const uint wave_bits = WaveActiveBitOr(bits);
        if (WaveIsFirstLane() && (HsTextureMipRequests[binding] & wave_bits) != wave_bits)
            InterlockedOr(HsTextureMipRequests[binding], wave_bits);
    }
    else if ((HsTextureMipRequests[binding] & bits) != bits)
        InterlockedOr(HsTextureMipRequests[binding], bits);
}

// Prepared state is valid for the immutable metadata bank of this draw.
struct HsTextureGradState
{
    float clamp_mip;
    bool feedback_enabled;
    float mip_base, max_anisotropy;
};

HsTextureGradState HsTexturePrepareGrad(uint binding)
{
    const uint4 mip = HsTextureMipMetadata[binding];
    HsTextureGradState state;
    state.clamp_mip = float(mip.y - min(mip.x, mip.y));
    state.feedback_enabled = HsTextureFeedbackActive(mip.w);
    state.mip_base = float(mip.x);
    state.max_anisotropy = float((mip.w >> 8u) & 0xffu);
    return state;
}

float4 HsTextureSampleGradPrepared(Texture2DArray<float4> texture, uint binding,
    SamplerState materialSampler, float3 location, float2 dx, float2 dy,
    HsTextureGradState state)
{
    if (state.feedback_enabled)
    {
        float width, height, elements;
        texture.GetDimensions(width, height, elements);
        const float2 size = float2(width, height);
        HsTextureRequestMip(binding,
            HsTextureFootprintLod(dx * size, dy * size, state.max_anisotropy) + state.mip_base);
    }
    return texture.SampleGrad(materialSampler, location, dx, dy, int2(0, 0), state.clamp_mip);
}

float4 HsTextureSampleGrad(Texture2DArray<float4> texture, uint binding,
    SamplerState materialSampler, bool anisotropic, float3 location, float2 dx, float2 dy)
{
    HsTextureGradState state = HsTexturePrepareGrad(binding);
    if (!anisotropic) state.max_anisotropy = 0.0;
    return HsTextureSampleGradPrepared(texture, binding, materialSampler, location, dx, dy, state);
}

float4 HsTextureSampleLevel(Texture2DArray<float4> texture, uint binding,
    SamplerState materialSampler, float3 location, float logical_level)
{
    uint4 mip = HsTextureMipMetadata[binding];
    if (HsTextureFeedbackActive(mip.w)) HsTextureRequestMip(binding, logical_level);
    return texture.SampleLevel(materialSampler, location,
        max(0.0, max(logical_level, float(mip.y)) - float(mip.x)));
}
#endif
