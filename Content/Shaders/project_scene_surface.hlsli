#ifndef HS_PROJECT_SCENE_SURFACE_HLSLI
#define HS_PROJECT_SCENE_SURFACE_HLSLI

struct GBufferOutput
{
    float4 BaseColor : SV_Target0;
    float2 Normal : SV_Target1;
    uint Metadata : SV_Target2;
    float4 Material : SV_Target3;
    float2 Motion : SV_Target4;
    float2 History : SV_Target5;
#if HS_SURFACE_SIDECAR_PLANES > 0
    uint4 Sidecar0 : SV_Target6;
#endif
#if HS_SURFACE_SIDECAR_PLANES > 1
    uint4 Sidecar1 : SV_Target7;
#endif
};

float4 SampleArcherDiffuse(uint material, float2 uv, HsSceneGradients gradients)
{
    const uint slice = min(material, max(ParticleOptions.w, 1u) - 1u);
    return ArcherDiffuse.SampleGrad(MaterialSampler, float3(uv, slice), gradients.uvDx, gradients.uvDy);
}

float3 SampleArcherNormal(uint material, float2 uv, HsSceneGradients gradients)
{
    const uint slice = min(material, max(ParticleOptions.w, 1u) - 1u);
    return ArcherNormal.SampleGrad(MaterialSampler, float3(uv, slice), gradients.uvDx, gradients.uvDy).xyz;
}

float3 SampleMonsterPbr(float2 uv, HsSceneGradients gradients, out float3 ram)
{
    const float3 basecolor = MonsterBasecolor.SampleGrad(MaterialSampler, uv, gradients.uvDx, gradients.uvDy).rgb;
    ram = MonsterRam.SampleGrad(MaterialSampler, uv, gradients.uvDx, gradients.uvDy).rgb;
    const float roughness = ram.r;
    const float metallic = ram.b;
    const float3 lit_base = basecolor * lerp(0.75, 1.0, roughness);
    const float3 metal_tint = lerp(float3(1.0, 1.0, 1.0), basecolor, metallic);
    return lit_base * metal_tint;
}

// Both passes share the facial alpha mask: replaced eyes must not leave opaque
// depth behind the jelly, and the new marks must stay solid in the depth pass.
float4 SampleFamilyColor(SceneOutput input, HsSceneGradients gradients)
{
    const float3 family_uv = float3(input.Uv, input.Mesh - HS_MESH_MONSTER_MELEE);
    float4 color = FamilyDiffuse.SampleGrad(MaterialSampler, family_uv,
                                            gradients.uvDx, gradients.uvDy);
    const bool dead = input.AnimationClip == HS_CHARACTER_CLIP_DEATH;
    const float strain = input.AnimationClip == HS_CHARACTER_CLIP_DRAW
        ? smoothstep(0.0, 0.35, input.AnimationProgress) : 0.0;
    if (!dead && strain <= 0.0) return color;
    const float2 authored_uv = float2((input.Uv.x - 0.015) / 0.72, 1.0 - input.Uv.y);
    const float2 authored_dx = float2(gradients.uvDx.x / 0.72, -gradients.uvDx.y);
    const float2 authored_dy = float2(gradients.uvDy.x / 0.72, -gradients.uvDy.y);
    const bool left_eye = authored_uv.x < 0.5;
    const float2 eye_center = float2(left_eye ? 0.434 : 0.566, 0.573);
    const float2 eye = authored_uv - eye_center;
    const float2 eye_dx = authored_dx;
    const float2 eye_dy = authored_dy;
    const float2 ellipse_eye = eye / float2(0.0365, 0.081);
    const float2 ellipse_dx_eye = eye_dx / float2(0.0365, 0.081);
    const float2 ellipse_dy_eye = eye_dy / float2(0.0365, 0.081);
    const float ellipse = length(ellipse_eye);
    float2 ellipse_gradient = 0.0;
    if (ellipse > 0.0)
        ellipse_gradient = ellipse_eye / ellipse;
    const float ellipse_dx = dot(ellipse_gradient, ellipse_dx_eye);
    const float ellipse_dy = dot(ellipse_gradient, ellipse_dy_eye);
    const float region_aa = max(abs(ellipse_dx) + abs(ellipse_dy), 0.001);
    const float region = 1.0 - smoothstep(1.0 - region_aa, 1.0 + region_aa, ellipse);
    if (region <= 0.0) return color;
    const float2 body_uv = float2((eye_center.x + (left_eye ? -0.09 : 0.09)) * 0.72 + 0.015,
                                1.0 - eye_center.y);
    // This is a fixed authored body-color anchor, not the varying surface UV.
    float4 body = FamilyDiffuse.SampleGrad(MaterialSampler,
                                           float3(body_uv, input.Mesh - HS_MESH_MONSTER_MELEE),
                                           float2(0.0, 0.0), float2(0.0, 0.0));
    body.a = 0.68;
    const float2 q = eye / float2(0.032, 0.073);
    const float2 q_dx = eye_dx / float2(0.032, 0.073);
    const float2 q_dy = eye_dy / float2(0.032, 0.073);
    // Normalized diagonal strokes stay within the original eye's UV island.
    float stroke_distance;
    float stroke_dx;
    float stroke_dy;
    if (dead)
    {
        const float diagonal_a = q.y - q.x;
        const float diagonal_b = q.y + q.x;
        const float2 diagonal_a_dxdy = float2(q_dx.y - q_dx.x, q_dy.y - q_dy.x);
        const float2 diagonal_b_dxdy = float2(q_dx.y + q_dx.x, q_dy.y + q_dy.x);
        if (abs(diagonal_a) <= abs(diagonal_b))
        {
            stroke_distance = abs(diagonal_a);
            stroke_dx = diagonal_a == 0.0 ? 0.0 : sign(diagonal_a) * diagonal_a_dxdy.x;
            stroke_dy = diagonal_a == 0.0 ? 0.0 : sign(diagonal_a) * diagonal_a_dxdy.y;
        }
        else
        {
            stroke_distance = abs(diagonal_b);
            stroke_dx = diagonal_b == 0.0 ? 0.0 : sign(diagonal_b) * diagonal_b_dxdy.x;
            stroke_dy = diagonal_b == 0.0 ? 0.0 : sign(diagonal_b) * diagonal_b_dxdy.y;
        }
    }
    else
    {
        const float slope = left_eye ? -0.48 : 0.48;
        const float diagonal = q.y - slope * q.x;
        stroke_distance = abs(diagonal);
        stroke_dx = diagonal == 0.0 ? 0.0 : sign(diagonal) * (q_dx.y - slope * q_dx.x);
        stroke_dy = diagonal == 0.0 ? 0.0 : sign(diagonal) * (q_dy.y - slope * q_dy.x);
    }
    const float stroke_aa = max(abs(stroke_dx) + abs(stroke_dy), 0.01);
    const float stroke = (1.0 - smoothstep(0.15 - stroke_aa, 0.15 + stroke_aa, stroke_distance)) *
        (1.0 - smoothstep(0.70, 0.90, max(abs(q.x), abs(q.y))));
    const float4 expression = lerp(body, float4(0.009, 0.006, 0.012, 1.0), stroke);
    return lerp(color, expression, region * (dead ? 1.0 : strain));
}

