#ifndef HS_PROJECT_DEFERRED_LIGHTING_HLSLI
#define HS_PROJECT_DEFERRED_LIGHTING_HLSLI

struct FullScreenOutput
{
    float4 Position : SV_Position;
    float2 Uv : TEXCOORD0;
};

FullScreenOutput FullScreenVS(uint vertex_id : SV_VertexID)
{
    static const float2 positions[3] = {
        float2(-1.0, -1.0), float2(-1.0, 3.0), float2(3.0, -1.0)
    };
    FullScreenOutput output;
    output.Position = float4(positions[vertex_id], 0.0, 1.0);
    output.Uv = float2(positions[vertex_id].x * 0.5 + 0.5, 0.5 - positions[vertex_id].y * 0.5);
    return output;
}

float2 HsShadowPlaneGradient(float3 dx, float3 dy)
{
    const float determinant = dx.x * dy.y - dx.y * dy.x;
    const float magnitude = length(dx.xy) * length(dy.xy);
    if (all(isfinite(dx)) && all(isfinite(dy)) && isfinite(determinant) &&
        isfinite(magnitude) && magnitude > 0.0 && abs(determinant) > magnitude * 1e-6)
    {
        const float2 gradient = float2(dx.z * dy.y - dy.z * dx.y,
            dx.x * dy.z - dy.x * dx.z) / determinant;
        if (all(isfinite(gradient))) return gradient;
    }
    return 0.0;
}

float ShadowVisibility(float3 world, float3 world_dx, float3 world_dy)
{
    float cached_visibility;
    const float2 depth_gradient = HsShadowPlaneGradient(
        HsShadowLightPosition(world_dx), HsShadowLightPosition(world_dy));
    if (HsVirtualShadowLookup(world, depth_gradient, cached_visibility)) return cached_visibility;
#ifndef HS_LOCAL_PROBE_CAPTURE
    if (HsShadowMetadata.Load(HS_VSM_OFFSET_Options + 4u) != 0u)
        return 1.0;
#endif
    if (ShadowAtlasTexelSize.x <= 0.0 || ShadowAtlasTexelSize.y <= 0.0 || ShadowAtlasTexelSize.w <= 0.0)
        return 1.0;
    float4 cascade_projections[3] = {float4(0.0, 0.0, 0.0, 0.0), float4(0.0, 0.0, 0.0, 0.0), float4(0.0, 0.0, 0.0, 0.0)};
    float cascade_weights[3] = {0.0, 0.0, 0.0};
    int coarsest = 2;
    // A fully weighted finer cascade makes every coarser filter unobservable.
    [unroll] for (int cascade = 0; cascade < 3; ++cascade)
    {
        float4 projected = mul(float4(world, 1.0), ShadowViewProjection[cascade]);
        if (!(projected.w > 0.0)) continue;
        projected.xyz /= projected.w;
        const float2 uv = projected.xy * float2(0.5, -0.5) + 0.5;
        if (!(all(uv >= 0.0) && all(uv <= 1.0) && projected.z >= 0.0 && projected.z <= 1.0))
            continue;
        const float edge = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
        // Keep NDC and clip W for the receiver-plane derivative below.
        cascade_projections[cascade] = projected;
        cascade_weights[cascade] = smoothstep(0.02, 0.12, edge);
        if (cascade_weights[cascade] == 1.0) { coarsest = cascade; break; }
    }
    float visibility = 1.0;
    // Preserve coarse-to-fine blending and the original edge/far fade.
    [unroll] for (int cascade = 2; cascade >= 0; --cascade)
    {
        if (cascade > coarsest || cascade_weights[cascade] == 0.0) continue;
        const float4 projected = cascade_projections[cascade];
        const float3 sample = float3(projected.xy * float2(0.5, -0.5) + 0.5, projected.z);
        const float4 tile = ShadowAtlasScaleOffset[cascade];
        const float2 atlas_uv = sample.xy * tile.xy + tile.zw;
        const float2 lower = tile.zw + ShadowAtlasTexelSize.xy * 0.5;
        const float2 upper = tile.zw + tile.xy - ShadowAtlasTexelSize.xy * 0.5;
        const float4 projected_dx = mul(float4(world_dx, 0.0), ShadowViewProjection[cascade]);
        const float4 projected_dy = mul(float4(world_dy, 0.0), ShadowViewProjection[cascade]);
        const float3 ndc_dx = (projected_dx.xyz - projected.xyz * projected_dx.w) / projected.w;
        const float3 ndc_dy = (projected_dy.xyz - projected.xyz * projected_dy.w) / projected.w;
        const float3 uv_dx = ndc_dx * float3(0.5, -0.5, 1.0);
        const float3 uv_dy = ndc_dy * float3(0.5, -0.5, 1.0);
        // Receiver slope per atlas UV, hoisted out of the tap loop.
        const float2 gradient = HsShadowPlaneGradient(uv_dx, uv_dy) / tile.xy;
        float filtered = 0.0;
        const uint samples = uint(ShadowAtlasTexelSize.w);
        [loop] for (uint sample_index = 0; sample_index < samples; ++sample_index)
        {
                const float2 sample_uv = clamp(
                    atlas_uv + float2(HsShadowFilterOffsets[sample_index]) * ShadowAtlasTexelSize.xy, lower, upper);
                const float tap_depth = sample.z + dot(gradient, sample_uv - atlas_uv);
                filtered += ShadowMap.SampleCmpLevelZero(ShadowCompare, sample_uv, tap_depth);
        }
        visibility = lerp(visibility, filtered / float(samples), cascade_weights[cascade]);
    }
    return visibility;
}
// Shared lighting for opaque family features and transparent jelly bodies.
float3 VfxLocalLighting(float3 base, float3 normal, float3 world)
{
    HsSurfaceClosure surface=HsMaterialMakeSurfaceClosure(base,normal,1.0,0.0,1.0,1.0);
    surface.normal_is_world=true;
    return HsLightListEvaluate(surface,world,CameraTime.xyz,1.0,HsLightLocalMask,true);
}

