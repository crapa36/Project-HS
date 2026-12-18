#ifndef HS_PROJECT_POST_PROCESS_HLSLI
#define HS_PROJECT_POST_PROCESS_HLSLI

float2 HsActiveRenderTextureUv(float2 logical_uv, uint2 physical_extent)
{
    return clamp(logical_uv * ScreenSize.xy, 0.5, ScreenSize.xy - 0.5) /
        float2(physical_extent);
}

float4 CompositePS(FullScreenOutput input) : SV_Target0
{
    uint hdr_width, hdr_height, accumulation_width, accumulation_height;
    uint revealage_width, revealage_height;
    HdrColor.GetDimensions(hdr_width, hdr_height);
    OitAccumulation.GetDimensions(accumulation_width, accumulation_height);
    OitRevealage.GetDimensions(revealage_width, revealage_height);
    float2 warped_uv = input.Uv;
    [branch] if ((LodClock.w & HS_FRAME_VFX_DISTORTION) != 0u)
    {
        uint distortion_width, distortion_height;
        VfxDistortionVectors.GetDimensions(distortion_width, distortion_height);
        const float4 vectors = VfxDistortionVectors.SampleLevel(LinearClamp,
            HsActiveRenderTextureUv(input.Uv, uint2(distortion_width, distortion_height)), 0);
        float2 offset = clamp(vectors.xy/max(vectors.w,1.0),-0.04,0.04);
        const float2 border = min(input.Uv,1.0-input.Uv);
        offset *= smoothstep(0.0,0.04,min(border.x,border.y));
        warped_uv = saturate(input.Uv + offset);
        float visibility = 1.0;
        [branch] if (vectors.w > 0.0)
        {
            const HsSurfaceSample warped_surface = HsLoadSurface(warped_uv);
            if (HsSurfaceValid(warped_surface))
            {
                const float3 warped_world = HsSurfaceWorldPosition(warped_surface);
                const float warped_depth = dot(warped_world-CameraTime.xyz,CameraForwardSoftness.xyz);
                const float source_depth = vectors.z/vectors.w;
                visibility = saturate((warped_depth-source_depth)/0.35);
            }
        }
        warped_uv = saturate(input.Uv + offset*visibility);
    }
    const float2 scene_uv = HsActiveRenderTextureUv(warped_uv, uint2(hdr_width, hdr_height));
    const float3 opaque = ((LodClock.w & HS_FRAME_WATER_BACKGROUND) != 0u)
        ? LayeredTranslucencyBackground.SampleLevel(LinearClamp, scene_uv, 0).rgb
        : HdrColor.SampleLevel(LinearClamp, scene_uv, 0).rgb;
    float4 accumulation = OitAccumulation.SampleLevel(LinearClamp,
        HsActiveRenderTextureUv(input.Uv, uint2(accumulation_width, accumulation_height)), 0);
    float revealage = OitRevealage.SampleLevel(LinearClamp,
        HsActiveRenderTextureUv(input.Uv, uint2(revealage_width, revealage_height)), 0).r;
    float3 transparent = accumulation.rgb / max(accumulation.a, 0.0001);
    return float4(lerp(opaque, transparent, saturate(1.0 - revealage)), 1.0);
}

float3 BloomBrightPass(float3 color)
{
    const float brightness = max(max(color.r, color.g), color.b);
    const float knee = smoothstep(0.8, 1.2, brightness);
    return color * knee * saturate((brightness - 0.6) / max(brightness, 0.0001));
}