float4 SampleFamilyColor(SceneOutput input)
{
    return SampleFamilyColor(input, RasterSceneGradients(input));
}

#ifdef HS_GENERATED_CHARACTER_MATERIAL
HsMaterialContext HsCharacterMaterialContext(SceneOutput input, bool front,
    HsSceneGradients gradients, uint ordinal, uint demand)
{
    HsMaterialContext ctx = (HsMaterialContext)0;
    ctx.uv = input.Uv;
    ctx.d_uv_dx = gradients.uvDx;
    ctx.d_uv_dy = gradients.uvDy;
    ctx.actual_world_position = input.WorldPosition;
    ctx.d_actual_world_dx = gradients.worldDx;
    ctx.d_actual_world_dy = gradients.worldDy;
    ctx.stable_world_position = input.WorldPosition;
    ctx.d_stable_world_dx = gradients.worldDx;
    ctx.d_stable_world_dy = gradients.worldDy;
    ctx.mesh = input.Mesh;
    ctx.seed = input.EnvironmentSeed;
    if ((demand & HsContextEyeDistance) != 0u)
        ctx.eye_distance = length(CameraTime.xyz - input.WorldPosition);
    if ((demand & HsContextViewDirection) != 0u)
        ctx.view_direction = normalize(CameraTime.xyz - input.WorldPosition);
    ctx.parameter_base = CharacterMaterialParameterBases[ordinal / 4u][ordinal % 4u];
    ctx.sampled_ao = 1.0;
    ctx.sampled_alpha = 1.0;
    ctx.sampled_roughness = 0.3;
    const bool need_shading_normal = (demand & HsContextShadingNormal) != 0u;
    const bool need_tangent = need_shading_normal || (demand & HsContextTangent) != 0u;
    float3 normal = 0.0;
    float3 tangent = 0.0;
    float3 bitangent = 0.0;
    if (need_tangent || (demand & HsContextNormal) != 0u)
        normal = normalize(input.WorldNormal);
    if (need_tangent)
    {
        tangent = input.WorldTangent.xyz - normal * dot(normal, input.WorldTangent.xyz);
        const float tangent_length_squared = dot(tangent, tangent);
        tangent = tangent_length_squared > 0.0 ? tangent * rsqrt(tangent_length_squared) : HsBsdfTangent(normal);
        if (need_shading_normal) bitangent = cross(normal, tangent) * input.WorldTangent.w;
    }
    ctx.normal = normal;
    ctx.tangent = float4(tangent, input.WorldTangent.w);
    const bool need_color = (demand & (HsContextSampledBaseColor | HsContextSampledAlpha)) != 0u;
    const bool need_roughness = (demand & HsContextSampledRoughness) != 0u;
    if (input.Mesh == HS_MESH_ARCHER || (input.Mesh >= HS_MESH_MONSTER_MELEE && input.Mesh <= HS_MESH_MONSTER_SUICIDE))
    {
        const bool family = input.Mesh >= HS_MESH_MONSTER_MELEE;
        const uint slice = family ? input.Mesh - HS_MESH_MONSTER_MELEE : input.Material;
        float4 color = 0.0;
        float4 normal_map = 1.0;
        if (family)
        {
            if (need_color) color = SampleFamilyColor(input, gradients);
            if (need_shading_normal || need_roughness)
                normal_map = FamilyNormal.SampleGrad(MaterialSampler, float3(input.Uv, slice), gradients.uvDx, gradients.uvDy);
            if (need_color && input.Mesh == HS_MESH_MONSTER_SUICIDE)
            {
                const float3 charge_color = input.Charge < 0.5
                    ? lerp(float3(1.0, 0.26, 0.025), float3(1.0, 0.065, 0.012), input.Charge * 2.0)
                    : lerp(float3(1.0, 0.065, 0.012), float3(0.95, 0.008, 0.018), input.Charge * 2.0 - 1.0);
                color.rgb *= charge_color / float3(1.0, 0.26, 0.025);
            }
        }
        else
        {
            if (need_color) color = ArcherDiffuse.SampleGrad(MaterialSampler, float3(input.Uv, slice), gradients.uvDx, gradients.uvDy);
            // This atlas has no roughness channel; the authored material supplies it.
            if (need_shading_normal)
                normal_map = float4(ArcherNormal.SampleGrad(MaterialSampler, float3(input.Uv, slice), gradients.uvDx, gradients.uvDy).xyz, 1.0);
        }
        if (need_color) { ctx.sampled_base_color = color.rgb; ctx.sampled_alpha = color.a; }
        if (need_roughness) ctx.sampled_roughness = normal_map.a;
        if (need_shading_normal)
        {
            float3 tangent_normal = normal_map.xyz * 2.0 - 1.0;
            // Existing family UV.v conversion requires the Blender green-channel flip.
            if (family) tangent_normal.y = -tangent_normal.y;
            normal = normalize(tangent * tangent_normal.x + bitangent * tangent_normal.y + normal * tangent_normal.z);
        }
    }
    else if (input.Mesh >= HS_MESH_BOSS_FIVE_MINUTE && input.Mesh <= HS_MESH_BOSS_FINAL)
    {
        if (need_color) ctx.sampled_base_color = MonsterBasecolor.SampleGrad(MaterialSampler, input.Uv, gradients.uvDx, gradients.uvDy).rgb;
        if ((demand & (HsContextSampledRoughness | HsContextSampledMetallic | HsContextSampledAo)) != 0u)
        {
            const float3 ram = MonsterRam.SampleGrad(MaterialSampler, input.Uv, gradients.uvDx, gradients.uvDy).rgb;
            ctx.sampled_roughness = ram.r;
            ctx.sampled_metallic = ram.b;
            ctx.sampled_ao = ram.g;
        }
        if ((demand & HsContextSampledEmission) != 0u)
            ctx.sampled_emission = MonsterEmissive.SampleGrad(MaterialSampler, input.Uv, gradients.uvDx, gradients.uvDy).rgb;
    }
    if (need_shading_normal) ctx.shading_normal = front ? normal : -normal;
    return ctx;
}

bool HsCharacterSceneCovered(SceneOutput input, bool front, HsSceneGradients gradients)
{
    const uint ordinal = HsCharacterOrdinal(input.MaterialId);
    if (!front || !HsCharacterOpaqueOrdinalValid(ordinal))
        return false;
    return HsCharacterEvaluateOpacity(HsCharacterMaterialContext(input, front, gradients, ordinal,
        HsCharacterOpacityContextDemand(ordinal)), ordinal) >= HsMaterialOpacityCutoff;
}

