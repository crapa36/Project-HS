// Native stochastic reflections. Hierarchy cells hold the nearest reversed-Z
// depth (MAX), independently of the farthest-depth culling pyramid.
cbuffer FrameConstants : register(b0)
{
    float4x4 ViewProjection;
    float4x4 PreviousViewProjection;
    float4 TemporalOptions;
    float4 CameraTime;
    float4 LightDirectionIntensity;
    float4 LightColor;
    float4 ScreenSize;
    float4 CameraForwardSoftness;
    float4x4 ShadowViewProjection[3];
    float4 ShadowAtlasScaleOffset[3];
    float4 ShadowAtlasTexelSize;
    uint4 MonsterAssetMeta[6];
    uint4 MonsterClipMeta[6][5];
    float4 RenderOptions;
    uint4 ParticleOptions;
    float4 GrassBenders[32];
    uint4 GrassBenderCount;
    uint4 AuthoredParticleClock;
    uint4 VfxDecalCount;
    uint4 SkinCacheOptions;
    row_major float4x4 InverseViewProjection;
    row_major float4x4 CurrentUnjitteredViewProjection;
    row_major float4x4 PreviousUnjitteredViewProjection;
    float4 SurfaceViewOrigin;
    float4 SurfaceJitterUv;
    float4 LodViewRight;
    float4 LodViewUp;
    float4 LodViewForward;
    float4 LodProjection;
    float4 LodOptions;
    uint4 LodClock;
    uint4 MaterialParameterBases[4];
    uint4 MaterialVaryingMasks[4];
    uint4 MaterialSidecarOffsets[2];
    uint4 MaterialSidecarInfo;
    float4 OutputSize;
    float4 PostOptions;
    float4 MaterialQualityOptions;
    float4 DisplayOptions;
    row_major float4x4 InverseUnjitteredViewProjection;
    float4 LightingOptions;
    uint4 CharacterMaterialParameterBases[2];
    uint4 CharacterMaterialVaryingMasks[2];
    float4 ProbeOptions;
};
#include "screen_reflections_abi.hlsli"

#include "material_parameters.hlsli"
#include "material_sidecar.hlsli"
#include "surface_layout.hlsli"
#include "bsdf_metallic_roughness.hlsli"
#include "screen_reflection_confidence.hlsli"
#include "character_material.hlsli"
#ifdef HS_GENERATED_DEFERRED_MATERIALS
#include "deferred_materials.generated.hlsli"
#endif
#include "deferred_surface.hlsli"

