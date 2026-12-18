#ifndef HS_PROJECT_VFX_EFFECTS_HLSLI
#define HS_PROJECT_VFX_EFFECTS_HLSLI

Texture2D<float4> VfxDistortionVectors : register(t15, space3);
Texture2D<float2> VfxFlowCurl : register(t16, space3);
struct DistortionGpu
{
    float4 PositionRadius;
    float4 DirectionStrength;
    float4 PhaseAlphaShapeSeed;
    float4 Geometry;
    uint4 GapRange;
};
StructuredBuffer<DistortionGpu> VfxDistortions : register(t18, space3);

Texture2D<float4> VfxNoiseBasis : register(t8, space3);
Texture2D<float> VfxCurveLut : register(t9, space3);
Texture2DArray<float4> VfxSmokePositive : register(t12, space3);
Texture2DArray<float4> VfxSmokeNegative : register(t13, space3);
Texture2DArray<float2> VfxSmokeMotion : register(t14, space3);

struct FresnelShellOutput
{
    float4 Position : SV_Position;
    float3 WorldNormal : NORMAL;
    float3 WorldPosition : TEXCOORD0;
    nointerpolation float3 Center : TEXCOORD1;
};

OitOutput FresnelShellPS(FresnelShellOutput input)
{
    const FresnelShellGpu shell = FresnelShellCommands[0];
    const float3 offset = input.WorldPosition - input.Center;
    const float radial = length(offset.xz) / shell.Geometry.x;
    const float3 normal = normalize(input.WorldNormal);
    const float3 view = normalize(CameraTime.xyz - input.WorldPosition);
    const bool crown = shell.Metadata.x == 0;
    const bool player = shell.Metadata.x == 2;
    const float power = crown ? 1.6 : shell.Signature.x;
    const float rim = pow(1.0 - saturate(abs(dot(normal, view))), power);
    const float progress = saturate(shell.Geometry.y);
    // These two cooked motions carry their kind but no numeric motion parameters.
    const float pulse_rate = shell.Motion.x > 0.0 ? shell.Motion.x : 0.8;
    const float pulse = 0.5 + 0.5 * sin(shell.Geometry.z * pulse_rate * 6.2831853);
    float coverage = 1.0;
    if (crown)
    {
        const float angle = atan2(offset.z, offset.x) / 6.2831853;
        const float sector = frac((angle - shell.Geometry.z * shell.Motion.w) * shell.Metadata.y);
        const float sector_aa = max(fwidth(sector), 0.003);
        // Six separate shell sectors, with inward teeth at their rotating edges.
        const float gap = 0.065 + 0.035 * (1.0 - saturate(radial)) + 0.025 * pulse;
        const float edge = min(sector, 1.0 - sector);
        coverage *= smoothstep(gap - sector_aa, gap + sector_aa, edge);
    }
    else if (shell.Metadata.z != 0)
    {
        // The invulnerability shell remains closed until cracks open near its exact end.
        const float opening = smoothstep(0.78, 1.0, progress);
        const float2 noise_uv = input.WorldPosition.xz * 1.7 + float2(offset.y * 0.31, -offset.y * 0.27);
        const float fissure = VfxNoiseBasis.Sample(MaterialSampler, noise_uv).r;
        coverage *= 1.0 - opening * smoothstep(0.70, 0.82, fissure);
    }
    if (player)
    {
        const float noise = VfxNoiseBasis.Sample(MaterialSampler,
            input.WorldPosition.xz * 3.0 + shell.Geometry.z * 0.11).r;
        coverage *= (0.82 + 0.18 * pulse) *
            lerp(1.0, 0.75 + 0.5 * noise, shell.Signature.y);
    }
    const float4 gradient = SampleVfxGradient(shell.Metadata.w, progress);
    const float alpha = saturate(shell.Color.a * gradient.a * coverage * rim);
    clip(alpha - 0.001);
    const float3 color = shell.Color.rgb * gradient.rgb * shell.Geometry.w;
    const float z = saturate(length(input.WorldPosition - CameraTime.xyz) / 180.0);
    const float weight = HsOitWeight(alpha, z);
    OitOutput output;
    output.Accumulation = float4(HsFogSurface(color, input.WorldPosition, input.Position.xy) * alpha * weight,
        alpha * weight);
    output.Revealage = alpha.xxxx;
    return output;
}