HsSurfaceClosure HsCharacterClosureToWorld(HsSurfaceClosure surface, HsMaterialContext ctx)
{
    if (!surface.normal_is_world)
    {
        const float3 n = ctx.shading_normal;
        const float3 t = normalize(ctx.tangent.xyz - n * dot(n, ctx.tangent.xyz));
        const float3 b = cross(n, t) * ctx.tangent.w;
        surface.normal = t * surface.normal.x + b * surface.normal.y + n * surface.normal.z;
        surface.tangent = t * surface.tangent.x + b * surface.tangent.y + n * surface.tangent.z;
    }
    surface.normal = normalize(surface.normal);
    surface.normal_is_world = true;
    return surface;
}
#endif

bool HsIsTreeSurface(SceneOutput input)
{
    return input.Mesh == HS_MESH_TREE_TRUNK || input.Mesh == HS_MESH_TREE_CANOPY ||
        (input.Mesh == HS_MESH_GROUND_DETAIL && (input.AnimationClip == HS_GROUND_DETAIL_PINE_FIELD || input.AnimationClip == HS_GROUND_DETAIL_BIRCH_FIELD));
}

bool HsTreeCutoutCovered(SceneOutput input)
{
#ifdef HS_LOCAL_PROBE_CAPTURE
    return true;
#else
    if (!HsIsTreeSurface(input) || GrassBenderCount.x == 0u)
        return true;
    const float3 to_pixel = input.WorldPosition - CameraTime.xyz;
    const float3 up_axis = normalize(LodViewUp.xyz);
    const uint target_count = min(GrassBenderCount.x, 32u);
    float min_visibility = 1.0;
    for (uint i = 0u; i < target_count; ++i)
    {
        const float4 actor = GrassBenders[i];
        const bool is_player = (i == 0u);
        const float depth_pad = is_player ? 0.35 : 0.25;
        const float3 to_target = actor.xyz - CameraTime.xyz;
        const float target_distance = length(to_target);
        if (target_distance <= 0.25) continue;
        const float3 ray_dir = to_target / target_distance;
        const float t = dot(to_pixel, ray_dir);
        if (t <= 0.1 || t >= target_distance - depth_pad) continue;
        const float depth_fade = smoothstep(target_distance - depth_pad,
            target_distance - depth_pad - 0.65, t);
        const float3 perp = to_pixel - ray_dir * t;
        const float vertical_component = dot(perp, up_axis);
        const float vert_scale = is_player ? 0.72 : 0.85;
        const float3 adjusted_perp = perp + up_axis * (vertical_component * (vert_scale - 1.0));
        const float proj_dist = length(adjusted_perp) * (target_distance / max(t, 0.25));
        float organic = 0.0;
        if (input.Mesh == HS_MESH_TREE_CANOPY || input.Mesh == HS_MESH_GROUND_DETAIL)
        {
            const float amp = is_player ? 0.18 : 0.14;
            organic = (sin(input.WorldPosition.x * 3.7 + input.WorldPosition.z * 2.9) +
                       cos(input.WorldPosition.y * 4.1 - input.WorldPosition.x * 2.3)) *
                      (0.5 * amp);
        }
        const float inner_base = is_player ? 1.05 : clamp(actor.w * 0.96, 0.65, 3.0);
        const float inner_r = max(0.05, inner_base + organic);
        const float outer_r = inner_r + (is_player ? 1.30 : 0.85);
        const float vis = lerp(1.0, smoothstep(inner_r, outer_r, proj_dist), depth_fade);
        min_visibility = min(min_visibility, vis);
        if (min_visibility <= 0.001) return false;
    }
    if (min_visibility >= 0.999) return true;
    const float ign = HsInterleavedGradientNoise(floor(input.Position.xy));
    return min_visibility > ign;
#endif
}

bool HsSceneCovered(SceneOutput input, bool front, bool environment_opaque,
                    HsSceneGradients gradients, uint materialWord,
                    bool defer_environment_opacity = false)
{
    if (input.MaterialBindings.y != HsCharacterInvalidOrdinal &&
        !HsCharacterOpaqueOrdinalValid(input.MaterialBindings.x)) return false;
    if (!HsTreeCutoutCovered(input) ||
        (!front && input.Mesh != HS_MESH_TREE_CANOPY && input.Mesh != HS_MESH_GRASS) ||
        input.Mesh == HS_MESH_ENEMY_PROJECTILE)
        return false;

    if (input.Mesh == HS_MESH_ARCHER || (input.Mesh >= HS_MESH_MONSTER_MELEE && input.Mesh <= HS_MESH_MONSTER_SUICIDE))
    {
        const bool family = input.Mesh >= HS_MESH_MONSTER_MELEE;
        const float4 base_color = family
            ? SampleFamilyColor(input, gradients)
            : SampleArcherDiffuse(input.Material, input.Uv, gradients);
        if (base_color.a < (family ? 0.98 : 0.2))
            return false;
    }

    if (input.Mesh == HS_MESH_GROUND || input.Mesh == HS_MESH_DIRT_PATCH ||
        ((input.Mesh >= HS_MESH_TREE_TRUNK && input.Mesh <= HS_MESH_GRASS) || input.Mesh == HS_MESH_GROUND_DETAIL || input.Mesh == HS_MESH_MEADOW_SURFACE))
    {
        if (!defer_environment_opacity && !environment_opaque && (input.Mesh == HS_MESH_TREE_CANOPY || input.Mesh == HS_MESH_GRASS))
        {
            const HsMaterialContext material_context =
                EnvironmentMaterialContext(input, front, gradients, materialWord);
            if (HsMaterialEvaluateOpacity(material_context) < HsMaterialOpacityCutoff)
                return false;
        }
    }
    return true;
}

// Integral of a unit-period line centered at each integer. Integrating over
// the explicit pixel footprint keeps the diagnostic itself free of aliasing.
float2 HsGridLineIntegral(float2 position, float half_width)
{
    const float2 phase = frac(position);
    return floor(position) * (2.0 * half_width) +
        min(phase, half_width) + max(phase - (1.0 - half_width), 0.0);
}

float HsGridCoverage(float2 position, float2 footprint, float half_width)
{
    footprint = max(footprint, 0.000001);
    const float2 coverage = saturate((
        HsGridLineIntegral(position + footprint * 0.5, half_width) -
        HsGridLineIntegral(position - footprint * 0.5, half_width)) / footprint);
    return 1.0 - (1.0 - coverage.x) * (1.0 - coverage.y);
}