float3 VfxLocalLighting(HsSurfaceClosure surface, float3 world)
{
    return HsLightListEvaluate(surface,world,CameraTime.xyz,1.0,HsLightLocalMask,true);
}

float3 JellyLighting(float3 base, float3 normal, float3 world, float roughness, float charge,
    float3 world_dx, float3 world_dy)
{
    const float3 view = normalize(CameraTime.xyz - world);
    float3 light,primary_incident;
    HsPrimaryDirectional(light,primary_incident);
    const float nv = saturate(dot(normal, view));
    const float nl = dot(normal, light);
    const float visibility = lerp(0.42, 1.0, ShadowVisibility(world,world_dx,world_dy));
    const float grazing = 1.0 - nv, grazing2 = grazing * grazing;
    const float fresnel = 0.035 + 0.965 * (grazing2 * grazing2 * grazing);
    const float thickness = nv * sqrt(nv);
    const float internal = thickness * (0.05 + 0.15 * saturate(-nl) + charge * 0.45);
    HsSurfaceClosure surface=HsMaterialMakeSurfaceClosure(base,normal,roughness,0.0,1.0,1.0);
    surface.normal_is_world=true;
    return (base*0.30)+base*internal+lerp(base,float3(0.70,0.85,1.0),0.30)*fresnel*0.32+
        HsLightListEvaluate(surface,world,CameraTime.xyz,visibility,HsLightAllMask,true);
}

struct VfxDecalGpu
{
    float4 PositionRadius;
    float4 AxisAlphaAge;
    float4 ColorHdr;
    float4 Fracture;
    float4 Slab;
    uint4 Metadata;
};
StructuredBuffer<VfxDecalGpu> VfxDecals : register(t19, space3);
Texture2DArray<float4> VfxFractureDecals : register(t20, space3);
Texture2DArray<float> VfxOrganicDecals : register(t21, space3);