float ImpactCurve(uint row, float age)
{
    if (row == 0xffffffff) return 1.0;
    float coordinate = saturate(age) * 255.0;
    uint left = (uint)coordinate;
    return lerp(VfxCurveLut.Load(int3(left, row, 0)),
                VfxCurveLut.Load(int3(min(left + 1, 255), row, 0)), frac(coordinate));
}

float ImpactSegmentDistance(float2 p, float2 a, float2 b)
{
    float2 ab = b - a;
    return length(p - (a + ab * saturate(dot(p - a, ab) / max(dot(ab, ab), 0.00000001))));
}

struct VfxFlashOutput
{
    float4 Position : SV_Position;
    float2 LocalUv : TEXCOORD0;
    float4 Color : COLOR0;
    float3 WorldPosition : TEXCOORD1;
    nointerpolation float3 Gradient : TEXCOORD2;
    nointerpolation uint2 ShapeMask : TEXCOORD3;
    nointerpolation float2 Detail : TEXCOORD4;
    nointerpolation float2 Extent : TEXCOORD5;
    nointerpolation float4 SurfaceData : TEXCOORD6;
    nointerpolation uint4 SurfaceMetadata : TEXCOORD7;
};

VfxFlashOutput VfxFlashVS(uint vertex_id : SV_VertexID, uint instance_id : SV_InstanceID)
{
    static const float2 corners[6] = {
        float2(-1, -1), float2(-1, 1), float2(1, 1),
        float2(-1, -1), float2(1, 1), float2(1, -1)
    };
    ParticleSpawnCommandGpu flash = ParticleSpawnCommands[instance_id];
    float2 corner = corners[vertex_id];
    float3 axis_x = LodViewRight.xyz;
    float3 axis_y = LodViewUp.xyz;
    uint shape = flash.Metadata.x;
    float age = flash.SizeRange.z;
    float size = flash.SizeRange.x * ImpactCurve(flash.Metadata.z, age);
    float2 aim = float2(dot(flash.DirectionLifetimeMax.xyz, axis_x), dot(flash.DirectionLifetimeMax.xyz, axis_y));
    aim = dot(aim, aim) > 0.000001 ? normalize(aim) : float2(1, 0);
    float3 along = axis_x * aim.x + axis_y * aim.y;
    float3 across = axis_x * -aim.y + axis_y * aim.x;
    float3 center = flash.PositionLifetimeMin.xyz;
    // Motion is independent of coverage shape; stationary flashes have zero initial motion.
    {
        float seconds = age * flash.DirectionLifetimeMax.w;
        float drag = flash.EndColor.w;
        float travel_time = drag > 0.00001 ? (1.0 - exp(-drag * seconds)) / drag : seconds;
        float phase = flash.RotationRange.x;
        float angle = phase + flash.RotationRange.y * seconds;
        center += flash.EndColor.xyz + flash.SpeedConeGravityStretch.xyz * travel_time;
        center.xz += flash.SpeedConeGravityStretch.w *
            (float2(cos(angle), sin(angle)) - float2(cos(phase), sin(phase)));
    }
    if (shape == 1)
    {
        // Two simulation frames to snap out perpendicular to incoming aim.
        size *= lerp(0.2, 1.0, saturate(age * flash.DirectionLifetimeMax.w * 30.0));
        axis_x = across;
        axis_y = along;
    }
    else if (shape == 4)
    {
        axis_x = along;
        axis_y = across;
        center += along * flash.SizeRange.x * 0.3 * age;
    }
    else if (shape == 6)
    {
        size *= lerp(1.0, 0.3, age);
        center.y += flash.SizeRange.x * 0.65 * age;
    }
    else if (shape >= 13 && shape <= 15)
    {
        axis_x = along;
        axis_y = across;
        float seconds = age * flash.DirectionLifetimeMax.w;
        if (shape == 13)
            size *= lerp(0.35, 1.0, saturate(seconds * 30.0));
        else if (shape == 14)
            size *= lerp(1.0, 0.25, saturate((seconds - 1.0 / 60.0) /
                max(flash.DirectionLifetimeMax.w - 1.0 / 60.0, 0.0001)));
    }
    else if (shape == 16)
    {
        axis_x = along;
        axis_y = across;
    }
    const float projected_aim = length(float2(dot(flash.DirectionLifetimeMax.xyz, axis_x),
                                               dot(flash.DirectionLifetimeMax.xyz, axis_y)));
    float2 extent = shape == 16
        ? size * float2(2.5 * max(saturate(projected_aim), 0.25), 0.20)
        : size * float2(flash.ShapeExtentSpeedMin.x, 1.0);
    float2 padded_extent = extent + ((shape == 1 || shape == 3 || shape == 4 ||
                                      (shape >= 13 && shape <= 15)) ? 0.02 : 0.0);
    // Ground bursts are bottom-anchored after their authored size curve.  Centered
    // billboards otherwise put half their geometry below terrain, creating a straight
    // depth-cut edge through the explosion.  Keep ordinary contact flashes centered.
    if (flash.PositionLifetimeMin.w > 0.5)
        center.y += abs(axis_x.y) * padded_extent.x + abs(axis_y.y) * padded_extent.y;
    float3 world = center + axis_x * corner.x * padded_extent.x + axis_y * corner.y * padded_extent.y;
    VfxFlashOutput output;
    output.Position = mul(float4(world, 1.0), ViewProjection);
    output.LocalUv = corner * padded_extent / max(extent, 0.000001);
    output.Color = flash.StartColor;
    output.WorldPosition = world;
    output.Gradient = float3(flash.Metadata.y, flash.SizeRange.yz);
    output.ShapeMask = uint2(shape, flash.Metadata.w);
    output.Detail = flash.ShapeExtentSpeedMin.yz;
    output.Extent = extent;
    output.SurfaceData = float4(flash.RotationRange.z, flash.ShapeExtentSpeedMin.w, flash.RotationRange.w, age * flash.DirectionLifetimeMax.w);
    output.SurfaceMetadata = flash.Modes;
    return output;
}