float2 HsMicroNoiseGrad(float2 p)
{
    const float2 i = floor(p);
    const float2 f = frac(p);
    const float2 u = f * f * (3.0 - 2.0 * f);
    const float2 du = 6.0 * f * (1.0 - f);
    const float a = frac(sin(dot(i, float2(127.1, 311.7))) * 43758.5453);
    const float b = frac(sin(dot(i + float2(1.0, 0.0), float2(127.1, 311.7))) * 43758.5453);
    const float c = frac(sin(dot(i + float2(0.0, 1.0), float2(127.1, 311.7))) * 43758.5453);
    const float d = frac(sin(dot(i + float2(1.0, 1.0), float2(127.1, 311.7))) * 43758.5453);
    const float k0 = b - a, k1 = c - a, k2 = a - b - c + d;
    return du * float2(k0 + k2 * u.y, k1 + k2 * u.x);
}
float HsMacroValueNoise(float2 p)
{
    const float2 i = floor(p);
    const float2 f = frac(p);
    const float2 u = f * f * (3.0 - 2.0 * f);
    const float a = frac(sin(dot(i, float2(127.1, 311.7))) * 43758.5453);
    const float b = frac(sin(dot(i + float2(1.0, 0.0), float2(127.1, 311.7))) * 43758.5453);
    const float c = frac(sin(dot(i + float2(0.0, 1.0), float2(127.1, 311.7))) * 43758.5453);
    const float d = frac(sin(dot(i + float2(1.0, 1.0), float2(127.1, 311.7))) * 43758.5453);
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y) * 2.0 - 1.0;
}
float3 HsPerturbMicroNormal(float3 world_n, float4 tangent, float2 micro_coord, float strength)
{
    if (strength <= 0.0) return world_n;
    const float2 g = HsMicroNoiseGrad(micro_coord) * 0.7 + HsMicroNoiseGrad(micro_coord * 2.3 + 17.3) * 0.3;
    const float3 n = normalize(world_n);
    float3 t = tangent.xyz - n * dot(n, tangent.xyz);
    const float len2 = dot(t, t);
    t = len2 > 1e-6 ? t * rsqrt(len2) : HsBsdfTangent(n);
    const float3 b = cross(n, t) * (tangent.w < 0.0 ? -1.0 : 1.0);
    return normalize(n - (t * g.x + b * g.y) * strength);
}

float HsSackBurlapHeight(float2 local, float3 world_pos)
{
    const float2 weave_coord = local * 28.0 + HsMacroValueNoise(local * 9.0) * 0.35;
    const float warp = HsMacroValueNoise(float2(weave_coord.x * 1.5, weave_coord.y * 0.5));
    const float weft = HsMacroValueNoise(float2(weave_coord.x * 0.5, weave_coord.y * 1.5 + 11.7));
    const float grain = HsMacroValueNoise(local * 42.0 + 5.3) * 0.5 + HsMacroValueNoise(local * 14.0 + 19.1) * 0.5;
    const float weave = warp * 0.38 + weft * 0.38 + grain * 0.24;
    const float folds = sin(local.x * 18.849556 + HsMacroValueNoise(local * float2(6.0, 3.0) + world_pos.xz * 2.0) * 2.8) * 0.45
        + HsMacroValueNoise(local * float2(7.0, 4.0) + world_pos.xz * 3.5) * 0.55;
    return folds * 0.65 + weave * 0.35;
}

// One motion/history convention for every G-buffer writer: MV is previous minus
// current unjittered UV, History is previous NDC depth and scaled confidence.
void HsWriteSurfaceHistory(inout GBufferOutput output, SceneOutput input, float confidence_scale)
{
    const float2 current_uv = input.Position.xy * ScreenSize.zw - SurfaceJitterUv.xy;
    const float4 previous_unjittered_clip = input.PreviousUnjitteredClipPosition;
    const bool history_valid = input.HistoryConfidence > 0.0 &&
        SurfaceViewOrigin.w > 0.5 &&
        input.Position.w > 0.0 && previous_unjittered_clip.w > 0.0 &&
        all(isfinite(input.Position)) && all(isfinite(current_uv)) && all(isfinite(previous_unjittered_clip));
    if (history_valid)
    {
        const float2 motion = HsSurfaceClipUv(previous_unjittered_clip) - current_uv;
        const float previous_depth = previous_unjittered_clip.z / previous_unjittered_clip.w;
        if (all(isfinite(motion)) && isfinite(previous_depth))
        {
            output.Motion = motion;
            output.History = float2(previous_depth, input.HistoryConfidence * confidence_scale);
        }
    }
}