uint2 SsrLevelActive(uint level)
{
    // Ceiling division by a power of two; a shift avoids an integer divide per trace step.
    uint scale = 1u << level;
    return (uint2(SsrRenderSize.xy) + scale - 1u) >> level;
}
uint SsrDepthIndex(uint2 pixel, uint level)
{
    return SsrHierarchyLevels[level].z + pixel.y * SsrHierarchyLevels[level].x + pixel.x;
}
groupshared float SsrDepthTile8[64];
groupshared float SsrDepthTile4[16];
[numthreads(8, 8, 1)]
void ScreenReflectionDepthReduceCS(uint3 dispatch : SV_DispatchThreadID,
    uint3 local : SV_GroupThreadID, uint3 group : SV_GroupID)
{
    const uint level = SsrHierarchyLevel;
    if (level >= SsrFrameInfo.z) return;
    float nearest = 0.0;
    // Level 0 copies depth in the same dispatch that folds levels 1 and 2, so
    // no separate init pass and barrier precede the first reduction.
    if (level == 0u)
    {
        if (all(dispatch.xy < SsrLevelActive(0u)))
        {
            nearest = SurfaceDepth.Load(int3(dispatch.xy, 0));
            SsrClosestDepth[SsrDepthIndex(dispatch.xy, 0u)] = nearest;
        }
    }
    else if (all(dispatch.xy < SsrLevelActive(level)))
    {
        const uint2 previousActive = SsrLevelActive(level - 1u);
        [unroll] for (uint y = 0; y < 2; ++y)
        [unroll] for (uint x = 0; x < 2; ++x)
        {
            const uint2 p = dispatch.xy * 2u + uint2(x, y);
            if (all(p < previousActive)) nearest = max(nearest, SsrClosestDepth[SsrDepthIndex(p, level - 1u)]);
        }
        SsrClosestDepth[SsrDepthIndex(dispatch.xy, level)] = nearest;
    }
    // Invalid edge lanes supply the zero identity; every lane reaches each group barrier.
    SsrDepthTile8[local.y * 8u + local.x] = nearest;
    if (level + 1u >= SsrFrameInfo.z) return;
    GroupMemoryBarrierWithGroupSync();
    if (all(local.xy < 4u))
    {
        const uint source = local.y * 16u + local.x * 2u;
        const float reduced = max(max(SsrDepthTile8[source], SsrDepthTile8[source + 1u]),
            max(SsrDepthTile8[source + 8u], SsrDepthTile8[source + 9u]));
        SsrDepthTile4[local.y * 4u + local.x] = reduced;
        const uint2 p = group.xy * 4u + local.xy;
        if (all(p < SsrLevelActive(level + 1u)))
            SsrClosestDepth[SsrDepthIndex(p, level + 1u)] = reduced;
    }
    if (level + 2u >= SsrFrameInfo.z) return;
    GroupMemoryBarrierWithGroupSync();
    if (all(local.xy < 2u))
    {
        const uint source = local.y * 8u + local.x * 2u;
        const float reduced = max(max(SsrDepthTile4[source], SsrDepthTile4[source + 1u]),
            max(SsrDepthTile4[source + 4u], SsrDepthTile4[source + 5u]));
        const uint2 p = group.xy * 2u + local.xy;
        if (all(p < SsrLevelActive(level + 2u)))
            SsrClosestDepth[SsrDepthIndex(p, level + 2u)] = reduced;
    }
}
float SsrRandom(uint2 pixel, uint sample, uint dimension)
{
    const float ign = frac(52.9829189 * frac(dot(float2(pixel), float2(0.06711056, 0.00583715))));
    // Advance by the per-frame sample count so frames never reuse indices; the
    // floor of 2 keeps the established 1- and 2-sample sequences.
    const float r2 = frac(ign + float(SsrFrameInfo.y * max(SsrBudget.x, 2u) + sample) * (dimension == 0u ? 0.7548776662 : (dimension == 1u ? 0.5698402910 : 0.4301597090)));
    return r2;
}
float4 SsrCurrentDepthParameters()
{
    return float4(SsrProjection[2][2], SsrProjection[2][3], SsrProjection[3][2], SsrProjection[3][3]);
}
float3 SsrRelativePosition(int2 pixel, float depth)
{
    float2 uv = (float2(pixel) + 0.5) * SsrRenderSize.zw;
    float4 world = mul(float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), depth, 1.0), SsrInverseViewProjection);
    return world.xyz / world.w;
}
float SsrReflectionRoughness(HsSurfaceClosure closure)
{
    float roughness = closure.roughness;
    if (closure.coat_weight > 0.0) roughness = min(roughness, closure.coat_roughness);
    if (closure.sheen_weight > 0.0) roughness = min(roughness, closure.sheen_roughness);
    return saturate(roughness);
}
struct SsrGuide
{
    int2 pixel;
    float depth, view_depth, roughness;
    float3 relative, normal;
    uint2 metadata;
    bool valid;
    HsSurfaceClosure closure; // Decoded once by SsrLoadGuide.
};
HsSurfaceClosure SsrLoadClosure(SsrGuide g)
{
    const int3 pixel = int3(g.pixel, 0);
    const float4 material = GBufferMaterial.Load(pixel);
    HsSurfaceClosure closure = HsReflectionLoadClosure(uint2(g.pixel), g.metadata,
        GBufferBase.Load(pixel), GBufferNormal.Load(pixel).xy, material);
    if (material.a > 0.001 && !closure.unlit && HsBsdfThinTransmissionWeight(closure) <= 0.0)
        HsApplyWetSurface(closure, saturate(material.a));
    return closure;
}
// Depth/metadata/model validity only; SsrFinishGuide decodes the closure.
SsrGuide SsrLoadGuideHeader(int2 pixel)
{
    SsrGuide g = (SsrGuide)0;
    g.pixel = clamp(pixel, int2(0, 0), int2(SsrRenderSize.xy) - 1);
    g.depth = SurfaceDepth.Load(int3(g.pixel, 0));
    g.metadata = HsUnpackSurfaceMetadata(GBufferMetadata.Load(int3(g.pixel, 0)));
    g.valid = HsSurfaceValid(g.depth, g.metadata);
    if (g.valid)
    {
        const uint model = HsSurfaceModel(g.metadata);
        g.valid = model == HsSurfaceModelEnvironment ||
            HsCharacterOpaqueOrdinalValid(g.metadata.x - HsCharacterMaterialIdBase);
    }
    return g;
}
void SsrFinishGuide(inout SsrGuide g)
{
    if (g.valid)
    {
        g.closure = SsrLoadClosure(g);
        g.relative = SsrRelativePosition(g.pixel, g.depth);
        g.view_depth = mul(float4(g.relative, 0.0), SsrWorldToView).z;
        g.normal = normalize(g.closure.normal);
        g.roughness = SsrReflectionRoughness(g.closure);
        g.valid = !g.closure.unlit && all(isfinite(g.relative)) && g.view_depth > 0.0;
    }
}
SsrGuide SsrLoadGuide(int2 pixel)
{
    SsrGuide g = SsrLoadGuideHeader(pixel);
    SsrFinishGuide(g);
    return g;
}
void SsrPickDeeper(SsrGuide candidate, uint candidateBit, uint pending, inout uint bestBit, inout SsrGuide best)
{
    if ((pending & candidateBit) != 0u && (bestBit == 0u || candidate.depth > best.depth))
    {
        best = candidate;
        bestBit = candidateBit;
    }
}
SsrGuide SsrGuideForTrace(uint2 tracePixel)
{
    float2 rasterPixel = ((float2(tracePixel) + 0.5) * SsrTraceSize.zw + SsrJitterUv.xy) * SsrRenderSize.xy;
    bool halfResolution = any(SsrTraceSize.xy < SsrRenderSize.xy);
    int2 first = int2(floor(rasterPixel - 0.5));
    if (!halfResolution) return SsrLoadGuide(int2(floor(rasterPixel)));
    // Selects the deepest fully valid footprint guide, earliest on ties, exactly
    // as a sequential scan would, but decodes material closures in depth order
    // so usually only the selected one is decoded.
    const SsrGuide c0 = SsrLoadGuideHeader(first);
    const SsrGuide c1 = SsrLoadGuideHeader(first + int2(1, 0));
    const SsrGuide c2 = SsrLoadGuideHeader(first + int2(0, 1));
    const SsrGuide c3 = SsrLoadGuideHeader(first + int2(1, 1));
    uint pending = (c0.valid ? 1u : 0u) | (c1.valid ? 2u : 0u) | (c2.valid ? 4u : 0u) | (c3.valid ? 8u : 0u);
    [loop] for (uint attempt = 0u; attempt < 4u && pending != 0u; ++attempt)
    {
        SsrGuide best = (SsrGuide)0;
        uint bestBit = 0u;
        SsrPickDeeper(c0, 1u, pending, bestBit, best);
        SsrPickDeeper(c1, 2u, pending, bestBit, best);
        SsrPickDeeper(c2, 4u, pending, bestBit, best);
        SsrPickDeeper(c3, 8u, pending, bestBit, best);
        SsrFinishGuide(best);
        if (best.valid) return best;
        pending &= ~bestBit;
    }
    SsrGuide none = c0;
    none.valid = false;
    return none;
}
uint SsrPackNormalRoughness(float3 normal, float roughness)
{
    uint2 oct = uint2(round(saturate(HsEncodeSurfaceNormal(normal) * 0.5 + 0.5) * 1023.0));
    return oct.x | (oct.y << 10u) | (uint(round(saturate(roughness) * 4095.0)) << 20u);
}
float3 SsrUnpackNormal(uint packed)
{
    return HsDecodeSurfaceNormal(float2(packed & 1023u, (packed >> 10u) & 1023u) / 1023.0 * 2.0 - 1.0);
}
float SsrUnpackRoughness(uint packed) { return float(packed >> 20u) / 4095.0; }
bool SsrCompatiblePacked(uint4 validation, float3 normal, float roughness, uint packedMetadata,
    float expectedDepth, float depthTolerance, out float ndotg)
{
    ndotg = 0.0;
    const float previousDepth = asfloat(validation.x);
    if (expectedDepth <= 0.0 || previousDepth <= 0.0 || validation.z != packedMetadata) return false;
    if (abs(previousDepth - expectedDepth) > depthTolerance) return false;
    if (abs(SsrUnpackRoughness(validation.y) - roughness) > SsrFilterParameters.w) return false;
    ndotg = dot(SsrUnpackNormal(validation.y), normal);
    return ndotg >= SsrFilterParameters.y;
}