float4 VfxFlashPS(VfxFlashOutput input) : SV_Target0
{
    const float4 gradient = SampleVfxGradient(input.Gradient.x, input.Gradient.z);
    const uint shape = input.ShapeMask.x;
    input.Color = float4((shape == 16 ? input.Color.rgb : input.Gradient.y) * gradient.rgb,
                         gradient.a * input.Color.a);
    float radius = length(input.LocalUv);
    float coverage = saturate((1.0 - radius) / max(fwidth(radius), 0.025));
    coverage *= saturate(1.0 - radius * radius);
    float2 p = input.LocalUv;
    float age = input.Gradient.z;
    float2 world_local = p * input.Extent;
    if (shape == 1 || shape == 3 || shape == 4 || shape == 6 || (shape >= 13 && shape <= 16))
    {
        float distance;
        if (shape == 1)
        {
            float2 arm = input.Extent * 0.70;
            float2 secondary = input.Extent * float2(0.55, -0.55);
            distance = min(ImpactSegmentDistance(world_local, -arm, arm) - 0.012,
                           ImpactSegmentDistance(world_local, -secondary, secondary) - 0.009);
        }
        else if (shape == 3)
        {
            float frame = ImpactSegmentDistance(abs(world_local), float2(input.Extent.x * 0.7, 0),
                float2(0, input.Extent.y * 0.7)) - 0.014;
            float stem = ImpactSegmentDistance(world_local, float2(0, -0.32 * input.Extent.y),
                float2(0, 0.26 * input.Extent.y)) - 0.012;
            distance = min(frame, stem);
        }
        else if (shape == 4)
        {
            float horizontal = ImpactSegmentDistance(world_local, float2(-0.85 * input.Extent.x, 0),
                float2(0.8 * input.Extent.x, 0)) - 0.018 * (1.0 - saturate(p.x));
            float2 arm = input.Extent * 0.45;
            float2 secondary = arm * float2(1, -1);
            float spikes = min(ImpactSegmentDistance(world_local, -arm, arm),
                ImpactSegmentDistance(world_local, -secondary, secondary)) - 0.009;
            distance = min(horizontal, spikes);
        }
        else if (shape == 13)
        {
            // Three inward teeth retain metre-wide strokes at any camera distance.
            distance = 100.0;
            [unroll] for (uint tooth = 0; tooth < 3; ++tooth)
            {
                float angle = tooth * 2.09439510239;
                float2 radial = float2(cos(angle), sin(angle));
                float2 side = float2(-radial.y, radial.x);
                float2 tip = radial * input.Extent * 0.15;
                float2 heel = radial * input.Extent * 0.72;
                distance = min(distance, min(
                    ImpactSegmentDistance(world_local, heel + side * input.Extent * 0.22, tip),
                    ImpactSegmentDistance(world_local, heel - side * input.Extent * 0.22, tip)) - 0.009);
            }
        }
        else if (shape == 14)
        {
            float2 crest = abs(world_local);
            float frame = ImpactSegmentDistance(crest, float2(input.Extent.x * 0.86, 0),
                float2(input.Extent.x * 0.05, input.Extent.y * 0.60)) - 0.012;
            float shaft = ImpactSegmentDistance(world_local, float2(-0.9 * input.Extent.x, 0),
                float2(0.92 * input.Extent.x, 0)) - 0.008;
            distance = min(frame, shaft);
        }
        else if (shape == 15)
        {
            float split = smoothstep(0.0, 0.35, age);
            float2 q = float2(abs(world_local.x), world_local.y);
            float axial = ImpactSegmentDistance(q, float2(split * input.Extent.x * 0.2, 0),
                float2(input.Extent.x * 0.92, 0)) - 0.006;
            float arms = ImpactSegmentDistance(abs(world_local), input.Extent * float2(0.04, 0.62),
                input.Extent * float2(0.38, 0.04)) - 0.007;
            distance = min(axial, arms);
        }
        else if (shape == 16)
        {
            const float taper = smoothstep(-0.9, 0.7, p.x);
            const float half_width = input.Extent.y * lerp(0.25, 0.9, taper);
            distance = ImpactSegmentDistance(world_local,
                float2(-input.Extent.x * 0.9, 0),
                float2(input.Extent.x * 0.75, 0)) - half_width;
        }
        else
        {
            float angle = atan2(p.y, p.x);
            float star_radius = 0.56 + 0.2 * cos(angle * 5.0);
            distance = min(radius - star_radius * 0.68, abs(radius - 0.85) - 0.035);
        }
        coverage = saturate(0.5 - distance / max(fwidth(distance), 0.0001));
    }
    if (shape == 2)
    {
        float2 seed_uv = frac(input.Detail.y * float2(0.0137, 0.0293));
        float noise = VfxNoiseBasis.Sample(MaterialSampler, p * 0.7 + seed_uv + age * 0.08).r * 0.57;
        noise += VfxNoiseBasis.Sample(MaterialSampler, p * 1.4 + seed_uv - age * 0.1).g * 0.29;
        noise += VfxNoiseBasis.Sample(MaterialSampler, p * 2.8 + seed_uv).b * 0.14;
        float edge = radius + (noise - 0.5) * 0.32;
        coverage = saturate((0.95 - edge) / max(fwidth(edge), 0.025)) * saturate(1.0 - radius * radius);
    }
    if (shape == 7)
    {
        // Two offset discs intersect to form a soft leaf with pointed ends.
        float leaf = max(length(float2(p.x * 0.7, p.y) - float2(0.38, 0)),
                         length(float2(p.x * 0.7, p.y) + float2(0.38, 0))) - 0.85;
        coverage = saturate(0.5 - leaf / max(fwidth(leaf), 0.05));
        coverage *= saturate(1.0 - abs(p.y) * 0.5);
    }
    else if (shape == 8 || shape == 9)
    {
        float diamond = (abs(p.x) + abs(p.y) - 0.9) * 0.70710678;
        coverage = saturate(0.5 - diamond / max(fwidth(diamond), 0.035));
    }
    if (shape != 0) coverage *= 1.0 - smoothstep(0.72, 1.0, age);
    if (input.ShapeMask.y != 0xffffffff)
    {
        float mask = VfxAuthoredMask.Sample(LinearClamp, float3(p * 0.5 + 0.5, input.ShapeMask.y));
        coverage *= lerp(1.0, mask, input.Detail.x);
    }
    // Zero coverage stays zero under the soft-depth factor; skip its surface loads.
    [branch] if (coverage != 0.0)
    {
        float2 screen_uv = input.Position.xy * ScreenSize.zw;
        const HsSurfaceSample surface = HsLoadSurface(screen_uv);
        if (HsSurfaceValid(surface))
        {
            float3 scene_world = HsSurfaceWorldPosition(surface);
            float scene_depth = dot(scene_world - CameraTime.xyz, CameraForwardSoftness.xyz);
            float flash_depth = dot(input.WorldPosition - CameraTime.xyz, CameraForwardSoftness.xyz);
            coverage *= saturate((scene_depth - flash_depth) / CameraForwardSoftness.w);
        }
    }
    float3 emission = 0.0;
    [branch] if (coverage != 0.0)
        emission = HsFogEmission(input.Color.rgb, input.WorldPosition, input.Position.xy) * input.Color.a * coverage;
    return float4(emission, 0.0);
}