GBufferOutput HsEvaluateSceneSurface(SceneOutput input, bool front,
                                     bool environment_opaque,
                                     HsSceneGradients gradients,
                                     uint materialWord,
                                     bool cover_environment_surface = false)
{
    GBufferOutput output;
    output.BaseColor = input.Color;
    output.Material = float4(0.3, 0.0, 1.0, 0.0);
    output.Metadata = HsPackSurfaceMetadata(uint2(input.MaterialId, input.SurfaceFlags));
    output.Motion = 0.0;
    output.History = 0.0;
#if HS_SURFACE_SIDECAR_PLANES > 0
    output.Sidecar0 = 0u;
#endif
#if HS_SURFACE_SIDECAR_PLANES > 1
    output.Sidecar1 = 0u;
#endif
    HsWriteSurfaceHistory(output, input, 1.0);
    float3 world_normal = normalize(input.WorldNormal);
    float roughness = 0.3;
#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
    if (input.Mesh == HS_MESH_ARCHER || (input.Mesh >= HS_MESH_MONSTER_MELEE && input.Mesh <= HS_MESH_MONSTER_SUICIDE))
    {
        const bool family = input.Mesh >= HS_MESH_MONSTER_MELEE;
        const float3 uv = float3(input.Uv, input.Mesh - HS_MESH_MONSTER_MELEE);
        const float4 base_color = family ? SampleFamilyColor(input, gradients)
            : SampleArcherDiffuse(input.Material, input.Uv, gradients);
        output.BaseColor = float4(base_color.rgb, 1.0);
        const float4 normal_map = family
            ? FamilyNormal.SampleGrad(MaterialSampler, uv,
                                      gradients.uvDx, gradients.uvDy)
            : float4(SampleArcherNormal(input.Material, input.Uv, gradients), 0.3);
        roughness = normal_map.a;
        float3 tangent_normal = normal_map.xyz * 2.0 - 1.0;
        // Blender +Y normals need a green flip after the cooker's UV.v flip.
        if (family) tangent_normal.y = -tangent_normal.y;
        const float3 tangent = normalize(input.WorldTangent.xyz -
            world_normal * dot(world_normal, input.WorldTangent.xyz));
        const float3 bitangent = normalize(cross(world_normal, tangent)) * input.WorldTangent.w;
        world_normal = normalize(tangent * tangent_normal.x +
            bitangent * tangent_normal.y + world_normal * tangent_normal.z);
    }
#endif
    output.Material.r = roughness;
#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
    if (input.Mesh >= HS_MESH_BOSS_FIVE_MINUTE && input.Mesh <= HS_MESH_BOSS_FINAL)
    {
        float3 ram;
        output.BaseColor = float4(SampleMonsterPbr(input.Uv, gradients, ram), 1.0);
        output.Material = float4(ram.r, ram.b, ram.g, 0.0);
    }
#endif
    if ((LodClock.w & HS_FRAME_GRID_FLOOR_PROBE) != 0 && (input.Mesh == HS_MESH_GROUND || input.Mesh == HS_MESH_DIRT_PATCH))
    {
        const float2 position = input.EnvironmentStableWorld.xz;
        const float2 footprint = abs(gradients.stableDx.xz) + abs(gradients.stableDy.xz);
        const float minor = HsGridCoverage(position, footprint, 0.025);
        const float major = HsGridCoverage(position / 5.0, footprint / 5.0, 0.012);
        output.BaseColor = float4(lerp(lerp(float3(0.045, 0.055, 0.065),
            float3(0.65, 0.65, 0.65), minor), float3(0.95, 0.75, 0.30), major), 0.5);
        world_normal = float3(0.0, 1.0, 0.0);
        output.Material = float4(1.0, 0.0, 1.0, 0.0);
    }
#ifdef HS_TERRAIN_VISIBILITY_RESOLVE
    else
#else
    else if (input.Mesh == HS_MESH_GROUND || input.Mesh == HS_MESH_DIRT_PATCH || ((input.Mesh >= HS_MESH_TREE_TRUNK && input.Mesh <= HS_MESH_GRASS) || input.Mesh == HS_MESH_GROUND_DETAIL || input.Mesh == HS_MESH_MEADOW_SURFACE))
#endif
    {
        const HsMaterialContext material_context =
            EnvironmentMaterialContext(input, front, gradients, materialWord);
        EnvMaterial m = (EnvMaterial)0;
#ifdef HS_GENERATED_ENVIRONMENT_MATERIAL
        HsSurfaceClosure surface;
        if (cover_environment_surface)
            surface = HsMaterialEvaluateCoveredSurface(material_context);
        else
            surface = HsMaterialEvaluateSurface(material_context);
#else
        HsSurfaceClosure surface = HsMaterialEvaluateSurface(material_context);
#endif
        {
            m.color = surface.base_color;
            m.roughness = surface.roughness;
            m.ao = surface.ao;
            if (surface.normal_is_world)
                m.normal = normalize(surface.normal);
            else
            {
                const float3 n = material_context.shading_normal;
                const float3 t = normalize(material_context.tangent.xyz -
                    n * dot(n, material_context.tangent.xyz));
                const float3 b = normalize(cross(n, t)) * material_context.tangent.w;
                m.normal = normalize(t * surface.normal.x + b * surface.normal.y + n * surface.normal.z);
                surface.tangent = t * surface.tangent.x + b * surface.tangent.y + n * surface.tangent.z;
            }
            if (!surface.unlit)
            {
                if (input.Mesh == HS_MESH_TREE_TRUNK || input.Mesh == HS_MESH_ROCK)
                {
                    const float macro = HsMacroValueNoise(material_context.actual_world_position.xz * 0.35 +
                        material_context.actual_world_position.y * 0.25);
                    m.color *= 1.0 + macro * 0.07;
                    m.roughness = saturate(m.roughness + macro * 0.05);
                    if (input.Mesh == HS_MESH_ROCK)
                    {
                        const float3 p = material_context.actual_world_position;
                        const float2 slant = float2(p.x + 0.62 * p.z + 0.35 * p.y, p.y * 1.3 - 0.48 * p.x + 0.55 * p.z);
                        const float weather = HsMacroValueNoise(p.xz * 1.15 + p.y * 0.7);
                        const float patches = HsMacroValueNoise(slant * 4.7) * 0.6 + HsMacroValueNoise(slant * 13.0) * 0.4;
                        // Weathered stone keeps the scan's contrast but loses most of its hue.
                        const float luma = dot(m.color, float3(0.2126, 0.7152, 0.0722));
                        m.color = lerp(m.color, luma * float3(1.0, 0.985, 0.95), 0.72) * (0.60 / (1.0 + 1.5 * luma));
                        m.color *= 1.0 + 0.38 * patches;
                        // Joints: the zero set of a warped noise gives long broken cracks.
                        const float joint = abs(HsMacroValueNoise(slant * 2.7 + 0.45 * patches) + 0.10 * patches);
                        const float crack = (1.0 - smoothstep(0.02, 0.075, joint)) * smoothstep(-0.75, -0.10, weather + patches);
                        // Rain carries dirt down the steep faces.
                        const float steep = 1.0 - smoothstep(0.35, 0.80, m.normal.y);
                        const float streak = HsMacroValueNoise(float2((p.x - p.z) * 7.0, p.y * 0.9));
                        m.color *= 1.0 - 0.42 * steep * smoothstep(0.05, 0.75, streak);
                        m.color *= 1.0 - 0.68 * crack;
                        m.ao *= 1.0 - 0.45 * crack;
                    }
                }
                if (input.Mesh == HS_MESH_TREE_CANOPY)
                {
                    const float3 p = material_context.actual_world_position;
                    const float2 tree_off = float2(input.EnvironmentSeed & 63u, (input.EnvironmentSeed >> 6u) & 63u) * 0.37;
                    const float cluster = HsMacroValueNoise(p.xz * 0.45 + p.y * 0.35);
                    const float twig = HsMacroValueNoise(p.xz * 2.15 + p.y * 1.65 + tree_off);
                    m.color *= lerp(float3(0.91, 0.94, 0.99), float3(1.08, 1.05, 0.94), saturate(cluster * 0.5 + 0.5));
                    m.color *= lerp(float3(0.92, 0.96, 0.90), float3(1.09, 1.04, 0.92), saturate(twig * 0.5 + 0.5));
                    m.roughness = saturate(m.roughness + cluster * 0.05 + twig * 0.04);
                }
                if (input.Mesh == HS_MESH_GROUND_DETAIL)
                {
                    const float cell = HS_ATLAS_CELL;
                    const float2 bark_local = (input.Uv - HS_ATLAS_TWIG_BARK) / cell;
                    const float2 plank_local = (input.Uv - HS_ATLAS_FENCE_WOOD) / cell;
                    const bool log_bark = (input.AnimationClip == HS_GROUND_DETAIL_STUMP_ROOTS || input.AnimationClip == HS_GROUND_DETAIL_FALLEN_LOG ||
                        input.AnimationClip == HS_GROUND_DETAIL_LOG_FRESH || input.AnimationClip == HS_GROUND_DETAIL_LOG_ROTTEN) &&
                        HsInGroundDetailCell(bark_local);
                    const bool plank = HsInGroundDetailCell(plank_local);
                    const float2 hoop_local = (input.Uv - HS_ATLAS_LICHEN_BARK) / cell;
                    if ((input.AnimationClip == HS_GROUND_DETAIL_BARREL_INTACT || input.AnimationClip == HS_GROUND_DETAIL_BARREL_BROKEN) && HsInGroundDetailCell(hoop_local))
                    {
                        // Barrel hoops: dark forged iron under patchy rust.
                        const float rust = smoothstep(-0.35, 0.55, HsMacroValueNoise(saturate(hoop_local) * 70.0) * 0.6 + HsMacroValueNoise(saturate(hoop_local) * 260.0) * 0.4);
                        m.color = lerp(float3(0.115, 0.110, 0.105), float3(0.085, 0.040, 0.020), rust);
                        m.roughness = lerp(0.42, 0.86, rust);
                        surface.metallic = 1.0 - rust;
                        m.normal = material_context.shading_normal;
                        m.ao = 1.0;
                    }
                    const float2 cut_local = (input.Uv - HS_ATLAS_FENCE_END) / cell;
                    if (HsInGroundDetailCell(cut_local))
                    {
                        if (input.AnimationClip == HS_GROUND_DETAIL_FALLEN_LOG)
                        {
                            // Weathered end grain: growth rings, a dark heart and radial checks.
                            const float2 c = (saturate(cut_local) - 0.5) * 0.64;
                            const float r = length(c);
                            const float angle = atan2(c.y, c.x);
                            const float ring = frac((r + 0.004 * HsMacroValueNoise(c * 40.0)) * 130.0);
                            const float check = (1.0 - smoothstep(0.012, 0.05, abs(sin(angle * 2.5 + 1.7 * HsMacroValueNoise(float2(r * 18.0, angle))))))
                                * smoothstep(0.03, 0.09, r);
                            m.color = float3(0.25, 0.215, 0.17) * lerp(0.78, 1.06, smoothstep(0.25, 0.65, ring)) *
                                lerp(0.72, 1.0, smoothstep(0.02, 0.10, r)) * (1.0 - 0.6 * check);
                            m.roughness = 0.86;
                            m.ao = min(m.ao, 1.0 - 0.5 * check);
                            m.normal = material_context.shading_normal;
                        }
                        else
                            m.color *= float3(0.52, 0.41, 0.30);
                    }
                    if (log_bark || plank)
                    {
                        const uint prop_h = EnvHash(input.EnvironmentSeed ^ (input.AnimationClip * 2654435761u));
                        const float2 uv_off = float2((prop_h & 0xffu) / 255.0, ((prop_h >> 8u) & 0xffu) / 255.0);
                        // Bark wraps a whole number of tiles around (x) so the cylinder closes without a seam.
                        const float2 span = plank ? 8.0.xx : input.AnimationClip == HS_GROUND_DETAIL_STUMP_ROOTS ? float2(2.0, 1.0) :
                            input.AnimationClip == HS_GROUND_DETAIL_LOG_FRESH ? float2(2.0, 4.0) : float2(2.0, 3.0);
                        // Fallen logs keep rough bark; the smooth zelkova slice reads as stripped wood on them.
                        const uint bark_choices = input.AnimationClip == HS_GROUND_DETAIL_FALLEN_LOG || input.AnimationClip == HS_GROUND_DETAIL_LOG_ROTTEN ? HS_BARK_SLICE_SMOOTH : HS_BARK_SLICE_PLANK;
                        const float bark_slice = plank ? float(HS_BARK_SLICE_PLANK) : float((prop_h >> 16u) % bark_choices);
                        const float3 uv = float3((plank ? plank_local : bark_local) * span + uv_off, bark_slice);
                        const float2 dx = gradients.uvDx * (span / cell), dy = gradients.uvDy * (span / cell);
                        const float3 albedo = BarkBase.SampleGrad(EnvironmentWrap, uv, dx, dy).rgb;
                        const float2 ra = BarkSurface.SampleGrad(EnvironmentWrap, uv, dx, dy).rg;
                        const float3 tn = EnvDecode(BarkNormal.SampleGrad(EnvironmentWrap, uv, dx, dy).rg);
                        const float3 detail_n = EnvDecode(BarkDetail.SampleGrad(EnvironmentWrap, uv, dx, dy).rg);
                        const float eye_dist = material_context.eye_distance > 0.0 ? material_context.eye_distance : rcp(max(input.Position.w, 1e-4));
                        const float detail_fade = 1.0 - smoothstep(20.0, 42.0, eye_dist);
                        const float3 combined_tn = EnvRNM(tn, normalize(lerp(float3(0.0, 0.0, 1.0), detail_n, detail_fade)));
                        // Fallen wood greys as it weathers; fresh cuts (24) keep the living tone.
                        const float grey = plank ? 0.58 : (input.AnimationClip == HS_GROUND_DETAIL_LOG_FRESH ? 0.05 : 0.18);
                        m.color = lerp(albedo, dot(albedo, float3(0.2126, 0.7152, 0.0722)).xxx * float3(1.0, 0.96, 0.9), grey);
                        if (log_bark) m.color *= float3(0.68, 0.60, 0.52);
                        // Every board samples its own place in the cell, so a coarse noise tells neighbours apart.
                        if (plank) m.color *= float3(0.63, 0.555, 0.48) * lerp(0.40, 1.0, smoothstep(0.08, 0.34, albedo.g)) *
                            (1.0 + 0.30 * HsMacroValueNoise(plank_local * float2(3.0, 17.0)));
                        const float var_t = ((prop_h >> 20u) & 0xffu) / 255.0;
                        m.color *= lerp(float3(0.92, 0.94, 0.97), float3(1.07, 1.03, 0.96), var_t);
                        const float damp = 1.0 - smoothstep(0.02, 0.28, material_context.actual_world_position.y);
                        m.color *= lerp(1.0, 0.84, damp * 0.65);
                        m.roughness = saturate(ra.x + (var_t - 0.5) * 0.06 - damp * 0.05);
                        m.ao = min(m.ao, ra.y);
                        const float3 n = material_context.shading_normal;
                        const float3 t = normalize(material_context.tangent.xyz - n * dot(n, material_context.tangent.xyz));
                        const float3 b = normalize(cross(n, t)) * material_context.tangent.w;
                        m.normal = normalize(t * combined_tn.x + b * combined_tn.y + n * combined_tn.z);
                    }
                }
                if (input.Mesh == HS_MESH_GROUND_DETAIL && input.AnimationClip == HS_GROUND_DETAIL_SACK_TIED)
                {
                    m.color = lerp(m.color, dot(m.color, float3(0.2126, 0.7152, 0.0722)).xxx, 0.45) * float3(0.50, 0.44, 0.37) *
                        lerp(0.5, 1.0, smoothstep(-0.7, 0.35, material_context.shading_normal.y));
                    const float2 sack_local = (input.Uv - HS_ATLAS_DAISY) / HS_ATLAS_CELL;
                    if (HsInGroundDetailCell(sack_local))
                    {
                        const float2 sack_uv = saturate(sack_local);
                        const float3 world_pos = material_context.actual_world_position;
                        const float eps = 0.004;
                        const float h0 = HsSackBurlapHeight(sack_uv, world_pos);
                        const float hx = HsSackBurlapHeight(sack_uv + float2(eps, 0.0), world_pos);
                        const float hy = HsSackBurlapHeight(sack_uv + float2(0.0, eps), world_pos);
                        const float2 dh = float2(hx - h0, hy - h0) / eps;
                        const float crease = saturate(0.5 - 0.5 * h0);
                        const float weave_var = HsMacroValueNoise(sack_uv * 28.0);
                        const float belly_wear = smoothstep(0.15, -0.45, material_context.shading_normal.y) *
                            saturate(0.55 + 0.45 * HsMacroValueNoise(world_pos.xz * 5.0));
                        m.color *= lerp(0.82, 1.12, saturate(0.5 + 0.5 * h0)) * (1.0 + 0.08 * weave_var);
                        m.color *= lerp(1.0, float3(0.84, 0.80, 0.72), belly_wear * 0.45);
                        m.roughness = saturate(max(m.roughness, 0.86) + 0.06 * abs(weave_var) + 0.04 * crease);
                        m.ao = min(m.ao, 1.0 - 0.28 * crease);
                        const float3 n = m.normal;
                        float3 t = material_context.tangent.xyz - n * dot(n, material_context.tangent.xyz);
                        const float t_len2 = dot(t, t);
                        t = t_len2 > 1e-6 ? t * rsqrt(t_len2) : HsBsdfTangent(n);
                        const float3 b = cross(n, t) * (material_context.tangent.w < 0.0 ? -1.0 : 1.0);
                        m.normal = normalize(n - (t * dh.x + b * dh.y) * 0.022);
                    }
                }
                if (input.Mesh == HS_MESH_GROUND_DETAIL && input.AnimationClip == HS_GROUND_DETAIL_SPENT_FIRE)
                    m.color = lerp(m.color, dot(m.color, float3(0.2126, 0.7152, 0.0722)).xxx, 0.6);
                if (input.Mesh == HS_MESH_GROUND_DETAIL && input.AnimationClip == HS_GROUND_DETAIL_SHRUB_LOW)
                    m.color *= float3(1.25, 0.78, 0.55);
                if (input.Mesh == HS_MESH_GROUND_DETAIL && input.AnimationClip == HS_GROUND_DETAIL_BIRCH_FIELD)
                    m.color *= 0.62;
                const float micro_dist = material_context.eye_distance > 0.0
                    ? material_context.eye_distance : rcp(max(input.Position.w, 1e-4));
                const bool micro_eligible = input.Mesh == HS_MESH_GROUND || input.Mesh == HS_MESH_TREE_TRUNK || input.Mesh == HS_MESH_ROCK ||
                    input.Mesh == HS_MESH_DIRT_PATCH || input.Mesh == HS_MESH_MEADOW_SURFACE ||
                    (input.Mesh == HS_MESH_GROUND_DETAIL && (input.SurfaceFlags & HsSurfaceFoliageLeaf) == 0u);
                if (micro_eligible && micro_dist < 11.0)
                {
                    const float fade = 1.0 - smoothstep(2.5, 11.0, micro_dist);
                    const float2 micro_uv = input.Mesh == HS_MESH_MEADOW_SURFACE
                        ? material_context.actual_world_position.xz * 7.5 : input.Uv * 14.0;
                    const float strength = (input.Mesh == HS_MESH_MEADOW_SURFACE ? 0.085 : 0.105) * fade * (1.0 - surface.coat_weight);
                    m.normal = HsPerturbMicroNormal(m.normal, input.WorldTangent, micro_uv, strength);
                }
            }
        }
        output.BaseColor=float4(m.color,surface.specular);world_normal=m.normal;
        output.Material=float4(m.roughness,saturate(surface.metallic),m.ao,0);
#if HS_SURFACE_SIDECAR_PLANES > 0
        const uint ordinal = input.MaterialId - HS_ENVIRONMENT_MATERIAL_ID_BASE;
        const uint varying_mask = ordinal < HsAuthoredMaterialCount
            ? MaterialVaryingMasks[ordinal / 4u][ordinal % 4u] : 0u;
        if (varying_mask != 0u)
        {
            surface.normal = world_normal;
            surface.normal_is_world = true;
            if ((varying_mask & 1u) != 0u)
            {
                const float tangent_length_squared = dot(surface.tangent, surface.tangent);
                // The zero authored direction has the BSDF's default tangent.
                surface.tangent = tangent_length_squared > 0.0
                    ? surface.tangent * rsqrt(tangent_length_squared)
                    : HsBsdfTangent(world_normal);
            }
            uint4 plane0, plane1;
            HsPackMaterialSidecars(surface, varying_mask,
                MaterialSidecarOffsets[0], MaterialSidecarOffsets[1], plane0, plane1);
            output.Sidecar0 = plane0;
#if HS_SURFACE_SIDECAR_PLANES > 1
            output.Sidecar1 = plane1;
#endif
        }
#endif
    }
    output.Normal = HsEncodeSurfaceNormal(world_normal);
    return output;
}