// Projection maps a 3D line to a line in UV and device depth. Walking that
// projected segment gives perspective-correct cell intersections, unlike a
// fixed world-distance stride that can jump across small foreground surfaces.
float SsrBoundExit(float start, float delta)
{
    if (delta > 1e-8) return (1.0 - start) / delta;
    if (delta < -1e-8) return -start / delta;
    return 1.0;
}
bool SsrTraceRay(SsrGuide source, float3 directionWorld, out int2 hitPixel, out float confidence)
{
    hitPixel = 0; confidence = 0.0;
    const float4 depthParams = SsrCurrentDepthParameters();
    float3 start = mul(float4(source.relative + source.normal * SsrTraceParameters.z, 0.0), SsrWorldToView).xyz;
    float3 direction = normalize(mul(float4(directionWorld, 0.0), SsrWorldToView).xyz);
    float distance = SsrTraceParameters.x;
    float nearDepth = max(HsDeviceToViewDepth(1.0, depthParams), 1e-4);
    if (direction.z < 0.0) distance = min(distance, (start.z - nearDepth * 1.001) / -direction.z);
    if (distance <= 0.0) return false;
    float4 startClip = mul(float4(start, 1.0), SsrProjection);
    float4 endClip = mul(float4(start + direction * distance, 1.0), SsrProjection);
    if (startClip.w <= 0.0 || endClip.w <= 0.0) return false;
    float3 a = startClip.xyz / startClip.w;
    float3 b = endClip.xyz / endClip.w;
    a.xy = a.xy * float2(0.5, -0.5) + 0.5;
    b.xy = b.xy * float2(0.5, -0.5) + 0.5;
    if (any(a.xy < 0.0) || any(a.xy >= 1.0)) return false;
    float3 delta = b - a;
    float exit = min(1.0, min(SsrBoundExit(a.x, delta.x), SsrBoundExit(a.y, delta.y)));
    exit = min(exit, SsrBoundExit(a.z, delta.z));
    float pixelSpan = max(abs(delta.x) * SsrRenderSize.x, abs(delta.y) * SsrRenderSize.y);
    float epsilon = 1e-3 / max(pixelSpan, 1.0);
    float cursor = epsilon;
    uint maximumLevel = min(SsrBudget.w, SsrFrameInfo.z - 1u);
    const bool validDeltaX = abs(delta.x) > 1e-8;
    const bool validDeltaY = abs(delta.y) > 1e-8;
    const float invDeltaX = validDeltaX ? rcp(delta.x) : 0.0;
    const float invDeltaY = validDeltaY ? rcp(delta.y) : 0.0;
    const float2 boundaryStep = float2(delta.x >= 0.0 ? 1.0 : 0.0, delta.y >= 0.0 ? 1.0 : 0.0);
    uint level = 0;
    [loop] for (uint iteration = 0; iteration < SsrBudget.y && cursor < exit; ++iteration)
    {
        float3 sample_position = a + delta * cursor;
        if (any(sample_position.xy < 0.0) || any(sample_position.xy >= 1.0)) break;
        float cellScale = float(1u << level);
        // 2^-level built from its exponent bits: scaling by it is exactly the old divide.
        float2 cells = sample_position.xy * SsrRenderSize.xy * asfloat((127u - level) << 23u);
        uint2 cell = uint2(floor(cells));
        if (any(cell >= SsrLevelActive(level))) break;
        float2 boundary = (float2(cell) + boundaryStep) * cellScale * SsrRenderSize.zw;
        float nextX = validDeltaX ? (boundary.x - a.x) * invDeltaX : exit;
        float nextY = validDeltaY ? (boundary.y - a.y) * invDeltaY : exit;
        float next = min(exit, min(nextX, nextY));
        next = max(next, cursor + epsilon);
        float nearest = SsrClosestDepth[SsrDepthIndex(cell, level)];
        float endDepth = a.z + delta.z * min(next, exit);
        // Both ends in front of the closest depth guarantee an empty segment.
        bool inFront = nearest == 0.0 || min(sample_position.z, endDepth) > nearest;
        if (!inFront && level > 0)
        {
            --level;
            continue;
        }
        if (!inFront)
        {
            float sample = abs(delta.z) > 1e-8 ? clamp((nearest - a.z) / delta.z, cursor, min(next, exit)) : cursor;
            float rayDepth = HsDeviceToViewDepth(a.z + delta.z * sample, depthParams);
            float sceneDepth = HsDeviceToViewDepth(nearest, depthParams);
            float gap = rayDepth - sceneDepth;
            int2 pixel = int2(cell);
            const float thickness = max(SsrTraceParameters.y, sceneDepth * 0.025);
            if (any(pixel != source.pixel) && gap >= -1e-4 && gap <= thickness)
            {
                float2 uv = (float2(pixel) + 0.5) * SsrRenderSize.zw;
                float3 hitNormal = HsDecodeSurfaceNormal(GBufferNormal.Load(int3(pixel, 0)));
                uint hitMetadata = GBufferMetadata.Load(int3(pixel, 0));
                if ((hitMetadata & HsSurfaceMetadataMaterialMask) != 0u && dot(hitNormal, -directionWorld) > 0.0)
                {
                    float edge = min(min(uv.x, uv.y), min(1.0 - uv.x, 1.0 - uv.y));
                    confidence = saturate(edge / 0.05) * (1.0 - smoothstep(thickness * 0.5, thickness, max(gap, 0.0)));
                    hitPixel = pixel;
                    return confidence > 0.0;
                }
            }
        }
        cursor = next + epsilon;
        level = min(level + 1u, maximumLevel);
    }
    return false;
}
[numthreads(8, 8, 1)]
void ScreenReflectionTraceCS(uint3 dispatch : SV_DispatchThreadID)
{
    if (any(dispatch.xy >= uint2(SsrTraceSize.xy))) return;
    SsrGuide g = SsrGuideForTrace(dispatch.xy);
    // Share the selected surface guide with temporal/spatial filtering before
    // the ray's thin-surface orientation changes its lighting normal.
    SsrCurrentValidation[dispatch.xy] = g.valid
        ? uint4(asuint(g.view_depth), SsrPackNormalRoughness(g.normal, g.roughness),
            HsPackSurfaceMetadata(g.metadata), uint(g.pixel.x) | (uint(g.pixel.y) << 16u)) : uint4(0, 0, 0, 0);
    float4 accumulated = 0.0;
    if (g.valid && g.roughness < SsrTraceParameters.w)
    {
        float3 view = normalize(-g.relative);
        const HsSurfaceClosure closure = HsBsdfOrientThinSurface(g.closure, view);
        g.normal = normalize(closure.normal);
        const float ao = SsrAmbientVisibilityEnabled != 0u ? SsrAmbientVisibility.Load(int3(g.pixel, 0)).x : 1.0;
        const float effective_ao = saturate(closure.ao * ao);
        const float no_v = max(dot(g.normal, view), 1e-4);
        const float visibility = saturate(pow(max(no_v + effective_ao, 1e-4), exp2(-16.0 * g.roughness - 1.0)) - 1.0 + effective_ao);
        uint samples = max(SsrBudget.x, 1u);
        [loop] for (uint sampleIndex = 0; sampleIndex < samples; ++sampleIndex)
        {
            HsBsdfSampleResult sample = HsBsdfSampleSpecularPrepared(closure, view,
                SsrRandom(dispatch.xy, sampleIndex, 0),
                float2(SsrRandom(dispatch.xy, sampleIndex, 1), SsrRandom(dispatch.xy, sampleIndex, 2)));
            float cosine = dot(g.normal, sample.wi);
            if (!sample.valid || sample.pdf <= 0.0 || cosine <= 0.0) continue;
            int2 hitPixel; float confidence;
            if (!SsrTraceRay(g, sample.wi, hitPixel, confidence)) continue;
            float3 diffuse, specular;
            HsBsdfEvaluateComponents(closure, view, sample.wi, diffuse, specular);
            // Trace the lighting snapshot before replacement, excluding its
            // view-dependent environment specular. There is no SSR feedback.
            float3 radiance = max(SsrOpaqueHDR.Load(int3(hitPixel, 0)).rgb -
                                  SsrEnvironmentSpecular.Load(int3(hitPixel, 0)).rgb, 0.0);
            float3 contribution = radiance * specular * (cosine * visibility / sample.pdf);
            if (!all(isfinite(contribution))) continue;
            accumulated += HsSsrContribution(contribution, confidence);
        }
        // Include null VNDF, opposite-sheet and miss samples in the original
        // sampling denominator; resampling or survivor normalization is biased.
        accumulated /= float(samples);
        accumulated *= 1.0 - smoothstep(SsrTraceParameters.w * 0.8, SsrTraceParameters.w, g.roughness);
    }
    SsrRawOutput[dispatch.xy] = float4(max(accumulated.rgb, 0.0), saturate(accumulated.a));
}
[numthreads(8, 8, 1)]
void ScreenReflectionTemporalCS(uint3 dispatch : SV_DispatchThreadID)
{
    if (any(dispatch.xy >= uint2(SsrTraceSize.xy))) return;
    uint2 pixel = dispatch.xy;
    float4 current = SsrRawOutput[pixel], result = current;
    const uint4 selected = SsrCurrentValidation[pixel];
    if (SsrFrameInfo.x == 0u || selected.x == 0u)
    {
        SsrCurrentRadiance[pixel] = current;
        return;
    }
    // Trace owns the nearest-surface choice, including jitter, edge clamping and depth ties.
    SsrGuide g = (SsrGuide)0;
    g.valid = true;
    g.pixel = int2(selected.w & 0xffffu, selected.w >> 16u);
    g.metadata = HsUnpackSurfaceMetadata(selected.z);
    g.view_depth = asfloat(selected.x);
    float2 motion = SsrMotion.Load(int3(g.pixel, 0));
    float2 surfaceHistory = SsrSurfaceHistory.Load(int3(g.pixel, 0));
    // MV is previous-current unjittered UV. Histories are sampled on their
    // logical unjittered grid; each stored guide came from its jittered raster.
    float2 previousUv = (float2(g.pixel) + 0.5) * SsrRenderSize.zw - SsrJitterUv.xy + motion;
    if (surfaceHistory.y > 0.0 && all(isfinite(motion)) &&
        all(previousUv >= 0.0) && all(previousUv < 1.0))
    {
        // Keep full precision on the current side of the compatibility thresholds.
        const HsSurfaceClosure closure = SsrLoadClosure(g);
        g.normal = normalize(closure.normal);
        g.roughness = SsrReflectionRoughness(closure);
        const uint packedMetadata = selected.z;
        float expectedDepth = HsDeviceToViewDepth(surfaceHistory.x, SsrPreviousDepthParameters);
        const float expectedTolerance = max(0.01, expectedDepth * SsrFilterParameters.x);
        float2 previousPixel = previousUv * SsrPreviousTraceSize.xy - 0.5;
        int2 first = int2(floor(previousPixel));
        float2 fraction = frac(previousPixel);
        float4 history = 0.0; float weightSum = 0.0;
        [unroll] for (int y = 0; y < 2; ++y)
        [unroll] for (int x = 0; x < 2; ++x)
        {
            int2 p = first + int2(x, y);
            if (any(p < 0) || any(p >= int2(SsrPreviousTraceSize.xy))) continue;
            float ndotg;
            if (!SsrCompatiblePacked(SsrPreviousValidation[p], g.normal, g.roughness, packedMetadata,
                    expectedDepth, expectedTolerance, ndotg)) continue;
            float weight = (x == 0 ? 1.0 - fraction.x : fraction.x) * (y == 0 ? 1.0 - fraction.y : fraction.y);
            history += SsrPreviousRadiance[p] * weight; weightSum += weight;
        }
        if (weightSum > 1e-5)
        {
            float3 lo = current.rgb, hi = current.rgb;
            const float currentTolerance = max(0.01, g.view_depth * SsrFilterParameters.x);
            [unroll] for (int y = -1; y <= 1; ++y)
            [unroll] for (int x = -1; x <= 1; ++x)
            {
                int2 p = clamp(int2(pixel) + int2(x, y), int2(0, 0), int2(SsrTraceSize.xy) - 1);
                float3 value;
                if (all(uint2(p) == pixel))
                {
                    value = current.rgb;
                }
                else
                {
                    // Use the same packed guide contract as history/spatial;
                    // do not decode material closures for every neighbor.
                    float ndotg;
                    if (!SsrCompatiblePacked(SsrCurrentValidation[p], g.normal, g.roughness, packedMetadata,
                            g.view_depth, currentTolerance, ndotg)) continue;
                    value = SsrRawOutput[p].rgb;
                }
                lo = min(lo, value); hi = max(hi, value);
            }
            history /= weightSum; history.rgb = clamp(history.rgb, lo, hi);
            float blend = saturate(SsrFilterParameters.z * surfaceHistory.y * weightSum);
            result = lerp(current, history, blend);
            if (current.a <= 0.0)
                result *= 0.75;
        }
    }
    SsrCurrentRadiance[pixel] = result;
}
[numthreads(8, 8, 1)]
void ScreenReflectionSpatialCS(uint3 dispatch : SV_DispatchThreadID)
{
    if (any(dispatch.xy >= uint2(SsrRenderSize.xy))) return;
    SsrGuide g = SsrLoadGuide(int2(dispatch.xy));
    float4 sum = 0.0; float weightSum = 0.0;
    if (g.valid && g.roughness < SsrTraceParameters.w + SsrFilterParameters.w + 1e-3)
    {
        float2 samplePixel = ((float2(dispatch.xy) + 0.5) * SsrRenderSize.zw - SsrJitterUv.xy) * SsrTraceSize.xy - 0.5;
        int2 center = int2(floor(samplePixel + 0.5));
        int radius = int(SsrBudget.z);
        const uint packedMetadata = HsPackSurfaceMetadata(g.metadata);
        const float depthTolerance = max(0.01, g.view_depth * SsrFilterParameters.x);
        const float invDepthTolerance = rcp(depthTolerance);
        const float inv_sigma2 = lerp(6.0, 0.55, saturate(g.roughness * 1.6));
        [loop] for (int y = -radius; y <= radius; ++y)
        [loop] for (int x = -radius; x <= radius; ++x)
        {
            int2 p = center + int2(x, y);
            if (any(p < 0) || any(p >= int2(SsrTraceSize.xy))) continue;
            uint4 guide = SsrCurrentValidation[p];
            float ndotg;
            if (!SsrCompatiblePacked(guide, g.normal, g.roughness, packedMetadata,
                    g.view_depth, depthTolerance, ndotg)) continue;
            float2 delta = float2(p) - samplePixel;
            float n = saturate(ndotg);
            float n2 = n * n;
            float n4 = n2 * n2;
            float n8 = n4 * n4;
            float normalWeight = n8 * n8;
            // Spatial and depth weights as one exp2: exp2(a) * exp2(b) = exp2(a + b).
            float weight = exp2(-inv_sigma2 * dot(delta, delta) - abs(asfloat(guide.x) - g.view_depth) * invDepthTolerance) *
                normalWeight;
            sum += SsrCurrentRadiance[p] * weight; weightSum += weight;
        }
    }
    int3 pixel = int3(dispatch.xy, 0);
    float4 opaque = SsrOpaqueHDR.Load(pixel);
    float3 replaced = opaque.rgb;
    if (weightSum > 1e-5)
    {
        const float4 reflection = sum / weightSum;
        float3 environment = SsrEnvironmentSpecular.Load(pixel).rgb;
        replaced = HsSsrCompose(opaque.rgb, environment, reflection);
    }
    SsrComposed[dispatch.xy] = float4(clamp(replaced, 0.0, 65000.0), opaque.a);
}
