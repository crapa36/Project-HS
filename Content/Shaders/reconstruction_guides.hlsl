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

    // XeSS RPM has unjittered input coordinates; other SR masks align with the
    // jittered color/depth sample. Never sample the capacity edge.
    float2 maskUv = rasterUv + (GuideFrameInfo.w != 0 ? GuideJitterUv.xy : float2(0.0, 0.0));
    int2 maskPixel = clamp(int2(maskUv * GuideRenderSize.xy), int2(0, 0), int2(GuideRenderSize.xy) - 1);
    // Without the RPM offset the mask texel is normally this thread's texel;
    // then every mask-side fetch below repeats a fetch already made above.
    const bool maskIsPixel = all(maskPixel == pixel);
    float exposure = GuideCurrentExposure[0];
    float3 composite = GuideComposite.Load(int3(maskPixel, 0)).rgb * exposure;
    float3 opaque = GuideOpaque.Load(int3(maskPixel, 0)).rgb * exposure;
    float3 difference = abs(composite - opaque);
    float colorReactive = max(difference.r, max(difference.g, difference.b)) /
                          max(1.0, max(composite.r, max(composite.g, composite.b)));
    const float2 mask_revealage = GuideRevealage.Load(int3(maskPixel, 0));
    float coverage = 1.0 - saturate(mask_revealage.r);
    bool maskTransparent = transparent;
    bool maskSurface = surface;
    if (!maskIsPixel)
    {
        float maskDepth;
        maskTransparent = GuideSelectTransparent(maskPixel, GuideDepth.Load(int3(maskPixel, 0)), maskDepth);
        maskSurface = maskTransparent || (maskDepth > 0.0 &&
            (GuideMetadata.Load(int3(maskPixel, 0)) & HsSurfaceMetadataMaterialMask) != 0u);
    }
    float confidence = maskTransparent ? saturate(GuideTransparentHistory.Load(int3(maskPixel, 0)).y)
        : maskSurface ? saturate(GuideSurfaceHistory.Load(int3(maskPixel, 0)).y) : 1.0;
    bool maskMotionValid;
    if (!maskSurface && maskIsPixel)
    {
        // Same sky texel: validity only fails where the view ray leaves the
        // previous frustum's w > 0 half-space, which a sub-pixel jitter shift
        // cannot move by a visible amount. Reuse the projection made above.
        maskMotionValid = motionValid;
    }
    else if (!maskSurface)
    {
        float2 maskMotion;
        maskMotionValid = GuideSkyMotion(rasterUv, maskMotion);
    }
    else if (maskIsPixel)
    {
        maskMotionValid = surfaceMotionFinite;
    }
    else
    {
        const float2 maskMotion = maskTransparent ? GuideTransparentMotion.Load(int3(maskPixel, 0))
            : GuideNativeMotion.Load(int3(maskPixel, 0));
        maskMotionValid = all(isfinite(maskMotion));
    }
    float responsive = max(coverage * GuideReactiveParameters.x, colorReactive * GuideReactiveParameters.y);
    float maskOverlay = 0.0;
    if (GuideReactiveParameters.z > 0.0)
    {
        maskOverlay = GuideScreenOverlayAlpha.Load(int3(maskPixel, 0));
        responsive = max(responsive, maskOverlay);
    }
    float maskOpacity = 0.0;
    float maskTransportCoverage = 0.0;
    if (maskTransparent)
    {
        maskOpacity = GuideTransparentClassification.Load(int3(maskPixel, 0)).z;
        const float2 transport = GuideTransparentTransport.Load(int3(maskPixel, 0));
        maskTransportCoverage = transport.x;
        responsive = max(responsive, maskOpacity * (1.0 - confidence));
        responsive = max(responsive, max(transport.x * colorReactive, transport.y * (1.0 - confidence)));
    }
    if (GuideFrameInfo.y != 0 && mask_revealage.g > 0.0)
        responsive = 1.0;
    responsive = max(responsive, 1.0 - confidence);
    if (!maskMotionValid || GuideFrameInfo.x == 0) responsive = 1.0;
    GuideResponsiveOutput[pixel] = saturate(responsive);
    // FSR's composition mask identifies pixels whose color contains transparent
    // or refractive composition and should not retain ordinary opaque history.
    // Coverage is independent of the responsive/confidence/color-change mask.
    if (GuideFrameInfo.z != 0)
    {
        // Branches rather than ?: so the repeated fetches are actually skipped.
        float2 revealage = mask_revealage;
        if (!maskIsPixel) revealage = GuideRevealage.Load(int3(pixel, 0));
        float composition = 1.0 - saturate(revealage.r);
        if (GuideReactiveParameters.z > 0.0)
        {
            float overlay = maskOverlay;
            if (!maskIsPixel) overlay = GuideScreenOverlayAlpha.Load(int3(pixel, 0));
            composition = max(composition, overlay);
        }
        if (transparent)
        {
            // maskIsPixel implies maskTransparent == transparent, so the mask
            // fetches above are the same texels.
            float opacity = maskOpacity;
            float transport_coverage = maskTransportCoverage;
            if (!maskIsPixel)
            {
                opacity = GuideTransparentClassification.Load(int3(pixel, 0)).z;
                transport_coverage = GuideTransparentTransport.Load(int3(pixel, 0)).x;
            }
            composition = max(composition, saturate(opacity));
            composition = max(composition, saturate(transport_coverage));
        }
        if (GuideFrameInfo.y != 0 && revealage.g > 0.0) composition = 1.0;
        GuideCompositionOutput[pixel] = saturate(composition);
    }
    if (all(dispatch.xy == uint2(0, 0))) GuideExposureOutput[uint2(0, 0)] = exposure;
}