float AuthoredSpriteFbm(float2 uv, uint octaves)
{
    float value = 0.0;
    float amplitude = 0.5333333;
    float normalization = 0.0;
    for (uint octave = 0; octave < octaves; ++octave)
    {
        float4 basis = VfxNoiseBasis.Sample(MaterialSampler, uv);
        value += basis[octave % 4] * amplitude;
        normalization += amplitude;
        uv = uv * 2.03 + float2(0.17, 0.31);
        amplitude *= 0.5;
    }
    return value / max(normalization, 0.0001);
}

OitOutput VfxSpriteOitPS(VfxFlashOutput input)
{
    const float age = input.Gradient.z;
    const float seconds = input.SurfaceData.w;
    const float2 p = input.LocalUv;
    const float4 gradient = SampleVfxGradient(input.Gradient.x, age);
    float3 color = gradient.rgb * input.Gradient.y;
    float alpha = gradient.a * input.Color.a;
    const uint shape = input.ShapeMask.x;
    const float2 seed_uv = frac(input.Detail.y * float2(0.0137, 0.0293));
    float detail = 1.0;
    if (input.ShapeMask.y != 0xffffffff)
        detail = lerp(1.0, VfxAuthoredMask.Sample(LinearClamp, float3(p * 0.5 + 0.5, input.ShapeMask.y)), input.Detail.x);
    if (shape == 11)
    {
        const uint first_frame = input.SurfaceMetadata.y;
        const uint frame_count = input.SurfaceMetadata.z;
        const float clip_time = min(seconds * asfloat(input.SurfaceMetadata.w), float(frame_count - 1));
        const uint frame0 = first_frame + (uint)clip_time;
        const uint frame1 = min(frame0 + 1, first_frame + frame_count - 1);
        const float blend = frac(clip_time);
        const float2 uv = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
        // Motion vectors encode this frame's displacement to the next, in units of 8 pixels.
        const float2 displacement = VfxSmokeMotion.Sample(LinearClamp, float3(uv, frame0)) * (8.0 / 128.0) * input.SurfaceData.z;
        const float2 uv0 = uv - displacement * blend;
        const float2 uv1 = uv + displacement * (1.0 - blend);
        const float4 positive = lerp(VfxSmokePositive.Sample(LinearClamp, float3(uv0, frame0)),
                                     VfxSmokePositive.Sample(LinearClamp, float3(uv1, frame1)), blend);
        const float4 negative = lerp(VfxSmokeNegative.Sample(LinearClamp, float3(uv0, frame0)),
                                     VfxSmokeNegative.Sample(LinearClamp, float3(uv1, frame1)), blend);
        const float3 forward = LodViewForward.xyz;
        const float3 right = LodViewRight.xyz;
        const float3 up = LodViewUp.xyz;
        // Artistic mask modulates RGB only; baked positive alpha is the smoke silhouette.
        alpha *= positive.a * input.SurfaceData.y;
        // Final alpha is saturated after non-negative fades, so a non-positive
        // value here writes zero whatever the color: skip the six-way light walk.
        // Shadow palette colors the scattering; only baked emissive follows the hot gradient.
        float3 scattering = 0.0;
        [branch] if (alpha * (1.0 - smoothstep(0.72, 1.0, age)) > 0.0)
            scattering=HsLightListSixWay(input.WorldPosition,right,up,forward,
                positive.rgb,negative.rgb,HsLightAllMask,false);
        color = ((input.Color.rgb * 0.18) + input.Color.rgb * scattering +
                 gradient.rgb * input.Gradient.y * negative.a) * detail;
    }
    else
    {
        const uint octaves = input.SurfaceMetadata.x;
        const float2 flow = float2(0.0, -seconds * input.SurfaceData.z);
        const float2 uv = p * 0.65 + seed_uv + flow;
        const float2 warp = float2(AuthoredSpriteFbm(uv, octaves), AuthoredSpriteFbm(uv + float2(.37,.61), octaves)) - 0.5;
        const float noise = AuthoredSpriteFbm(uv + warp * input.SurfaceData.x, octaves);
        float coverage;
        if (shape == 10)
        {
            const float height = p.y * 0.5 + 0.5;
            const float width = lerp(0.78, 0.10, saturate(height));
            const float lobe = abs(p.x + warp.x * input.SurfaceData.x) / width;
            const float vertical = abs(p.y + 0.08) / 0.95;
            const float edge = max(lobe, vertical) + (noise - 0.5) * 0.7;
            coverage = (1.0 - smoothstep(0.72, 1.0, edge)) *
                smoothstep(-1.0, -0.88, p.y);
            color *= 0.65 + 0.8 * noise;
        }
        else
        {
            const float radius = length(p);
            const float angle = atan2(p.y, p.x);
            const float turbulence = AuthoredSpriteFbm(float2(angle * 0.7, radius * 2.5 - seconds) + seed_uv, octaves);
            const float edge = radius + (turbulence - 0.5) * 0.26;
            coverage = (1.0 - smoothstep(0.65, 1.0, edge)) * (0.35 + 0.65 * noise);
        }
        alpha *= coverage * input.SurfaceData.y * detail;
    }
    alpha *= 1.0 - smoothstep(0.72, 1.0, age);
    // The soft-depth factor is in [0, 1] and alpha is saturated below.
    [branch] if (alpha > 0.0)
    {
        const float2 screen_uv = input.Position.xy * ScreenSize.zw;
        const HsSurfaceSample surface = HsLoadSurface(screen_uv);
        if (HsSurfaceValid(surface))
        {
            const float3 scene = HsSurfaceWorldPosition(surface);
            const float scene_depth = dot(scene - CameraTime.xyz, CameraForwardSoftness.xyz);
            const float sprite_depth = dot(input.WorldPosition - CameraTime.xyz, CameraForwardSoftness.xyz);
            alpha *= saturate((scene_depth - sprite_depth) / CameraForwardSoftness.w);
        }
    }
    alpha = saturate(alpha);
    const float z = saturate(length(input.WorldPosition - CameraTime.xyz) / 180.0);
    const float weight = HsOitWeight(alpha, z);
    OitOutput output;
    output.Accumulation = float4(HsFogSurface(color, input.WorldPosition, input.Position.xy) * alpha * weight,
        alpha * weight);
    output.Revealage = alpha.xxxx;
    return output;
}