float4 TemporalPS(FullScreenOutput input) : SV_Target0
{
    // Output/history coordinates are unjittered. Current color and guides live
    // in the jittered active render rectangle inside the capacity allocation.
    const float2 current_uv = input.Uv + SurfaceJitterUv.xy;
    const HsSurfaceSample surface = HsLoadSurface(current_uv);
    int2 nearest_pixel = surface.pixel;
    float nearest_depth = surface.depth;
    const int2 last_pixel = int2(ScreenSize.xy) - 1;
    [unroll] for (int corner = 0; corner < 4; ++corner)
    {
        const int2 pixel = clamp(surface.pixel + int2((corner & 1) * 2 - 1, (corner & 2) - 1),
            int2(0, 0), last_pixel);
        const float depth = SurfaceDepth.Load(int3(pixel, 0));
        if (depth > nearest_depth)
        {
            nearest_depth = depth;
            nearest_pixel = pixel;
        }
    }
    const float2 surface_history = SurfaceHistory.Load(int3(nearest_pixel, 0));
    const float current_exposure = CurrentExposure[0];
    const float3 composite = CompositeHdr.Load(int3(surface.pixel, 0)).rgb * current_exposure;
    const float3 opaque = HdrColor.Load(int3(surface.pixel, 0)).rgb * current_exposure;
    const float3 difference = abs(composite - opaque);

    HsTemporalInput resolve = (HsTemporalInput)0;
    resolve.uv = input.Uv;
    resolve.render_extent = uint2(ScreenSize.xy);
    resolve.output_extent = uint2(OutputSize.xy);
    resolve.current_jitter_uv = SurfaceJitterUv.xy;
    resolve.current_depth = nearest_depth;
    resolve.expected_previous_depth = surface_history.x;
    resolve.motion_uv = GBufferMotion.Load(int3(nearest_pixel, 0));
    resolve.history_confidence = surface_history.y;
    const float2 revealage = OitRevealage.Load(int3(surface.pixel, 0));
    const float color_change = max(difference.r, max(difference.g, difference.b)) /
        max(1.0, max(composite.r, max(composite.g, composite.b)));
    resolve.reactive = saturate(max(1.0 - revealage.r, color_change));
    bool actor = HsSurfaceModel(HsUnpackSurfaceMetadata(GBufferMetadata.Load(int3(nearest_pixel, 0)))) != HsSurfaceModelEnvironment;
    if ((LodClock.w & HS_FRAME_VFX_REACTIVE) != 0u)
        resolve.reactive = max(resolve.reactive, VfxScreenReactive.Load(int3(surface.pixel, 0)));
    if ((LodClock.w & HS_FRAME_TRANSLUCENCY_GUIDES) != 0u)
    {
        const int3 guide_pixel=int3(surface.pixel,0);
        const float hero_depth=TranslucencyGuideDepth.Load(guide_pixel);
        if(hero_depth>resolve.current_depth)
        {
            const float4 hero_class=TranslucencyGuideClassification.Load(guide_pixel);
            if(hero_class.z>0.0)
            {
                const float2 hero_history=TranslucencyGuideHistory.Load(guide_pixel);
                resolve.current_depth=hero_depth;
                resolve.expected_previous_depth=hero_history.x;
                resolve.history_confidence=hero_history.y;
                resolve.motion_uv=TranslucencyGuideMotion.Load(guide_pixel);
                actor=true;
                resolve.reactive=max(resolve.reactive,hero_class.z*(1.0-saturate(hero_history.y)));
            }
        }
        if (revealage.g > 0.0) resolve.reactive = 1.0;
    }
    if (actor && resolve.current_depth > 0.0)
    {
        const float4 world = mul(float4(input.Uv * float2(2.0, -2.0) + float2(-1.0, 1.0), resolve.current_depth, 1.0),
            InverseUnjitteredViewProjection);
        const float2 ground_motion = HsSurfaceClipUv(mul(world / world.w, PreviousUnjitteredViewProjection)) - input.Uv;
        resolve.moving_actor = length((resolve.motion_uv - ground_motion) * OutputSize.xy) > 0.5;
    }
    resolve.current_pre_exposure = current_exposure;
    resolve.previous_pre_exposure = CurrentExposure[1];
    resolve.history_valid = TemporalOptions.x > 0.5 && TemporalOptions.y > 0.5;
    resolve.current_camera_origin = CameraTime.xyz;
    resolve.current_inverse_unjittered_view_projection = InverseUnjitteredViewProjection;
    resolve.previous_unjittered_view_projection = PreviousUnjitteredViewProjection;

    return HsResolveTemporal(resolve, CompositeHdr, TemporalInput, LinearClamp);
}

float3 BloomSource(float2 uv)
{
    return PostOptions.w > 0.0
        ? HsSharpenTemporal(TemporalOutput, LinearClamp, uv, uint2(OutputSize.xy), PostOptions.w)
        : TemporalOutput.SampleLevel(LinearClamp, uv, 0).rgb;
}

float3 BloomTemporalTexel(int2 pixel, int2 last)
{
    return TemporalOutput.Load(int3(clamp(pixel, int2(0, 0), last), 0)).rgb;
}

