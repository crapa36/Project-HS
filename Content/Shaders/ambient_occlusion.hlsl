// Cosine-weighted horizon AO in view space; guide/history sampling is restricted
// to the active rectangle, independently of texture allocation capacity.
#include "surface_metadata.hlsli"

#include "ambient_occlusion_abi.hlsli"

static const float AoPi = 3.14159265358979323846;

uint AoHash(uint v)
{
    v ^= v >> 16; v *= 0x7feb352du; v ^= v >> 15;
    v *= 0x846ca68bu; return v ^ (v >> 16);
}
float AoRandom(uint2 pixel, uint salt)
{
    return (AoHash(pixel.x ^ AoHash(pixel.y + salt)) & 0x00ffffffu) / 16777216.0;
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
bool AoLoadHorizonPosition(int2 pixel, out float3 position)
{
    if (AoParameters.w > 1.5)
    {
        const uint packedInverseW = AoPreparedInverseW.Load(int3(pixel, 0));
        if (packedInverseW == 0u) { position = 0.0; return false; }
        const float inverseW = asfloat(packedInverseW);
        const float2 uv = (float2(pixel) + 0.5) * AoRenderSize.zw;
        const float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
        position.x = mad(ndc.x, AoViewXY.x, AoViewXY.z) * inverseW;
        position.y = mad(ndc.y, AoViewXY.y, AoViewXY.w) * inverseW;
        position.z = AoViewDepth.y * inverseW;
        // The full-resolution producer validated this exact position before publishing inverse-W.
        return true;
    }
    float depth = AoDepth.Load(int3(pixel, 0));
    uint material = AoMetadata.Load(int3(pixel, 0));
    position = 0.0;
    if (depth <= 0.0 || (material & HsSurfaceMetadataMaterialMask) == 0u) return false;
    position = AoViewPosition(pixel, depth);
    return all(isfinite(position)) && position.z > 0.0;
}

[numthreads(8, 8, 1)]
void AoPrepareInverseWCS(uint3 dispatch : SV_DispatchThreadID)
{
    if (any(dispatch.xy >= uint2(AoSize.xy))) return;
    const int2 pixel = int2(dispatch.xy);
    const float depth = AoDepth.Load(int3(pixel, 0));
    const uint material = AoMetadata.Load(int3(pixel, 0));
    if (depth <= 0.0 || (material & HsSurfaceMetadataMaterialMask) == 0u)
    {
        AoMetadataOutput[pixel] = 0u;
        return;
    }
    const float2 uv = (float2(pixel) + 0.5) * AoRenderSize.zw;
    const float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float viewX = mad(ndc.x, AoViewXY.x, AoViewXY.z);
    const float viewY = mad(ndc.y, AoViewXY.y, AoViewXY.w);
    const float viewNumeratorZ = mad(depth, AoViewDepth.x, AoViewDepth.y);
    const float viewW = mad(depth, AoViewDepth.z, AoViewDepth.w);
    const float inverseW = rcp(viewW);
    const float3 position = float3(viewX, viewY, viewNumeratorZ) * inverseW;
    if (!all(isfinite(position)) || position.z <= 0.0 || !isfinite(inverseW) || inverseW <= 0.0)
    {
        AoMetadataOutput[pixel] = 0u;
        return;
    }
    AoMetadataOutput[pixel] = asuint(inverseW);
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
float AoPackOct(float2 oct)
{
    const uint2 q = uint2(round(saturate(oct * 0.5 + 0.5) * 2047.0));
    return float(q.x + q.y * 2048u);
}
float2 AoUnpackOct(float packed)
{
    const uint v = uint(max(round(packed), 0.0));
    const uint2 q = uint2(v & 2047u, (v >> 11u) & 2047u);
    return float2(q) * (2.0 / 2047.0) - 1.0;
}
float AoHorizonVisibility(AoGuide g, uint2 pixel, out float3 bentWorld)
{
    bentWorld = g.normal;
    float radius = max(AoParameters.x, 1e-4);
    float radiusSquared = radius * radius;
    float falloffStart = radius * saturate(AoParameters.z);
    float falloffRange = max(radius - falloffStart, 1e-4);
    // 1 - saturate((d - start) / range) as one mad per sample.
    const float falloffMul = -rcp(falloffRange);
    const float falloffAdd = 1.0 - falloffStart * falloffMul;
    float3 view = normalize(-g.position);
    float3 normal = normalize(mul(float4(g.normal, 0.0), AoWorldToView).xyz);
    float2 radiusPixels = abs(float2(AoProjection[0][0], AoProjection[1][1])) *
                          AoRenderSize.xy * (0.5 * radius / g.position.z);
    uint slices = max(AoSampleCounts.x, 1u), steps = max(AoSampleCounts.y, 1u);
    float rotation = AoRandom(pixel, AoFrameInfo.y * 0x9e3779b9u) * AoPi;
    float phase = AoRandom(pixel, AoFrameInfo.y * 13u + 0xa511e9b3u);
    float visibility = 0.0;
    float3 bentAccum = 0.0;
    const float invSteps = rcp(float(steps));
    const float sliceAngle = AoPi / float(slices);
    const float2 inverseProjection = rcp(max(abs(float2(AoProjection[0][0], AoProjection[1][1])), 1e-6));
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
            [unroll] for (uint side = 0; side < 2; ++side)
            {
                int2 samplePixel = int2(round(float2(g.pixel) + offset * (side == 0 ? -1.0 : 1.0)));
                if (any(samplePixel < 0) || any(samplePixel >= int2(AoRenderSize.xy))) continue;
                if (all(samplePixel == g.pixel)) continue;
                if (all(samplePixel == lastPixel[side])) continue;
                lastPixel[side] = samplePixel;
                float3 otherPosition;
                if (!AoLoadHorizonPosition(samplePixel, otherPosition)) continue;
                float3 delta = otherPosition - g.position;
                float distanceSquared = dot(delta, delta);
                if (distanceSquared < 1e-8 || distanceSquared >= radiusSquared) continue;
                float inverseDistance = rsqrt(distanceSquared);
                float distance = distanceSquared * inverseDistance;
                float weight = saturate(mad(distance, falloffMul, falloffAdd));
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
        ? float4(visibility, g.position.z, AoPackOct(HsEncodeSurfaceNormal(g.normal)), AoPackOct(HsEncodeSurfaceNormal(bentWorld)))
        : float4(1.0, 0.0, 0.0, 0.0);
}

bool AoHistoryCompatible(float4 history, uint material, float expectedDepth, AoGuide g)
{
    return history.y > 0.0 && expectedDepth > 0.0 && material == g.material &&
        abs(history.y - expectedDepth) <= max(0.01, expectedDepth * AoFilterParameters.x) &&
        dot(HsDecodeSurfaceNormal(AoUnpackOct(history.z)), g.normal) >= AoFilterParameters.y;
}
[numthreads(8, 8, 1)]
void GTAOTemporalCS(uint3 dispatch : SV_DispatchThreadID)
{
    if (any(dispatch.xy >= uint2(AoSize.xy))) return;
    int2 pixel = int2(dispatch.xy);
    float4 current = AoRaw.Load(int3(pixel, 0));
    AoGuide g = AoGuideForSample(dispatch.xy);
    float result = current.x;
    float3 bentResult = g.valid ? HsDecodeSurfaceNormal(AoUnpackOct(current.w)) : float3(0.0, 1.0, 0.0);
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
            float4 history = AoPrevious.Load(int3(p, 0));
            uint material = AoPreviousMetadata.Load(int3(p, 0));
            if (!AoHistoryCompatible(history, material, expectedDepth, g)) continue;
            float weight = (x == 0 ? 1.0 - fraction.x : fraction.x) *
                           (y == 0 ? 1.0 - fraction.y : fraction.y);
            sum += history.x * weight;
            bentSum += HsDecodeSurfaceNormal(AoUnpackOct(history.w)) * weight;
            weightSum += weight;
        }
        if (weightSum > 1e-5)
        {
            float lo = current.x, hi = current.x;
            [unroll] for (int y = -1; y <= 1; ++y)
            [unroll] for (int x = -1; x <= 1; ++x)
            {
                // The centre is current itself, which already seeds lo/hi.
                if (x == 0 && y == 0) continue;
                float4 neighbour = AoRaw.Load(int3(AoClampPixel(pixel + int2(x, y), AoSize.xy), 0));
                if (neighbour.y <= 0.0 || abs(neighbour.y - current.y) > max(0.01, current.y * AoFilterParameters.x) ||
                    dot(HsDecodeSurfaceNormal(AoUnpackOct(neighbour.z)), g.normal) < AoFilterParameters.y) continue;
                lo = min(lo, neighbour.x); hi = max(hi, neighbour.x);
            }
            float history = clamp(sum / weightSum, lo, hi);
            const float blend = saturate(AoFilterParameters.z * surfaceHistory.y * weightSum);
            result = lerp(current.x, history, blend);
            if (dot(bentSum, bentSum) > 1e-10)
                bentResult = normalize(lerp(bentResult, normalize(bentSum), blend * 0.85));
        }
    }
    AoHistoryOutput[pixel] = float4(result, current.yz, AoPackOct(HsEncodeSurfaceNormal(bentResult)));
    AoMetadataOutput[pixel] = g.valid ? g.material : 0u;
}

[numthreads(8, 8, 1)]
void GTAOBilateralCS(uint3 dispatch : SV_DispatchThreadID)
{
    if (any(dispatch.xy >= uint2(AoRenderSize.xy))) return;
    AoGuide g = AoLoadGuide(int2(dispatch.xy));
    float visibility = 1.0;
    float3 bentWorld = g.normal;
    if (g.valid)
    {
        float2 samplePixel = ((float2(dispatch.xy) + 0.5) * AoRenderSize.zw - AoJitterUv.xy) * AoSize.xy - 0.5;
        int2 center = int2(floor(samplePixel + 0.5));
        int radius = int(AoSampleCounts.w);
        float sum = 0.0, weightSum = 0.0;
        float3 bentSum = 0.0;
        const float depthWeightScale = -rcp(max(0.01, g.position.z * AoFilterParameters.w));
        [loop] for (int y = -radius; y <= radius; ++y)
        [loop] for (int x = -radius; x <= radius; ++x)
        {
            int2 p = center + int2(x, y);
            if (any(p < 0) || any(p >= int2(AoSize.xy))) continue;
            float4 sample = AoTemporal.Load(int3(p, 0));
            if (sample.y <= 0.0) continue;
            float2 delta = float2(p) - samplePixel;
            // Spatial and depth Gaussians as one exp2: exp2(a) * exp2(b) = exp2(a + b).
            float spatialDepth = exp2(mad(-0.75, dot(delta, delta), abs(sample.y - g.position.z) * depthWeightScale));
            // pow(x, 16) by repeated squaring instead of exp2/log2.
            float normalCos = saturate(dot(HsDecodeSurfaceNormal(AoUnpackOct(sample.z)), g.normal));
            normalCos *= normalCos; normalCos *= normalCos; normalCos *= normalCos;
            float normalWeight = normalCos * normalCos;
            float weight = spatialDepth * normalWeight;
            sum += sample.x * weight;
            bentSum += HsDecodeSurfaceNormal(AoUnpackOct(sample.w)) * weight;
            weightSum += weight;
        }
        if (weightSum > 1e-5)
        {
            visibility = saturate(sum / weightSum);
            if (dot(bentSum, bentSum) > 1e-10) bentWorld = normalize(bentSum);
        }
    }
    AoResolvedOutput[dispatch.xy] = float4(visibility, g.valid ? HsEncodeSurfaceNormal(bentWorld) * 0.5 + 0.5 : float2(0.5, 0.5), g.valid ? 1.0 : 0.0);
}

float AoViewZ(float depth)
{
    return mad(depth, AoViewDepth.x, AoViewDepth.y) * rcp(mad(depth, AoViewDepth.z, AoViewDepth.w));
}

[numthreads(8, 8, 1)]
void ContactShadowCS(uint3 dispatch : SV_DispatchThreadID)
{
    if (any(dispatch.xy >= uint2(AoRenderSize.xy))) return;
    AoGuide g = AoLoadGuide(int2(dispatch.xy));
    float visibility = 1.0;
    if (g.valid && dot(AoTowardLight.xyz, AoTowardLight.xyz) > 1e-8)
    {
        const float3 light = normalize(mul(float4(AoTowardLight.xyz, 0.0), AoWorldToView).xyz);
        const float3 normal = normalize(mul(float4(g.normal, 0.0), AoWorldToView).xyz);
        const float3 view_dir = normalize(-g.position);
        const uint g_flags = HsUnpackSurfaceMetadata(g.material).y;
        const bool receiver_is_grass = (g_flags & HsSurfaceFoliageGrass) != 0u;
        if (!receiver_is_grass && dot(normal, light) <= -0.05)
        {
            AoContactOutput[dispatch.xy] = 1.0;
            return;
        }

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
                    float2 t_max = lerp(0.25, 0.85, AoRandom(dispatch.xy, AoFrameInfo.y * 19u + 7u)) * t_delta;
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

                        const float other_depth = AoDepth.Load(int3(cur, 0));
                        if (other_depth <= 0.0) continue;

                        const float s_mid = 0.5 * (s + s_next);
                        const float inv_w = lerp(inv_w0, inv_w1, s_mid);
                        const float rcp_inv_w = rcp(inv_w);
                        const float sample_z = lerp(z_over_w0, z_over_w1, s_mid) * rcp_inv_w;
                        const float ray_dist = max_dist * (s_mid * inv_w1 * rcp_inv_w);
                        const float other_z = AoViewZ(other_depth);
                        const float gap = sample_z - other_z;

                        const float depth_bias = receiver_is_grass
                            ? max(0.004, sample_z * 0.0018)
                            : max(0.003, sample_z * 0.0012 / ndotv);
                        const float thickness = max(AoContactParameters.y, sample_z * 0.012);
                        if (gap > depth_bias && gap < thickness)
                        {
                            const uint other_meta = AoMetadata.Load(int3(cur, 0));
                            if ((other_meta & HsSurfaceMetadataMaterialMask) == 0u) continue;
                            const bool occluder_is_grass =
                                (HsUnpackSurfaceMetadata(other_meta).y & HsSurfaceFoliageGrass) != 0u;
                            const float near_ramp = smoothstep(depth_bias, depth_bias + max(0.004, sample_z * 0.0015), gap);
                            const float far_ramp = 1.0 - smoothstep(thickness * 0.45, thickness, gap);
                            const float dist_fade = (1.0 - smoothstep(max_dist * 0.65, max_dist, ray_dist)) *
                                                    (1.0 - smoothstep(float(max_steps) * 0.65, float(max_steps), float(step)));
                            const float strength = receiver_is_grass && occluder_is_grass
                                ? 0.35
                                : (occluder_is_grass ? lerp(0.75, 0.30, smoothstep(0.04, 0.40, ray_dist)) : 1.0);
                            visibility = min(visibility, 1.0 - near_ramp * far_ramp * dist_fade * strength);
                            if (visibility <= 0.01) break;
                        }
                    }
                }
            }
        }
    }
    AoContactOutput[dispatch.xy] = visibility;
}