#ifdef HS_GENERATED_CHARACTER_MATERIAL
GBufferOutput HsCharacterEvaluateSceneSurface(SceneOutput input, HsMaterialContext ctx,
    uint ordinal)
{
    HsSurfaceClosure surface = HsCharacterClosureToWorld(HsCharacterEvaluateSurface(ctx, ordinal), ctx);
    // Use the actual primary surface in both raster and Visibility evaluation.
    const float3 entity_world = HsReconstructSurfaceRelative(
        HsSurfaceRasterUv(int2(input.Position.xy)), input.Position.z) + SurfaceViewOrigin.xyz;
    const float4 entity_surface = HsEntitySurface(input.Mesh, input.InstanceKey, entity_world);
    surface.emission += entity_surface.rgb;
    float3 normal = surface.normal;
    const float char_dist = length(CameraTime.xyz - entity_world);
    if (!surface.unlit && char_dist < 8.0 && (input.Mesh == HS_MESH_ARCHER || (input.Mesh >= HS_MESH_BOSS_FIVE_MINUTE && input.Mesh <= HS_MESH_BOSS_FINAL)))
    {
        const float micro_fade = 1.0 - smoothstep(2.0, 8.0, char_dist);
        normal = HsPerturbMicroNormal(normal, float4(ctx.tangent.xyz, ctx.tangent.w),
            input.Uv * 24.0, micro_fade * 0.065);
        surface.normal = normal;
    }
    GBufferOutput output = (GBufferOutput)0;
    output.BaseColor = float4(surface.base_color, surface.specular);
    output.Normal = HsEncodeSurfaceNormal(normal);
    output.Metadata = HsPackSurfaceMetadata(uint2(input.MaterialId, input.SurfaceFlags));
    output.Material = float4(surface.roughness, saturate(surface.metallic), surface.ao, 0.0);
    HsWriteSurfaceHistory(output, input, 1.0 - entity_surface.a);
#if HS_SURFACE_SIDECAR_PLANES > 0
    const uint varying_mask = CharacterMaterialVaryingMasks[ordinal / 4u][ordinal % 4u];
    if ((varying_mask & 1u) != 0u)
    {
        const float tangent_length_squared = dot(surface.tangent, surface.tangent);
        surface.tangent = tangent_length_squared > 0.0
            ? surface.tangent * rsqrt(tangent_length_squared) : HsBsdfTangent(normal);
    }
    uint4 plane0, plane1;
    HsPackMaterialSidecars(surface, varying_mask, MaterialSidecarOffsets[0], MaterialSidecarOffsets[1], plane0, plane1);
    output.Sidecar0 = plane0;
#if HS_SURFACE_SIDECAR_PLANES > 1
    output.Sidecar1 = plane1;
#endif
#endif
    return output;
}