float4 BloomExtractPS(FullScreenOutput input) : SV_Target0
{
    const float2 texel = OutputSize.zw * 0.5;
    const uint2 output_extent = uint2(OutputSize.xy);
    [branch] if (PostOptions.w > 0.0 && all((output_extent & 1u) == 0u))
    {
        const int2 base = int2(input.Position.xy) * 2;
        const int2 last = int2(output_extent) - 1;
        const float3 c00 = BloomTemporalTexel(base, last);
        const float3 c10 = BloomTemporalTexel(base + int2(1, 0), last);
        const float3 c01 = BloomTemporalTexel(base + int2(0, 1), last);
        const float3 c11 = BloomTemporalTexel(base + int2(1, 1), last);
        const float3 n0 = BloomTemporalTexel(base + int2(0, -1), last);
        const float3 n1 = BloomTemporalTexel(base + int2(1, -1), last);
        const float3 s0 = BloomTemporalTexel(base + int2(0, 2), last);
        const float3 s1 = BloomTemporalTexel(base + int2(1, 2), last);
        const float3 w0 = BloomTemporalTexel(base + int2(-1, 0), last);
        const float3 w1 = BloomTemporalTexel(base + int2(-1, 1), last);
        const float3 e0 = BloomTemporalTexel(base + int2(2, 0), last);
        const float3 e1 = BloomTemporalTexel(base + int2(2, 1), last);
        float3 sharp_bright = 0.0;
        sharp_bright += BloomBrightPass(HsSharpenTemporalTaps(c00, n0, c01, c10, w0, PostOptions.w));
        sharp_bright += BloomBrightPass(HsSharpenTemporalTaps(c10, n1, c11, e0, c00, PostOptions.w));
        sharp_bright += BloomBrightPass(HsSharpenTemporalTaps(c01, c00, s0, c11, w1, PostOptions.w));
        sharp_bright += BloomBrightPass(HsSharpenTemporalTaps(c11, c10, s1, e1, c01, PostOptions.w));
        return float4(sharp_bright * 0.25, 1.0);
    }
    float3 bright = 0.0;
    bright += BloomBrightPass(BloomSource(input.Uv + float2(-texel.x, -texel.y)));
    bright += BloomBrightPass(BloomSource(input.Uv + float2(texel.x, -texel.y)));
    bright += BloomBrightPass(BloomSource(input.Uv + float2(-texel.x, texel.y)));
    bright += BloomBrightPass(BloomSource(input.Uv + float2(texel.x, texel.y)));
    return float4(bright * 0.25, 1.0);
}

float4 BloomDownsamplePS(FullScreenOutput input) : SV_Target0
{
    uint width, height;
    BloomHalf.GetDimensions(width, height);
    const float2 texel = 0.5 / float2(width, height);
    float3 color = 0.0;
    color += BloomHalf.SampleLevel(LinearClamp, input.Uv + float2(-texel.x, -texel.y), 0).rgb;
    color += BloomHalf.SampleLevel(LinearClamp, input.Uv + float2(texel.x, -texel.y), 0).rgb;
    color += BloomHalf.SampleLevel(LinearClamp, input.Uv + float2(-texel.x, texel.y), 0).rgb;
    color += BloomHalf.SampleLevel(LinearClamp, input.Uv + float2(texel.x, texel.y), 0).rgb;
    return float4(color * 0.25, 1.0);
}

float4 BloomUpsamplePS(FullScreenOutput input) : SV_Target0
{
    uint width, height;
    BloomQuarter.GetDimensions(width, height);
    const float2 texel = 1.0 / float2(width, height);
    float3 wide = BloomQuarter.SampleLevel(LinearClamp, input.Uv, 0).rgb * 4.0;
    wide += BloomQuarter.SampleLevel(LinearClamp, input.Uv + float2(texel.x, 0), 0).rgb * 2.0;
    wide += BloomQuarter.SampleLevel(LinearClamp, input.Uv - float2(texel.x, 0), 0).rgb * 2.0;
    wide += BloomQuarter.SampleLevel(LinearClamp, input.Uv + float2(0, texel.y), 0).rgb * 2.0;
    wide += BloomQuarter.SampleLevel(LinearClamp, input.Uv - float2(0, texel.y), 0).rgb * 2.0;
    wide += BloomQuarter.SampleLevel(LinearClamp, input.Uv + texel, 0).rgb;
    wide += BloomQuarter.SampleLevel(LinearClamp, input.Uv - texel, 0).rgb;
    wide += BloomQuarter.SampleLevel(LinearClamp, input.Uv + float2(texel.x, -texel.y), 0).rgb;
    wide += BloomQuarter.SampleLevel(LinearClamp, input.Uv + float2(-texel.x, texel.y), 0).rgb;
    const float3 near = BloomHalf.SampleLevel(LinearClamp, input.Uv, 0).rgb;
    return float4(near * 0.65 + wide * (0.35 / 16.0), 1.0);
}