struct HsDeferredOutput
{
    float4 Radiance : SV_Target0;
    float4 SubsurfaceDiffuse : SV_Target1;
    float4 EnvironmentSpecular : SV_Target2;
};

HsDeferredOutput DeferredPS(FullScreenOutput input)
{
    HsDeferredOutput output=(HsDeferredOutput)0;
    const HsSurfaceSample surface = HsLoadSurface(input.Uv);
    const bool valid = HsSurfaceValid(surface);
    float3 world = valid ? HsSurfaceWorldPosition(surface) : 0.0;
    float2 packed_normal = valid ? GBufferNormal.Load(int3(surface.pixel, 0)) : float2(0.0, 0.0);
    float3 normal = valid ? HsDecodeSurfaceNormal(packed_normal) : float3(0.0, 1.0, 0.0);
    // Compute derivatives before any divergent surface or material branch.
    const float3 world_dx = ddx_fine(world), world_dy = ddy_fine(world);
    const float3 normal_dx = ddx_fine(normal), normal_dy = ddy_fine(normal);
    const int2 quad = surface.pixel & ~1;
    // Integer halves remain exact in float derivatives without cross-lane wave reads.
    const float4 metadata_facts = float4(surface.metadata & 0xffffu, surface.metadata >> 16u);
    const float4 metadata_dx = ddx_fine(metadata_facts), metadata_dy = ddy_fine(metadata_facts);
    const float validity = valid ? 1.0f : 0.0f;
    const float valid_dx = ddx_fine(validity), valid_dy = ddy_fine(validity);
    const bool coherent = valid && all(quad + 1 < int2(ScreenSize.xy)) &&
        all(metadata_dx == 0.0) && all(metadata_dy == 0.0) && valid_dx == 0.0 && valid_dy == 0.0;
    const float3 arena = float3(0.035, 0.055, 0.085);
    output.Radiance=float4(arena,1.0);
    if (!valid)
    {
        if(ProbeOptions.w>0.0)
        {
            const float3 near_world=HsReconstructSurfaceRelative(input.Uv,1.0)+SurfaceViewOrigin.xyz;
            output.Radiance=float4(EnvironmentSkyRadiance(normalize(near_world-CameraTime.xyz)),1.0);
        }
        return output;
    }
    float4 base = GBufferBase.Load(int3(surface.pixel, 0));
    const float4 material = GBufferMaterial.Load(int3(surface.pixel, 0));
    const uint model = HsSurfaceModel(surface.metadata);
    const uint hero_ordinal=HsCharacterOrdinal(surface.metadata.x);
    if (model == HsSurfaceModelEnvironment || HsCharacterOpaqueOrdinalValid(hero_ordinal))
    {
#ifdef HS_GENERATED_DEFERRED_MATERIALS
        HsSurfaceClosure closure=HsReflectionLoadClosure(uint2(surface.pixel),surface.metadata,base,packed_normal,material);
#else
        HsSurfaceClosure closure = HsMaterialMakeSurfaceClosure(
            base.rgb, normal, material.r, material.g, material.b, 1.0, base.a);
        closure.normal_is_world = true;
        closure=HsApplyDecalSurfaceEmission(closure,uint2(surface.pixel));
#endif
        if(closure.unlit)
        {
            output.Radiance=float4(closure.base_color+closure.emission,1.0);
            return output;
        }
        const float4 ao_sample = LightingOptions.x > 0.0
            ? SceneAmbientOcclusion.Load(int3(surface.pixel, 0)) : float4(1.0, 0.5, 0.5, 0.0);
        closure.ao *= ao_sample.x;
        const float3 bent_normal = ao_sample.w > 0.5
            ? HsDecodeSurfaceNormal(ao_sample.yz * 2.0 - 1.0) : closure.normal;
        const float contact = LightingOptions.y > 0.0 ? SceneContactShadow.Load(int3(surface.pixel, 0)) : 1.0;
        const float3 view = normalize(CameraTime.xyz-world);
        const float n_var = coherent ? min(dot(normal_dx, normal_dx) + dot(normal_dy, normal_dy), 0.18) : 0.0;
        HsConditionDeferredClosure(closure, surface.metadata, saturate(material.a), view, n_var);
        const float effective_contact = lerp(contact, 1.0, HsBsdfThinTransmissionWeight(closure) * 0.55);
        float sun_visibility = 0.0;
        if (effective_contact > 0.0)
        {
            float3 sun_dir, sun_rad;
            const bool has_sun = HsPrimaryDirectional(sun_dir, sun_rad);
            if (has_sun && (HsBsdfThinTransmissionWeight(closure) > 0.0 || dot(closure.normal, sun_dir) > 0.0))
            {
                const bool is_grass = (surface.metadata.y & HsSurfaceFoliageGrass) != 0u;
                float3 shadow_world = world;
                if (is_grass || HsBsdfThinTransmissionWeight(closure) > 0.0)
                {
                    // Cached shadow pages hold standing grass, so a trampled blade starts its ray above that canopy.
                    const float pressed = saturate(3.0 * length(HsSampleGrassPress(world.xz, false).lean));
                    shadow_world += sun_dir * ((is_grass ? 0.045 : 0.0) + 0.5 * pressed / max(sun_dir.y, 0.35));
                }
                const bool use_shadow_gradient = coherent && !is_grass;
                sun_visibility = ShadowVisibility(shadow_world,
                    use_shadow_gradient ? world_dx : 0.0.xxx, use_shadow_gradient ? world_dy : 0.0.xxx) * effective_contact;
            }
        }
        float3 diffuse,specular,ambient_specular,ambient_diffuse;
        EnvironmentLightingComponents(true,closure,world,view,
            HsLightAllMask,sun_visibility,-1.0,
            bent_normal,diffuse,specular,ambient_specular,ambient_diffuse);
        output.Radiance=float4(diffuse+specular+closure.emission,1.0);
        if(closure.sss_weight>0.0) output.SubsurfaceDiffuse=float4(diffuse,1.0);
        output.EnvironmentSpecular=HsDeferredEnvironmentSpecular(ambient_specular);
        return output;
    }
    if (model == HsSurfaceModelJelly)
    {
        output.Radiance=float4(JellyLighting(base.rgb,normal,world,material.r,0.0,
            coherent ? world_dx : 0.0.xxx, coherent ? world_dy : 0.0.xxx),1.0);
        return output;
    }
    const float rim_base = 1.0 - saturate(normal.y);
    float rim = rim_base * rim_base * rim_base;
    float visibility = base.a > 0.0 ? lerp(0.42, 1.0, ShadowVisibility(world,
        coherent ? world_dx : 0.0.xxx, coherent ? world_dy : 0.0.xxx)) : 1.0;
    visibility *= LightingOptions.y > 0.0 ? SceneContactShadow.Load(int3(surface.pixel, 0)) : 1.0;
    const float ambient = LightingOptions.x > 0.0 ? SceneAmbientOcclusion.Load(int3(surface.pixel, 0)).x : 1.0;
    HsSurfaceClosure closure=HsMaterialMakeSurfaceClosure(base.rgb,normal,1.0,0.0,ambient,1.0);
    closure.normal_is_world=true;
    float3 color=(base.rgb*(0.35*ambient))+base.rgb*rim*0.22+
        HsLightListEvaluate(closure,world,CameraTime.xyz,visibility,HsLightAllMask,false);
    output.Radiance=float4(lerp(arena,color,base.a),1.0);
    return output;
}

#endif // HS_PROJECT_DEFERRED_LIGHTING_HLSLI
