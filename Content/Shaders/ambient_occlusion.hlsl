// Cosine-weighted horizon AO in view space; guide/history sampling is restricted
// to the active rectangle, independently of texture allocation capacity.
#include "surface_metadata.hlsli"

#include "ambient_occlusion_abi.hlsli"

static const float AoPi = 3.14159265358979323846;

uint AoHilbertIndex(uint posX, uint posY)
{
    uint index = 0u;
    [unroll] for (uint curLevel = 32u; curLevel > 0u; curLevel >>= 1u)
    {
        const uint regionX = (posX & curLevel) != 0u ? 1u : 0u;
        const uint regionY = (posY & curLevel) != 0u ? 1u : 0u;
        index += curLevel * curLevel * ((3u * regionX) ^ regionY);
        if (regionY == 0u)
        {
            if (regionX == 1u)
            {
                posX = 63u - posX;
                posY = 63u - posY;
            }
            const uint temp = posX;
            posX = posY;
            posY = temp;
        }
    }
    return index;
}
float2 AoSpatioTemporalNoise(uint2 pixel, uint frameIndex)
{
    uint index = AoHilbertIndex(pixel.x & 63u, pixel.y & 63u);
    index += 288u * (frameIndex & 63u);
    return frac(0.5 + float(index) * float2(0.75487766624669276, 0.56984029099805326));
}
int2 AoClampPixel(int2 p, float2 size) { return clamp(p, int2(0, 0), int2(size) - 1); }
float3 AoViewPosition(int2 pixel, float depth)
{
    float2 uv = (float2(pixel) + 0.5) * AoRenderSize.zw;
    float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    float4 view;
    view.x = mad(ndc.x, AoViewXY.x, AoViewXY.z);
    view.y = mad(ndc.y, AoViewXY.y, AoViewXY.w);
    view.z = mad(depth, AoViewDepth.x, AoViewDepth.y);
    view.w = mad(depth, AoViewDepth.z, AoViewDepth.w);
    return view.xyz * rcp(view.w);
}
struct AoGuide
{
    int2 pixel;
    float3 position;
    float3 normal;
    uint material;
    bool valid;
};
AoGuide AoLoadGuide(int2 pixel)
{
    AoGuide g = (AoGuide)0;
    g.pixel = AoClampPixel(pixel, AoRenderSize.xy);
    float depth = AoDepth.Load(int3(g.pixel, 0));
    g.material = AoMetadata.Load(int3(g.pixel, 0));
    g.valid = depth > 0.0 && (g.material & HsSurfaceMetadataMaterialMask) != 0u;
    if (g.valid)
    {
        g.position = AoViewPosition(g.pixel, depth);
        g.normal = HsDecodeSurfaceNormal(AoNormal.Load(int3(g.pixel, 0)));
        g.valid = all(isfinite(g.position)) && g.position.z > 0.0;
    }
    return g;
}
bool AoLoadHorizonPositionMip(int2 fullPixel, uint mip, float rcpViewDepthY, out float3 position)
{
    if (AoParameters.w > 1.5)
    {
        const int2 mipLimit = max(int2(1, 1), int2(AoRenderSize.xy) >> mip);
        const int2 mipPixel = clamp(fullPixel >> mip, int2(0, 0), mipLimit - 1);
        const float viewZ = AoWorkingDepth.Load(int3(mipPixel, mip));
        if (viewZ <= 0.0) { position = 0.0; return false; }
        const float2 samplePx = mip == 0u
            ? (float2(mipPixel) + 0.5)
            : clamp((float2(mipPixel) + 0.5) * exp2(float(mip)), 0.5, AoRenderSize.xy - 0.5);
        const float2 uv = samplePx * AoRenderSize.zw;
        const float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
        const float inverseW = viewZ * rcpViewDepthY;
        position.x = mad(ndc.x, AoViewXY.x, AoViewXY.z) * inverseW;
        position.y = mad(ndc.y, AoViewXY.y, AoViewXY.w) * inverseW;
        position.z = viewZ;
        return true;
    }
    const int2 pixel = clamp(fullPixel, int2(0, 0), int2(AoRenderSize.xy) - 1);
    float depth = AoDepth.Load(int3(pixel, 0));
    uint material = AoMetadata.Load(int3(pixel, 0));
    position = 0.0;
    if (depth <= 0.0 || (material & HsSurfaceMetadataMaterialMask) == 0u) return false;
    position = AoViewPosition(pixel, depth);
    return all(isfinite(position)) && position.z > 0.0;
}

float AoViewZ(float depth)
{
    return mad(depth, AoViewDepth.x, AoViewDepth.y) * rcp(mad(depth, AoViewDepth.z, AoViewDepth.w));
}

float AoLoadMip0ViewZ(uint2 pixel, uint2 activeSize)
{
    if (any(pixel >= activeSize)) return 0.0;
    const int2 p = int2(pixel);
    const float depth = AoDepth.Load(int3(p, 0));
    const uint material = AoMetadata.Load(int3(p, 0));
    if (depth <= 0.0 || (material & HsSurfaceMetadataMaterialMask) == 0u) return 0.0;
    const float viewZ = AoViewZ(depth);
    return isfinite(viewZ) && viewZ > 0.0 ? viewZ : 0.0;
}