GBufferOutput HsCharacterEvaluateSceneSurface(SceneOutput input, bool front,
    HsSceneGradients gradients)
{
    const uint ordinal = HsCharacterOrdinal(input.MaterialId);
    return HsCharacterEvaluateSceneSurface(input,
        HsCharacterMaterialContext(input, front, gradients, ordinal,
            HsCharacterSurfaceContextDemand(ordinal) | HsContextShadingNormal | HsContextTangent), ordinal);
}

GBufferOutput CharacterScenePS(SceneOutput input, bool front : SV_IsFrontFace)
{
    const HsSceneGradients gradients = RasterSceneGradients(input);
    const uint ordinal = HsCharacterOrdinal(input.MaterialId);
    if (!front || !HsCharacterOpaqueOrdinalValid(ordinal)) discard;
    const HsMaterialContext ctx = HsCharacterMaterialContext(input, front, gradients, ordinal,
        HsCharacterSurfaceContextDemand(ordinal) | HsCharacterOpacityContextDemand(ordinal) |
        HsContextShadingNormal | HsContextTangent);
    if (HsCharacterEvaluateOpacity(ctx, ordinal) < HsMaterialOpacityCutoff) discard;
    return HsCharacterEvaluateSceneSurface(input, ctx, ordinal);
}