float4 BloomPS(FullScreenOutput input) : SV_Target0
{
    const float3 center = BloomSource(input.Uv);
    const float3 wide = BloomHalfCombined.SampleLevel(LinearClamp, input.Uv, 0).rgb;
    // Keep the diffuse halo below the exact additive ground silhouette.
    const float3 halo = min(max(wide, 0.0) * 0.35, max(center, 0.0) * 0.18 + 0.08);
    return float4(center + (RenderOptions.y > 0.5 ? halo * max(PostOptions.x, 0.0) : 0.0), 1.0);
}

float4 ToneMapPS(FullScreenOutput input) : SV_Target0
{
    // Apply sharpening (and bloom composition when grading is off) directly here.
    float3 scene;
    if (PostOptions.z > 0.5)
        scene = PostB.SampleLevel(LinearClamp, input.Uv, 0).rgb;
    else
    {
        scene = BloomSource(input.Uv);
        if (RenderOptions.y > 0.5)
        {
            const float3 wide = BloomHalfCombined.SampleLevel(LinearClamp, input.Uv, 0).rgb;
            // Keep the diffuse halo below the exact additive ground silhouette.
            const float3 halo = min(max(wide, 0.0) * 0.35, max(scene, 0.0) * 0.18 + 0.08);
            scene += halo * max(PostOptions.x, 0.0);
        }
    }
    // No artistic grading transform exists in the current shader. The grading
    // toggle never bypasses the required scene-to-display tone map.
    const float3 display_linear = DisplayOptions.x > 0.5
        ? HsDisplayToneMapHdr(scene, DisplayOptions.y, DisplayOptions.z)
        : HsDisplayToneMapSdr(scene);
    return float4(display_linear, 1.0);
}


float4 FxaaPS(FullScreenOutput input) : SV_Target0
{
    float2 texel = OutputSize.zw;
    float3 center = PostB.SampleLevel(LinearClamp, input.Uv, 0).rgb;
    if (TemporalOptions.x > 0.5 || (LodClock.w & HS_FRAME_GRID_AA_DISABLED) != 0) return float4(center, 1.0);
    float3 north = PostB.SampleLevel(LinearClamp, input.Uv + float2(0, texel.y), 0).rgb;
    float3 south = PostB.SampleLevel(LinearClamp, input.Uv - float2(0, texel.y), 0).rgb;
    float3 east = PostB.SampleLevel(LinearClamp, input.Uv + float2(texel.x, 0), 0).rgb;
    float3 west = PostB.SampleLevel(LinearClamp, input.Uv - float2(texel.x, 0), 0).rgb;
    float luma_center = dot(center, float3(0.299, 0.587, 0.114));
    float luma_max = max(max(dot(north, float3(0.299, 0.587, 0.114)),
                               dot(south, float3(0.299, 0.587, 0.114))),
                           max(dot(east, float3(0.299, 0.587, 0.114)),
                               dot(west, float3(0.299, 0.587, 0.114))));
    float luma_min = min(min(dot(north, float3(0.299, 0.587, 0.114)),
                               dot(south, float3(0.299, 0.587, 0.114))),
                           min(dot(east, float3(0.299, 0.587, 0.114)),
                               dot(west, float3(0.299, 0.587, 0.114))));
    float luma_range = max(luma_center, luma_max) - min(luma_center, luma_min);
    float3 filtered = (north + south + east + west + center * 2.0) / 6.0;
    return float4(lerp(center, filtered, saturate((luma_range - 0.08) * 4.0)), 1.0);
}

float4 UiPS(FullScreenOutput input) : SV_Target0
{
    // CPU rasterization already maps the authored logical canvas into an
    // output-sized bitmap, including its transparent letterbox margins.
    float4 ui = HsDisplayDecodePremultipliedUi(UiTexture.SampleLevel(LinearClamp, input.Uv, 0));
    if (DisplayOptions.w > 0.5)
    {
        const float4 devtools = HsDisplayDecodePremultipliedUi(PostA.SampleLevel(LinearClamp, input.Uv, 0));
        ui = ui * (1.0 - devtools.a) + devtools;
    }
    const float3 scene = DisplayLinear.SampleLevel(LinearClamp, input.Uv, 0).rgb;
    const float3 display_linear = scene * (1.0 - ui.a) + ui.rgb;
    const float3 encoded = DisplayOptions.x > 0.5
        ? HsDisplayEncodeHdr10(display_linear, DisplayOptions.y, DisplayOptions.z)
        : HsDisplayEncodeSdr(display_linear);
    return float4(encoded, 1.0);
}

#endif // HS_PROJECT_POST_PROCESS_HLSLI