groupshared float AoDepthTile[8][8];

float AoDepthMipFilter(float d0, float d1, float d2, float d3)
{
    float maxD = 0.0;
    if (d0 > 0.0) maxD = max(maxD, d0);
    if (d1 > 0.0) maxD = max(maxD, d1);
    if (d2 > 0.0) maxD = max(maxD, d2);
    if (d3 > 0.0) maxD = max(maxD, d3);
    if (maxD <= 0.0) return 0.0;
    const float invRange = rcp(max(AoParameters.x, 0.25));
    const float w0 = d0 > 0.0 ? clamp(1.0 - (maxD - d0) * invRange, 0.05, 1.0) : 0.0;
    const float w1 = d1 > 0.0 ? clamp(1.0 - (maxD - d1) * invRange, 0.05, 1.0) : 0.0;
    const float w2 = d2 > 0.0 ? clamp(1.0 - (maxD - d2) * invRange, 0.05, 1.0) : 0.0;
    const float w3 = d3 > 0.0 ? clamp(1.0 - (maxD - d3) * invRange, 0.05, 1.0) : 0.0;
    const float wSum = w0 + w1 + w2 + w3;
    return wSum > 0.0 ? (d0 * w0 + d1 * w1 + d2 * w2 + d3 * w3) / wSum : 0.0;
}

