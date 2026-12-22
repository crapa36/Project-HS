#include "surface_metadata.hlsli"

#include "reconstruction_guides_abi.hlsli"

bool GuideSelectTransparent(int2 pixel, float opaqueDepth, out float depth)
{
    depth = opaqueDepth;
    if (GuideFrameInfo.y == 0) return false;
    float front = GuideTransparentDepth.Load(int3(pixel, 0));
    float opacity = GuideTransparentClassification.Load(int3(pixel, 0)).z;
    if (front <= opaqueDepth || opacity <= 0.0 || GuideTransparentMetadata.Load(int3(pixel, 0)).x == 0)
        return false;
    depth = front;
    return true;
}

bool GuideSkyMotion(float2 currentUv, out float2 motion)
{
    float4 world = mul(float4(currentUv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0),
                       GuideInverseUnjitteredViewProjection);
    float3 ray = abs(world.w) > 1e-6 ? world.xyz / world.w - GuideCameraOrigin.xyz : world.xyz;
    float4 previous = mul(float4(ray, 0.0), GuidePreviousUnjitteredViewProjection);
    motion = 0.0;
    if (!all(isfinite(previous)) || previous.w <= 0.0) return false;
    float2 previousUv = previous.xy / previous.w * float2(0.5, -0.5) + 0.5;
    motion = previousUv - currentUv;
    return all(isfinite(motion));
}

[numthreads(8, 8, 1)]
void ReconstructionGuidesCS(uint3 dispatch : SV_DispatchThreadID)
{
    if (any(dispatch.xy >= uint2(GuideRenderSize.xy))) return;
    int2 pixel = int2(dispatch.xy);
    float2 rasterUv = (float2(pixel) + 0.5) * GuideRenderSize.zw;
    float2 unjitteredUv = rasterUv - GuideJitterUv.xy;
    float currentDepth;
    bool transparent = GuideSelectTransparent(pixel, GuideDepth.Load(int3(pixel, 0)), currentDepth);
    bool surface = transparent || (currentDepth > 0.0 &&
        (GuideMetadata.Load(int3(pixel, 0)) & HsSurfaceMetadataMaterialMask) != 0u);
    float2 motion = transparent ? GuideTransparentMotion.Load(int3(pixel, 0))
        : surface ? GuideNativeMotion.Load(int3(pixel, 0)) : float2(0.0, 0.0);
    // For surfaces this is also the mask's motion validity at the same texel.
    const bool surfaceMotionFinite = all(isfinite(motion));
    bool motionValid = surfaceMotionFinite;
    if (!surface) motionValid = GuideSkyMotion(unjitteredUv, motion);
    if (!motionValid) motion = 0.0;
    // SDK low-resolution depth and MV describe the same nearest real surface.
    // Both guides remain undilated in the jittered active rectangle.
    GuideDepthOutput[pixel] = currentDepth;
    GuideMotionOutput[pixel] = motion;

    // All remaining SR providers align masks with the jittered color/depth
    // sample. Reuse the fetches already made above for this pixel.
    float exposure = GuideCurrentExposure[0];
    float3 composite = GuideComposite.Load(int3(pixel, 0)).rgb * exposure;
    float3 opaque = GuideOpaque.Load(int3(pixel, 0)).rgb * exposure;
    float3 difference = abs(composite - opaque);
    float colorReactive = max(difference.r, max(difference.g, difference.b)) /
                          max(1.0, max(composite.r, max(composite.g, composite.b)));
    const float2 revealage = GuideRevealage.Load(int3(pixel, 0));
    float coverage = 1.0 - saturate(revealage.r);
    float confidence = transparent ? saturate(GuideTransparentHistory.Load(int3(pixel, 0)).y)
        : surface ? saturate(GuideSurfaceHistory.Load(int3(pixel, 0)).y) : 1.0;
    float responsive = max(coverage * GuideReactiveParameters.x, colorReactive * GuideReactiveParameters.y);
    float overlay = 0.0;
    if (GuideReactiveParameters.z > 0.0)
    {
        overlay = GuideScreenOverlayAlpha.Load(int3(pixel, 0));
        responsive = max(responsive, overlay);
    }
    float opacity = 0.0;
    float transport_coverage = 0.0;
    if (transparent)
    {
        opacity = GuideTransparentClassification.Load(int3(pixel, 0)).z;
        const float2 transport = GuideTransparentTransport.Load(int3(pixel, 0));
        transport_coverage = transport.x;
        responsive = max(responsive, opacity * (1.0 - confidence));
        responsive = max(responsive, max(transport.x * colorReactive, transport.y * (1.0 - confidence)));
    }
    if (GuideFrameInfo.y != 0 && revealage.g > 0.0)
        responsive = 1.0;
    responsive = max(responsive, 1.0 - confidence);
    if (!motionValid || GuideFrameInfo.x == 0) responsive = 1.0;
    GuideResponsiveOutput[pixel] = saturate(responsive);
    // FSR's composition mask identifies pixels whose color contains transparent
    // or refractive composition and should not retain ordinary opaque history.
    // Coverage is independent of the responsive/confidence/color-change mask.
    if (GuideFrameInfo.z != 0)
    {
        float composition = coverage;
        if (GuideReactiveParameters.z > 0.0)
            composition = max(composition, overlay);
        if (transparent)
        {
            composition = max(composition, saturate(opacity));
            composition = max(composition, saturate(transport_coverage));
        }
        if (GuideFrameInfo.y != 0 && revealage.g > 0.0) composition = 1.0;
        GuideCompositionOutput[pixel] = saturate(composition);
    }
    if (all(dispatch.xy == uint2(0, 0))) GuideExposureOutput[uint2(0, 0)] = exposure;
}