// Analytic silhouette with authored vector/noise detail; no temporal-history reconstruction.
struct VfxDistortionOutput
{
    float4 Position : SV_Position;
    float2 Local : TEXCOORD0;
    float3 World : TEXCOORD1;
    nointerpolation float4 Params : TEXCOORD2;
    nointerpolation float3 AimStrength : TEXCOORD3;
    nointerpolation float4 CenterRadius : TEXCOORD4;
    nointerpolation float4 Geometry : TEXCOORD5;
    nointerpolation uint2 GapRange : TEXCOORD6;
    nointerpolation float2 DirectionXZ : TEXCOORD7;
};
VfxDistortionOutput VfxDistortionVS(uint vertex_id : SV_VertexID, uint instance_id : SV_InstanceID)
{
    static const float2 corners[6] = {float2(-1,-1),float2(-1,1),float2(1,1),float2(-1,-1),float2(1,1),float2(1,-1)};
    const DistortionGpu source = VfxDistortions[instance_id];
    const float3 right = LodViewRight.xyz;
    const float3 up = LodViewUp.xyz;
    float2 aim = float2(dot(source.DirectionStrength.xyz,right),dot(source.DirectionStrength.xyz,up));
    aim = dot(aim,aim) > .00001 ? normalize(aim) : float2(1,0);
    const uint shape = (uint)source.PhaseAlphaShapeSeed.z;
    const float2 local = corners[vertex_id];
    const float2 extent = shape == 3 ? float2(1,.35) : float2(1,1);
    const float2 plane = aim*(local.x*extent.x) + float2(-aim.y,aim.x)*(local.y*extent.y);
    VfxDistortionOutput output;
    output.World = shape >= 5
        ? source.PositionRadius.xyz + float3(local.x*source.PositionRadius.w,0,local.y*source.PositionRadius.w)
        : source.PositionRadius.xyz + (right*plane.x+up*plane.y)*source.PositionRadius.w;
    output.Position = mul(float4(output.World,1),ViewProjection);
    output.Local = local;
    output.Params = source.PhaseAlphaShapeSeed;
    output.AimStrength = float3(aim,source.DirectionStrength.w);
    output.CenterRadius = source.PositionRadius;
    output.Geometry = source.Geometry;
    output.GapRange = source.GapRange.xy;
    const float2 horizontal = source.DirectionStrength.xz;
    output.DirectionXZ = dot(horizontal,horizontal) > .000001 ? normalize(horizontal) : float2(0,1);
    return output;
}