[numthreads(8, 8, 1)]
void GTAOPrefilterDepthsCS(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
    const uint2 active0 = uint2(AoRenderSize.xy);
    const uint2 base0 = group.xy * 16u + thread.xy * 2u;
    const float d00 = AoLoadMip0ViewZ(base0 + uint2(0u, 0u), active0);
    const float d10 = AoLoadMip0ViewZ(base0 + uint2(1u, 0u), active0);
    const float d01 = AoLoadMip0ViewZ(base0 + uint2(0u, 1u), active0);
    const float d11 = AoLoadMip0ViewZ(base0 + uint2(1u, 1u), active0);
    if (base0.x < active0.x && base0.y < active0.y) AoWorkingDepthMip0[base0] = d00;
    if (base0.x + 1u < active0.x && base0.y < active0.y) AoWorkingDepthMip0[base0 + uint2(1u, 0u)] = d10;
    if (base0.x < active0.x && base0.y + 1u < active0.y) AoWorkingDepthMip0[base0 + uint2(0u, 1u)] = d01;
    if (base0.x + 1u < active0.x && base0.y + 1u < active0.y) AoWorkingDepthMip0[base0 + uint2(1u, 1u)] = d11;

    const float dm1 = AoDepthMipFilter(d00, d10, d01, d11);
    const uint2 active1 = max(uint2(1u, 1u), active0 >> 1u);
    const uint2 dst1 = group.xy * 8u + thread.xy;
    if (all(dst1 < active1)) AoWorkingDepthMip1[dst1] = dm1;
    AoDepthTile[thread.y][thread.x] = dm1;
    GroupMemoryBarrierWithGroupSync();

    float dm2 = 0.0;
    if (all(thread.xy < 4u))
    {
        const uint2 lt = thread.xy * 2u;
        dm2 = AoDepthMipFilter(AoDepthTile[lt.y][lt.x], AoDepthTile[lt.y][lt.x + 1u],
            AoDepthTile[lt.y + 1u][lt.x], AoDepthTile[lt.y + 1u][lt.x + 1u]);
    }
    GroupMemoryBarrierWithGroupSync();
    if (all(thread.xy < 4u))
    {
        const uint2 active2 = max(uint2(1u, 1u), active0 >> 2u);
        const uint2 dst2 = group.xy * 4u + thread.xy;
        if (all(dst2 < active2)) AoWorkingDepthMip2[dst2] = dm2;
        AoDepthTile[thread.y][thread.x] = dm2;
    }
    GroupMemoryBarrierWithGroupSync();

    float dm3 = 0.0;
    if (all(thread.xy < 2u))
    {
        const uint2 lt = thread.xy * 2u;
        dm3 = AoDepthMipFilter(AoDepthTile[lt.y][lt.x], AoDepthTile[lt.y][lt.x + 1u],
            AoDepthTile[lt.y + 1u][lt.x], AoDepthTile[lt.y + 1u][lt.x + 1u]);
    }
    GroupMemoryBarrierWithGroupSync();
    if (all(thread.xy < 2u))
    {
        const uint2 active3 = max(uint2(1u, 1u), active0 >> 3u);
        const uint2 dst3 = group.xy * 2u + thread.xy;
        if (all(dst3 < active3)) AoWorkingDepthMip3[dst3] = dm3;
        AoDepthTile[thread.y][thread.x] = dm3;
    }
    GroupMemoryBarrierWithGroupSync();

    if (all(thread.xy == 0u))
    {
        const float dm4 = AoDepthMipFilter(AoDepthTile[0][0], AoDepthTile[0][1],
            AoDepthTile[1][0], AoDepthTile[1][1]);
        const uint2 active4 = max(uint2(1u, 1u), active0 >> 4u);
        if (all(group.xy < active4)) AoWorkingDepthMip4[group.xy] = dm4;
    }
}
AoGuide AoGuideForSample(uint2 aoPixel)
{
    float2 rasterPixel = ((float2(aoPixel) + 0.5) * AoSize.zw + AoJitterUv.xy) * AoRenderSize.xy;
    int2 first = int2(floor(rasterPixel - 0.5));
    bool halfResolution = AoRenderSize.x > AoSize.x || AoRenderSize.y > AoSize.y;
    AoGuide selected = AoLoadGuide(halfResolution ? first : int2(round(rasterPixel - 0.5)));
    // Half resolution selects the nearest surface of its footprint; full
    // resolution follows the jittered sample nearest its logical AO location.
    if (halfResolution)
    {
        [unroll] for (int y = 0; y < 2; ++y)
        [unroll] for (int x = 0; x < 2; ++x)
        {
            if (x == 0 && y == 0) continue;
            AoGuide candidate = AoLoadGuide(first + int2(x, y));
            if (candidate.valid && (!selected.valid || candidate.position.z < selected.position.z))
                selected = candidate;
        }
    }
    return selected;
}
float AoArcIntegral(float h, float n)
{
    return (cos(n) + 2.0 * h * sin(n) - cos(2.0 * h - n)) * 0.25;
}
// Abramowitz & Stegun 4.4.45 sqrt-polynomial arccos (max abs error 6.8e-5 rad),
// the same family as XeGTAO_FastACos and UE5 acosFast, replacing per-slice acos/atan2.
float AoFastAcos(float x)
{
    const float ax = min(abs(x), 1.0);
    const float r = mad(mad(mad(-0.0187293, ax, 0.0742610), ax, -0.2121144), ax, 1.5707288) * sqrt(1.0 - ax);
    return x >= 0.0 ? r : AoPi - r;
}
uint AoPackOct16(float2 oct)
{
    const uint2 q = uint2(round(saturate(oct * 0.5 + 0.5) * 255.0));
    return q.x | (q.y << 8u);
}
float2 AoUnpackOct16(uint packed)
{
    return float2(packed & 255u, (packed >> 8u) & 255u) * (2.0 / 255.0) - 1.0;
}
uint2 AoPackSample(float vis, float viewZ, float3 normal, float3 bentNormal)
{
    const uint z16 = viewZ > 0.0 ? f32tof16(min(viewZ, 65504.0)) : 0u;
    const uint v16 = uint(round(saturate(vis) * 65535.0));
    const uint n16 = AoPackOct16(HsEncodeSurfaceNormal(normal));
    const uint b16 = AoPackOct16(HsEncodeSurfaceNormal(bentNormal));
    return uint2(z16 | (v16 << 16u), n16 | (b16 << 16u));
}
void AoUnpackSample(uint2 packed, out float vis, out float viewZ, out float3 normal, out float3 bentNormal)
{
    viewZ = f16tof32(packed.x & 0xffffu);
    vis = float(packed.x >> 16u) * (1.0 / 65535.0);
    normal = HsDecodeSurfaceNormal(AoUnpackOct16(packed.y & 0xffffu));
    bentNormal = HsDecodeSurfaceNormal(AoUnpackOct16(packed.y >> 16u));
}
float AoHorizonVisibility(AoGuide g, uint2 pixel, out float3 bentWorld)
{
    bentWorld = g.normal;
    float radius = max(AoParameters.x, 1e-4);
    float radiusSquared = radius * radius;
    float falloffStart = radius * (saturate(AoParameters.z) * 0.55);
    float falloffRange = max(radius - falloffStart, 1e-4);
    // 1 - saturate((d - start) / range) as one mad per sample.
    const float falloffMul = -rcp(falloffRange);
    const float falloffAdd = 1.0 - falloffStart * falloffMul;
    float3 view = normalize(-g.position);
    float3 normal = normalize(mul(float4(g.normal, 0.0), AoWorldToView).xyz);
    float2 radiusPixels = abs(float2(AoProjection[0][0], AoProjection[1][1])) *
                          AoRenderSize.xy * (0.5 * radius / g.position.z);
    const float maxRadiusPx = max(radiusPixels.x, radiusPixels.y);
    if (maxRadiusPx > 128.0) radiusPixels *= 128.0 / maxRadiusPx;
    uint slices = max(AoSampleCounts.x, 1u), steps = max(AoSampleCounts.y, 1u);
    const float2 noise = AoSpatioTemporalNoise(pixel, AoFrameInfo.y);
    float rotation = noise.x * AoPi;
    float phase = noise.y;
    float visibility = 0.0;
    float3 bentAccum = 0.0;
    const float invSteps = rcp(float(steps));
    const float sliceAngle = AoPi / float(slices);
    const float2 inverseProjection = rcp(max(abs(float2(AoProjection[0][0], AoProjection[1][1])), 1e-6));
    const float rcpViewDepthY = rcp(max(AoViewDepth.y, 1e-6));
    // Slice directions advance by a fixed rotation instead of a sin/cos pair per slice.
    const float2 sliceRotation = float2(cos(sliceAngle), sin(sliceAngle));
    const float firstPhi = rotation + 0.5 * sliceAngle;
    float2 nextDirection = float2(cos(firstPhi), sin(firstPhi));
    [loop] for (uint slice = 0; slice < slices; ++slice)
    {
        const float2 direction = nextDirection;
        nextDirection = float2(direction.x * sliceRotation.x - direction.y * sliceRotation.y,
                               direction.x * sliceRotation.y + direction.y * sliceRotation.x);
        float3 tangent = float3(direction.x * inverseProjection.x, -direction.y * inverseProjection.y, 0.0);
        tangent = normalize(tangent - view * dot(tangent, view));
        // tangent and view are orthonormal, so their cross product is already unit length.
        float3 axis = cross(tangent, view);
        float3 projectedNormal = normal - axis * dot(normal, axis);
        float projectedLength = length(projectedNormal);
        if (projectedLength < 1e-5) continue;
        projectedNormal /= projectedLength;
        // projectedNormal lies in the orthonormal (view, tangent) plane: these are cos(n) and sin(n).
        const float cosN = clamp(dot(projectedNormal, view), -1.0, 1.0);
        const float sinN = clamp(dot(projectedNormal, tangent), -1.0, 1.0);
        const float n = sinN >= 0.0 ? AoFastAcos(cosN) : -AoFastAcos(cosN);
        // Negative and positive slice sides have opposite hemisphere limits:
        // sin(clamp(n, -pi/2, pi/2)) without a transcendental.
        float hemisphere = cosN >= 0.0 ? sinN : (sinN >= 0.0 ? 1.0 : -1.0);
        float2 lowHorizon = float2(hemisphere, -hemisphere);
        float2 horizon = -1.0;
        float2 pixelRadius = direction * radiusPixels;
        float minOffset = saturate(0.51 / max(max(abs(pixelRadius.x), abs(pixelRadius.y)), 1e-6));
        int2 lastPixel[2] = {g.pixel, g.pixel};
        [loop] for (uint step = 0; step < steps; ++step)
        {
            // R1 step stratification follows Intel XeGTAO (MIT, Copyright 2016-2021 Intel Corporation).
            float stepPhase = frac(phase + float(slice + step * steps) * 0.6180339887498948);
            float s = (float(step) + stepPhase) * invSteps;
            float2 offset = pixelRadius * lerp(minOffset, 1.0, s * s);
            const uint mip = AoParameters.w > 1.5
                ? min(uint(max(floor(log2(max(max(abs(offset.x), abs(offset.y)), 1.0)) - 2.5), 0.0)), 4u)
                : 0u;
            [unroll] for (uint side = 0; side < 2; ++side)
            {
                int2 samplePixel = int2(round(float2(g.pixel) + offset * (side == 0 ? -1.0 : 1.0)));
                if (any(samplePixel < 0) || any(samplePixel >= int2(AoRenderSize.xy))) continue;
                if (all(samplePixel == g.pixel)) continue;
                if (all(samplePixel == lastPixel[side])) continue;
                lastPixel[side] = samplePixel;
                float3 otherPosition;
                if (!AoLoadHorizonPositionMip(samplePixel, mip, rcpViewDepthY, otherPosition)) continue;
                float3 delta = otherPosition - g.position;
                float distanceSquared = dot(delta, delta);
                if (distanceSquared < 1e-8 || distanceSquared >= radiusSquared) continue;
                float inverseDistance = rsqrt(distanceSquared);
                float falloffDist = length(float3(delta.xy, delta.z * 1.25));
                float weight = saturate(mad(falloffDist, falloffMul, falloffAdd));
                float cosHorizon = lerp(lowHorizon[side], dot(delta, view) * inverseDistance, weight);
                horizon[side] = max(horizon[side], cosHorizon);
            }
        }
        float h0 = clamp(-AoFastAcos(horizon.x), n - AoPi * 0.5, n + AoPi * 0.5);
        float h1 = clamp( AoFastAcos(horizon.y), n - AoPi * 0.5, n + AoPi * 0.5);
        // AoArcIntegral(h0, n) + AoArcIntegral(h1, n), sharing one sincos per horizon.
        float sin0, cos0, sin1, cos1;
        sincos(2.0 * h0 - n, sin0, cos0);
        sincos(2.0 * h1 - n, sin1, cos1);
        visibility += projectedLength * (0.25 * (2.0 * cosN + 2.0 * (h0 + h1) * sinN - cos0 - cos1));
        const float span = max(h1 - h0, 0.0);
        const float c_v = 0.5 * (span * cosN + 0.5 * (sin1 - sin0));
        const float c_t = 0.5 * (span * sinN - 0.5 * (cos1 - cos0));
        bentAccum += projectedLength * (c_v * view + c_t * tangent);
    }
    const float bentLen2 = dot(bentAccum, bentAccum);
    if (bentLen2 > 1e-10)
    {
        const float3 bentView = bentAccum * rsqrt(bentLen2);
        const float3 worldBent = normalize(mul((float3x3)AoWorldToView, bentView));
        bentWorld = normalize(lerp(g.normal, worldBent, saturate(AoParameters.y)));
    }
    return lerp(1.0, saturate(visibility / float(slices)), saturate(AoParameters.y));
}