void CharacterShadowPS(SceneOutput input, bool front : SV_IsFrontFace)
{
    const HsSceneGradients gradients = RasterSceneGradients(input);
    const float level_depth = HsShadowLevelDepth(input.Position);
    HsShadowRasterClip(input.Position.xy, input.RasterDrawRecordId);
    const uint2 ordinals = input.MaterialBindings;
    if (front && HsCharacterOpaqueOrdinalValid(ordinals.x))
    {
        const HsMaterialContext ctx = HsCharacterMaterialContext(input, front, gradients, ordinals.x,
            HsCharacterOpacityContextDemand(ordinals.x));
        if (HsCharacterEvaluateOpacity(ctx, ordinals.x) >= HsMaterialOpacityCutoff)
        {
            HsShadowCommit(input.Position.xy, level_depth, input.RasterDrawRecordId);
            return;
        }
    }
    if (!HsCharacterTranslucentOrdinalValid(ordinals.y)) discard;
    const HsMaterialContext ctx = HsCharacterMaterialContext(input, front, gradients, ordinals.y,
        HsCharacterOpacityContextDemand(ordinals.y));
    const float opacity = saturate(HsCharacterEvaluateOpacity(ctx, ordinals.y));
    int2 texel = int2(input.Position.xy);
    if (HsVirtualShadowIsDraw(input.RasterDrawRecordId))
    {
        const HsShadowDrawRecord draw = HsVirtualShadowLoadDraw(input.RasterDrawRecordId);
        const HsShadowPageEntry page = HsShadowPageTable[draw.page_entry];
        if (draw.layer == 1u)
        {
            const int4 window = HsShadowWindow(draw.view);
            const int2 level_texel = HsVirtualShadowLevelTexel(input.Position.xy);
            texel = int2(window.x * 128 + level_texel.x, (window.y + window.z) * 128 - 1 - level_texel.y);
        }
        else
        {
            const uint columns = uint(HsShadowFloat4(HS_VSM_OFFSET_Bank).z);
            const int2 local = texel - int2(page.physical % columns, page.physical / columns) * 132;
            texel = int2(page.x * 128 + local.x - 2, page.y * 128 + 129 - local.y);
        }
    }
    else if (HsLocalShadowIsDraw(input.RasterDrawRecordId))
    {
        const HsLocalShadowDrawRecord draw = HsLocalShadowLoadDraw(input.RasterDrawRecordId);
        texel -= int2(HsLocalShadowFaceTile(draw.page_entry, draw.view).xy);
    }
    else
    {
        const uint cascade = ShadowCascadeIndex();
        const float4 tile = ShadowAtlasScaleOffset[cascade];
        const float2 origin_uv = ShadowViewProjection[cascade]._41_42 * float2(0.5, -0.5) + 0.5;
        const int2 origin = int2(round((origin_uv * tile.xy + tile.zw) * ShadowAtlasTexelSize.z));
        texel = int2(texel.x - origin.x, origin.y - 1 - texel.y);
    }
    // Hash logical texels so camera snaps and physical atlas moves preserve coverage.
    uint hash = asuint(texel.x) * 0x8da6b343u ^ asuint(texel.y) * 0xd8163841u;
    hash = HsLowbias32(hash);
    if (opacity <= float(hash >> 8u) * (1.0 / 16777216.0)) discard;
    HsShadowCommit(input.Position.xy, level_depth, input.RasterDrawRecordId);
}
#endif

GBufferOutput ScenePSImpl(SceneOutput input, bool front, bool environment_opaque)
{
#ifdef HS_TEXTURE_FEEDBACK_SET_PIXEL
    HS_TEXTURE_FEEDBACK_SET_PIXEL(input.Position.xy);
#endif
    // Derivatives must be captured before coverage can diverge this raster
    // quad. Shared visibility paths pass their own explicit gradients.
    const HsSceneGradients gradients = RasterSceneGradients(input);
    // Only authored masked raster evaluates coverage and surface together.
    // Visibility/shadow keep their opacity-only evaluator and resolve stays unclipped.
    bool cover_environment_surface = false;
#ifdef HS_GENERATED_ENVIRONMENT_MATERIAL
    cover_environment_surface = !environment_opaque && (input.Mesh == HS_MESH_TREE_CANOPY || input.Mesh == HS_MESH_GRASS);
#endif
    if (!HsSceneCovered(input, front, environment_opaque, gradients,
                        SceneDrawMaterial, cover_environment_surface))
        discard;
    return HsEvaluateSceneSurface(input, front, environment_opaque, gradients,
                                  SceneDrawMaterial, cover_environment_surface);
}

GBufferOutput ScenePS(SceneOutput input, bool front : SV_IsFrontFace)
{
    return ScenePSImpl(input, front, false);
}

GBufferOutput EnvironmentOpaquePS(SceneOutput input, bool front : SV_IsFrontFace)
{
    return ScenePSImpl(input, front, true);
}

GBufferOutput EnvironmentMaskedPS(SceneOutput input, bool front : SV_IsFrontFace)
{
    return ScenePSImpl(input, front, false);
}

#endif // HS_PROJECT_SCENE_SURFACE_HLSLI