FresnelShellOutput FresnelShellVS(SceneInput input, uint vertex_id : SV_VertexID,
                                  uint instance_id : SV_InstanceID)
{
    // Indexed draws name the selected instance in the complete instance/ref
    // buffer, preserving the opaque surface's skin slot and unique vertex ID.
    const SceneOutput scene = SceneVS(input, instance_id, vertex_id);
    const FresnelShellGpu shell = FresnelShellCommands[0];
    const bool crown = shell.Metadata.x == 0;
    const bool player = shell.Metadata.x == 2;
    const float progress = saturate(shell.Geometry.y);
    const float pulse_rate = shell.Motion.x > 0.0 ? shell.Motion.x : 0.8;
    const float pulse = 0.5 + 0.5 * sin(shell.Geometry.z * pulse_rate * 6.2831853);
    // Move the same skinned surface toward its opaque depth as the shell contracts.
    const float extent = min(shell.Geometry.x * (player ? 0.04 : 0.06), player ? 0.04 : 0.08);
    const float displacement = 0.003 + extent *
        (player ? 0.35 + 0.65 * pulse : crown ? 0.25 + 0.75 * pulse : 1.0 - progress);
    const float3 world = scene.WorldPosition + normalize(scene.WorldNormal) * displacement;
    FresnelShellOutput output;
    output.Position = mul(float4(world, 1.0), ViewProjection);
    output.WorldNormal = scene.WorldNormal;
    output.WorldPosition = world;
    const uint visible_instance = GeometryVisibleInstance(instance_id);
    if ((SceneDrawMaterial & 1u) != 0u)
        output.Center = HsLoadGpuSceneInstance(StaticSceneDraws[visible_instance].InstanceIndex).Position.xyz;
    else
        output.Center = Instances[visible_instance].Position.xyz;
    return output;
}
float4 VfxDistortionPS(VfxDistortionOutput input) : SV_Target0
{
    const float r = length(input.Local);
    const float age = saturate(input.Params.x);
    const uint shape = (uint)input.Params.z;
    const uint seed = (uint)input.Params.w;
    float coverage = 1.0-smoothstep(.72,1.0,r);
    float2 flow_vector = input.Local/max(r,.001);
    if(shape == 5 || shape == 6)
    {
        const float2 relative = input.World.xz - input.CenterRadius.xz;
        const float distance_world = length(relative);
        const float aa = max(fwidth(distance_world),.0001);
        if (distance_world > input.CenterRadius.w) discard;
        coverage = saturate((input.CenterRadius.w-distance_world)/aa);
        if (shape == 5)
        {
            const float2 radial = distance_world > .0001 ? relative/distance_world : input.DirectionXZ;
            const float angle = abs(atan2(input.DirectionXZ.x*radial.y-input.DirectionXZ.y*radial.x,
                                           dot(input.DirectionXZ,radial)));
            if (angle > input.Geometry.y) discard;
            coverage *= saturate((input.Geometry.y-angle)*max(distance_world,.001)/aa);
        }
        else
        {
            if (distance_world < input.Geometry.x) discard;
            coverage *= saturate((distance_world-input.Geometry.x)/aa);
            const float angle = atan2(relative.y,relative.x);
            for (uint gap = 0; gap < input.GapRange.y; ++gap)
            {
                const float authored = GroundGapAngles[input.GapRange.x+gap];
                const float delta = abs(HsWrapAngle(angle-authored));
                if (delta < input.Geometry.z) discard;
                coverage *= saturate((delta-input.Geometry.z)*max(distance_world,.001)/aa);
            }
        }
    }
    else if(shape == 0)
    {
        const float band = (r-lerp(.12,.86,age))*12;
        coverage *= exp(-band*band);
    }
    else if(shape == 1 || shape == 2)
    {
        const float band = (r-lerp(.08,.7,age))*6;
        coverage *= exp(-band*band);
    }
    else if(shape == 3)
        coverage *= saturate(.8+.2*input.Local.x);
    else
        coverage *= exp(-r*r*3);
    const float2 uv = input.Local*.5+.5;
    const float2 seed_offset = float2(seed%31,seed%23)*.071;
    const float2 flow = VfxFlowCurl.SampleLevel(MaterialSampler,uv*1.7+seed_offset+float2(0,-age*.35),0);
    const float noise = VfxNoiseBasis.SampleLevel(MaterialSampler,uv*2.3+seed_offset+age*.17,0).r;
    flow_vector += flow*(shape == 1 || shape == 3 ? .45 : .15);
    coverage *= lerp(.8,1.0,noise);
    const float2 screen_uv = input.Position.xy*ScreenSize.zw;
    const HsSurfaceSample surface = HsLoadSurface(screen_uv);
    const float depth = dot(input.World-CameraTime.xyz,CameraForwardSoftness.xyz);
    if(HsSurfaceValid(surface))
    {
        const float3 scene = HsSurfaceWorldPosition(surface);
        const float clearance = dot(scene-CameraTime.xyz,CameraForwardSoftness.xyz)-depth;
        coverage *= shape >= 5 ? saturate((clearance+.05)/.08) : saturate(clearance/.35);
    }
    const float2 edge = min(screen_uv,1-screen_uv);
    coverage *= smoothstep(0,.025,min(edge.x,edge.y));
    // Stable per-source STBN modulation avoids frame-index shimmer and makes no temporal claim.
    const float stbn = VfxStbnScalar.Load(int4((uint2)input.Position.xy%64,seed%64,0));
    coverage *= (.98+.02*stbn)*input.Params.y*sin(3.14159265*age);
    const float2 aim = input.AimStrength.xy;
    const float2 screen_vector = aim*flow_vector.x+float2(-aim.y,aim.x)*flow_vector.y;
    const float2 offset = screen_vector*float2(1,-1)*min(input.AimStrength.z,.04)*coverage;
    return float4(offset,max(depth,0)*coverage,coverage);
}

#endif // HS_PROJECT_VFX_EFFECTS_HLSLI