[numthreads(8, 8, 1)]
void GTAOHorizonCS(uint3 dispatch : SV_DispatchThreadID)
{
    if (any(dispatch.xy >= uint2(AoSize.xy))) return;
    AoGuide g = AoGuideForSample(dispatch.xy);
    float3 bentWorld = g.normal;
    float visibility = g.valid ? AoHorizonVisibility(g, dispatch.xy, bentWorld) : 1.0;
    AoRawOutput[dispatch.xy] = g.valid
        ? AoPackSample(visibility, g.position.z, g.normal, bentWorld)
        : uint2(0u, 0u);
}

groupshared float AoTempVis[100];
groupshared float AoTempZ[100];
groupshared float3 AoTempNorm[100];
groupshared float3 AoTempBent[64];

bool AoHistoryCompatible(float histZ, float3 histNormal, uint material, float expectedDepth, AoGuide g)
{
    return histZ > 0.0 && expectedDepth > 0.0 && material == g.material &&
        abs(histZ - expectedDepth) <= max(0.01, expectedDepth * AoFilterParameters.x) &&
        dot(histNormal, g.normal) >= AoFilterParameters.y;
}
[numthreads(8, 8, 1)]
void GTAOTemporalCS(uint3 dispatch : SV_DispatchThreadID, uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
    const uint lane = thread.y * 8u + thread.x;
    const int2 tileOrigin = int2(group.xy * 8u) - 1;
    const int2 maxAoPixel = max(int2(AoSize.xy) - 1, int2(0, 0));
    for (uint i = lane; i < 100u; i += 64u)
    {
        const uint tx = i % 10u;
        const uint ty = i / 10u;
        const int2 samplePixel = clamp(tileOrigin + int2(tx, ty), int2(0, 0), maxAoPixel);
        float vis, z;
        float3 n, bn;
        AoUnpackSample(AoRaw.Load(int3(samplePixel, 0)), vis, z, n, bn);
        AoTempVis[i] = vis;
        AoTempZ[i] = z;
        AoTempNorm[i] = n;
        if (tx >= 1u && tx <= 8u && ty >= 1u && ty <= 8u)
            AoTempBent[(ty - 1u) * 8u + (tx - 1u)] = bn;
    }
    GroupMemoryBarrierWithGroupSync();
    if (any(dispatch.xy >= uint2(AoSize.xy))) return;

    int2 pixel = int2(dispatch.xy);
    const uint centerIdx = (thread.y + 1u) * 10u + (thread.x + 1u);
    const float currentVis = AoTempVis[centerIdx];
    const float currentZ = AoTempZ[centerIdx];
    AoGuide g = AoGuideForSample(dispatch.xy);
    float result = currentVis;
    float3 bentResult = g.valid ? AoTempBent[lane] : float3(0.0, 1.0, 0.0);
    float2 surfaceHistory = AoSurfaceHistory.Load(int3(g.pixel, 0));
    float2 motion = AoMotion.Load(int3(g.pixel, 0));
    float2 currentUv = (float2(g.pixel) + 0.5) * AoRenderSize.zw - AoJitterUv.xy;
    float2 previousUv = currentUv + motion;
    if (AoFrameInfo.x != 0 && g.valid && surfaceHistory.y > 0.0 &&
        all(isfinite(motion)) && all(previousUv >= 0.0) && all(previousUv < 1.0))
    {
        float expectedDepth = HsDeviceToViewDepth(surfaceHistory.x, AoPreviousDepthParameters);
        float2 previousPixel = previousUv * AoHistorySize.xy - 0.5;
        int2 first = int2(floor(previousPixel));
        float2 fraction = frac(previousPixel);
        float sum = 0.0, weightSum = 0.0;
        float3 bentSum = 0.0;
        [unroll] for (int y = 0; y < 2; ++y)
        [unroll] for (int x = 0; x < 2; ++x)
        {
            int2 p = first + int2(x, y);
            if (any(p < 0) || any(p >= int2(AoHistorySize.xy))) continue;
            float histVis, histZ;
            float3 histNormal, histBent;
            AoUnpackSample(AoPrevious.Load(int3(p, 0)), histVis, histZ, histNormal, histBent);
            uint material = AoPreviousMetadata.Load(int3(p, 0));
            if (!AoHistoryCompatible(histZ, histNormal, material, expectedDepth, g)) continue;
            float weight = (x == 0 ? 1.0 - fraction.x : fraction.x) *
                           (y == 0 ? 1.0 - fraction.y : fraction.y);
            sum += histVis * weight;
            bentSum += histBent * weight;
            weightSum += weight;
        }
        if (weightSum > 1e-5)
        {
            float lo = currentVis, hi = currentVis;
            [unroll] for (int y = -1; y <= 1; ++y)
            [unroll] for (int x = -1; x <= 1; ++x)
            {
                // The centre is current itself, which already seeds lo/hi.
                if (x == 0 && y == 0) continue;
                const uint nIdx = uint(int(thread.y) + 1 + y) * 10u + uint(int(thread.x) + 1 + x);
                const float nZ = AoTempZ[nIdx];
                if (nZ <= 0.0 || abs(nZ - currentZ) > max(0.01, currentZ * AoFilterParameters.x) ||
                    dot(AoTempNorm[nIdx], g.normal) < AoFilterParameters.y) continue;
                const float nVis = AoTempVis[nIdx];
                lo = min(lo, nVis); hi = max(hi, nVis);
            }
            float history = clamp(sum / weightSum, lo, hi);
            const float blend = saturate(AoFilterParameters.z * surfaceHistory.y * weightSum);
            result = lerp(currentVis, history, blend);
            if (dot(bentSum, bentSum) > 1e-10)
                bentResult = normalize(lerp(bentResult, normalize(bentSum), blend * 0.85));
        }
    }
    AoHistoryOutput[pixel] = g.valid
        ? AoPackSample(result, currentZ, g.normal, bentResult)
        : uint2(0u, 0u);
    AoMetadataOutput[pixel] = g.valid ? g.material : 0u;
}

groupshared float AoBiVis[144];
groupshared float AoBiZ[144];
groupshared float3 AoBiNorm[144];
groupshared float3 AoBiBent[144];

[numthreads(8, 8, 1)]
void GTAOBilateralCS(uint3 dispatch : SV_DispatchThreadID, uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
    const int radius = int(AoSampleCounts.w);
    const int2 aoSizeI = int2(AoSize.xy);
    const bool useTileCache = (AoRenderSize.x == AoSize.x) && (AoRenderSize.y == AoSize.y) && (radius <= 2);
    const int tileSide = 8 + 2 * radius;
    const int2 tileOrigin = int2(floor(((float2(group.xy * 8u) + 0.5) * AoRenderSize.zw - AoJitterUv.xy) * AoSize.xy)) - radius;
    if (useTileCache)
    {
        const uint lane = thread.y * 8u + thread.x;
        const uint tileCount = uint(tileSide * tileSide);
        for (uint i = lane; i < tileCount; i += 64u)
        {
            const int2 sp = tileOrigin + int2(i % uint(tileSide), i / uint(tileSide));
            if (any(sp < 0) || any(sp >= aoSizeI))
            {
                AoBiZ[i] = 0.0;
                AoBiVis[i] = 1.0;
                AoBiNorm[i] = float3(0.0, 1.0, 0.0);
                AoBiBent[i] = float3(0.0, 1.0, 0.0);
            }
            else
            {
                float vis, z;
                float3 n, bn;
                AoUnpackSample(AoTemporal.Load(int3(sp, 0)), vis, z, n, bn);
                AoBiVis[i] = vis;
                AoBiZ[i] = z;
                AoBiNorm[i] = n;
                AoBiBent[i] = bn;
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (any(dispatch.xy >= uint2(AoRenderSize.xy))) return;

    AoGuide g = AoLoadGuide(int2(dispatch.xy));
    float visibility = 1.0;
    float3 bentWorld = g.normal;
    if (g.valid)
    {
        float2 samplePixel = ((float2(dispatch.xy) + 0.5) * AoRenderSize.zw - AoJitterUv.xy) * AoSize.xy - 0.5;
        int2 center = int2(floor(samplePixel + 0.5));
        const bool tileCoversAll = useTileCache &&
            all(center - radius >= tileOrigin) && all(center + radius < tileOrigin + tileSide);
        float sum = 0.0, weightSum = 0.0;
        float3 bentSum = 0.0;
        const float depthWeightScale = -rcp(max(0.01, g.position.z * AoFilterParameters.w));
        if (tileCoversAll)
        {
            [loop] for (int y = -radius; y <= radius; ++y)
            [loop] for (int x = -radius; x <= radius; ++x)
            {
                const int2 p = center + int2(x, y);
                const uint idx = uint((p.y - tileOrigin.y) * tileSide + (p.x - tileOrigin.x));
                const float sampleZ = AoBiZ[idx];
                if (sampleZ <= 0.0) continue;
                const float2 delta = float2(p) - samplePixel;
                const float spatialDepth = exp2(mad(-0.75, dot(delta, delta), abs(sampleZ - g.position.z) * depthWeightScale));
                float normalCos = saturate(dot(AoBiNorm[idx], g.normal));
                normalCos *= normalCos; normalCos *= normalCos; normalCos *= normalCos;
                const float normalWeight = normalCos * normalCos;
                const float weight = spatialDepth * normalWeight;
                sum += AoBiVis[idx] * weight;
                bentSum += AoBiBent[idx] * weight;
                weightSum += weight;
            }
        }
        else
        {
            [loop] for (int y = -radius; y <= radius; ++y)
            [loop] for (int x = -radius; x <= radius; ++x)
            {
                const int2 p = center + int2(x, y);
                if (any(p < 0) || any(p >= aoSizeI)) continue;
                float sampleVis, sampleZ;
                float3 sampleNorm, sampleBent;
                AoUnpackSample(AoTemporal.Load(int3(p, 0)), sampleVis, sampleZ, sampleNorm, sampleBent);
                if (sampleZ <= 0.0) continue;
                const float2 delta = float2(p) - samplePixel;
                const float spatialDepth = exp2(mad(-0.75, dot(delta, delta), abs(sampleZ - g.position.z) * depthWeightScale));
                float normalCos = saturate(dot(sampleNorm, g.normal));
                normalCos *= normalCos; normalCos *= normalCos; normalCos *= normalCos;
                const float normalWeight = normalCos * normalCos;
                const float weight = spatialDepth * normalWeight;
                sum += sampleVis * weight;
                bentSum += sampleBent * weight;
                weightSum += weight;
            }
        }
        if (weightSum > 1e-5)
        {
            visibility = saturate(sum / weightSum);
            if (dot(bentSum, bentSum) > 1e-10) bentWorld = normalize(bentSum);
        }
    }
    AoResolvedOutput[dispatch.xy] = float4(visibility, g.valid ? HsEncodeSurfaceNormal(bentWorld) * 0.5 + 0.5 : float2(0.5, 0.5), g.valid ? 1.0 : 0.0);
}

groupshared float AoContactVis[64];
groupshared float AoContactZ[64];

[numthreads(8, 8, 1)]
void ContactShadowCS(uint3 dispatch : SV_DispatchThreadID, uint3 thread : SV_GroupThreadID)
{
    const bool in_bounds = all(dispatch.xy < uint2(AoRenderSize.xy));
    AoGuide g = (AoGuide)0;
    if (in_bounds) g = AoLoadGuide(int2(dispatch.xy));
    float visibility = 1.0;
    bool receiver_is_grass = false;
    if (in_bounds && g.valid && dot(AoTowardLight.xyz, AoTowardLight.xyz) > 1e-8)
    {
        const float3 light = normalize(mul(float4(AoTowardLight.xyz, 0.0), AoWorldToView).xyz);
        const float3 normal = normalize(mul(float4(g.normal, 0.0), AoWorldToView).xyz);
        const float3 view_dir = normalize(-g.position);
        const uint g_flags = HsUnpackSurfaceMetadata(g.material).y;
        receiver_is_grass = (g_flags & HsSurfaceFoliageGrass) != 0u;
        if (receiver_is_grass || dot(normal, light) > -0.05)
        {
            float max_dist = AoContactParameters.x;
            if (light.z < -1e-4)
                max_dist = min(max_dist, max((g.position.z - max(0.1, g.position.z * 0.1)) / (-light.z), 0.0));

            if (max_dist > 1e-4)
        {
            const float3 end = g.position + light * max_dist;
            const float4 clip0 = mul(float4(g.position, 1.0), AoProjection);
            const float4 clip1 = mul(float4(end, 1.0), AoProjection);
            if (clip0.w > 0.0 && clip1.w > 0.0)
            {
                const float inv_w0 = rcp(clip0.w);
                const float inv_w1 = rcp(clip1.w);
                const float z_over_w0 = g.position.z * inv_w0;
                const float z_over_w1 = end.z * inv_w1;

                const float2 px0 = float2(g.pixel) + 0.5;
                const float2 px1 = (clip1.xy * inv_w1 * float2(0.5, -0.5) + 0.5) * AoRenderSize.xy;
                const float2 delta = px1 - px0;
                if (max(abs(delta.x), abs(delta.y)) >= 0.5)
                {
                    int2 cur = g.pixel;
                    const int2 render_size_i = int2(AoRenderSize.xy);
                    const int2 step_dir = int2(delta.x >= 0.0 ? 1 : -1, delta.y >= 0.0 ? 1 : -1);
                    const float2 abs_delta = abs(delta);
                    const float2 t_delta = float2(abs_delta.x > 1e-5 ? rcp(abs_delta.x) : 1e30,
                                                  abs_delta.y > 1e-5 ? rcp(abs_delta.y) : 1e30);
                    const float start_jitter = 0.15 + 0.85 * AoSpatioTemporalNoise(dispatch.xy, AoFrameInfo.y).x;
                    float2 t_max = start_jitter * t_delta;
                    const uint max_steps = clamp(max(AoSampleCounts.z, 1u) * 3u, 16u, 64u);
                    const float ndotv = max(abs(dot(normal, view_dir)), 0.35);

                    float s = 0.0;
                    [loop] for (uint step = 0u; step < max_steps; ++step)
                    {
                        if (t_max.x < t_max.y)
                        {
                            s = t_max.x;
                            t_max.x += t_delta.x;
                            cur.x += step_dir.x;
                        }
                        else
                        {
                            s = t_max.y;
                            t_max.y += t_delta.y;
                            cur.y += step_dir.y;
                        }
                        const float s_next = min(min(t_max.x, t_max.y), 1.0);
                        if (s >= 1.0 || any(cur < 0) || any(cur >= render_size_i)) break;

                        float other_z = 0.0;
                        if (AoParameters.w > 1.5)
                        {
                            other_z = AoWorkingDepth.Load(int3(cur, 0));
                            if (other_z <= 0.0) continue;
                        }
                        else
                        {
                            const float other_depth = AoDepth.Load(int3(cur, 0));
                            if (other_depth <= 0.0) continue;
                            other_z = AoViewZ(other_depth);
                        }

                        const float s_mid = 0.5 * (s + s_next);
                        const float inv_w = lerp(inv_w0, inv_w1, s_mid);
                        const float rcp_inv_w = rcp(inv_w);
                        const float sample_z = lerp(z_over_w0, z_over_w1, s_mid) * rcp_inv_w;
                        const float ray_dist = max_dist * (s_mid * inv_w1 * rcp_inv_w);
                        const float gap = sample_z - other_z;

                        const float solid_bias = receiver_is_grass
                            ? max(0.004, sample_z * 0.0018)
                            : max(0.003, sample_z * 0.0012 / ndotv);
                        const float solid_thickness = max(AoContactParameters.y, sample_z * 0.012);
                        const float grass_bias = receiver_is_grass
                            ? solid_bias
                            : max(0.002, sample_z * 0.0005);
                        const float grass_thickness = min(solid_thickness,
                            clamp(0.035 + ray_dist * 0.22 + sample_z * 0.0015, 0.040, 0.085));
                        const float min_bias = min(solid_bias, grass_bias);
                        if (gap > min_bias && gap < solid_thickness)
                        {
                            const uint other_meta = AoMetadata.Load(int3(cur, 0));
                            if ((other_meta & HsSurfaceMetadataMaterialMask) == 0u) continue;
                            const bool occluder_is_grass =
                                (HsUnpackSurfaceMetadata(other_meta).y & HsSurfaceFoliageGrass) != 0u;
                            const float occ_bias = occluder_is_grass ? grass_bias : solid_bias;
                            const float occ_thickness = occluder_is_grass ? grass_thickness : solid_thickness;
                            if (gap <= occ_bias || gap >= occ_thickness) continue;
                            const float near_width = occluder_is_grass
                                ? max(0.004, sample_z * 0.0008)
                                : max(0.004, sample_z * 0.0015);
                            const float near_ramp = smoothstep(occ_bias, occ_bias + near_width, gap);
                            const float far_ramp = 1.0 - smoothstep(occ_thickness * (occluder_is_grass ? 0.35 : 0.40), occ_thickness, gap);
                            const float dist_fade = (1.0 - smoothstep(max_dist * 0.65, max_dist, ray_dist)) *
                                                    (1.0 - smoothstep(float(max_steps) * 0.65, float(max_steps), float(step)));
                            const float grass_fade = 1.0 - smoothstep(0.02, 0.07, ray_dist);
                            const float strength = occluder_is_grass
                                ? (receiver_is_grass ? 0.0 : 0.65 * grass_fade)
                                : 1.0;
                            visibility = min(visibility, 1.0 - near_ramp * far_ramp * dist_fade * strength);
                            if (visibility <= 0.01) break;
                        }
                    }
                }
            }
        }
        }
    }
    const uint lane = thread.y * 8u + thread.x;
    const float center_z = (in_bounds && g.valid && !receiver_is_grass) ? g.position.z : 0.0;
    AoContactVis[lane] = visibility;
    AoContactZ[lane] = center_z;
    GroupMemoryBarrierWithGroupSync();
    if (!in_bounds) return;

    if (center_z > 0.0)
    {
        const float z_thresh = max(0.02, center_z * 0.015);
        float sum = visibility * 0.40;
        float wsum = 0.40;
        if (thread.x > 0u)
        {
            const uint n = lane - 1u;
            const float nz = AoContactZ[n];
            if (nz > 0.0 && abs(nz - center_z) <= z_thresh) { sum += AoContactVis[n] * 0.15; wsum += 0.15; }
        }
        if (thread.x < 7u)
        {
            const uint n = lane + 1u;
            const float nz = AoContactZ[n];
            if (nz > 0.0 && abs(nz - center_z) <= z_thresh) { sum += AoContactVis[n] * 0.15; wsum += 0.15; }
        }
        if (thread.y > 0u)
        {
            const uint n = lane - 8u;
            const float nz = AoContactZ[n];
            if (nz > 0.0 && abs(nz - center_z) <= z_thresh) { sum += AoContactVis[n] * 0.15; wsum += 0.15; }
        }
        if (thread.y < 7u)
        {
            const uint n = lane + 8u;
            const float nz = AoContactZ[n];
            if (nz > 0.0 && abs(nz - center_z) <= z_thresh) { sum += AoContactVis[n] * 0.15; wsum += 0.15; }
        }
        visibility = sum / wsum;
    }
    AoContactOutput[dispatch.xy] = visibility;
}
