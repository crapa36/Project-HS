#ifndef HS_PROJECT_SCENE_GEOMETRY_HLSLI
#define HS_PROJECT_SCENE_GEOMETRY_HLSLI

struct HsSceneGradients
{
    float2 uvDx;
    float2 uvDy;
    float3 worldDx;
    float3 worldDy;
    float3 stableDx;
    float3 stableDy;
};

HsSceneGradients RasterSceneGradients(SceneOutput input)
{
    HsSceneGradients gradients;
    gradients.uvDx = ddx(input.Uv);
    gradients.uvDy = ddy(input.Uv);
    gradients.worldDx = ddx(input.WorldPosition);
    gradients.worldDy = ddy(input.WorldPosition);
    gradients.stableDx = ddx(input.EnvironmentStableWorld);
    gradients.stableDy = ddy(input.EnvironmentStableWorld);
    return gradients;
}

float2 HsSaturateGradient(float2 value, float2 gradient)
{
    return float2((value.x > 0.0 && value.x < 1.0) ? gradient.x : 0.0,
                  (value.y > 0.0 && value.y < 1.0) ? gradient.y : 0.0);
}

static const float HsGroundDetailCellEps = 0.005;

bool HsInGroundDetailCell(float2 local)
{
    return all(local >= -HsGroundDetailCellEps) && all(local <= 1.0 + HsGroundDetailCellEps);
}

HsMaterialContext EnvironmentMaterialContext(SceneOutput input, bool front,
                                             HsSceneGradients gradients,
                                             uint materialWord)
{
    HsMaterialContext ctx = (HsMaterialContext)0;
    ctx.uv = input.Uv;
    ctx.d_uv_dx = gradients.uvDx;
    ctx.d_uv_dy = gradients.uvDy;
#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
    if (input.Mesh == HS_MESH_GROUND_DETAIL && input.AnimationClip == HS_GROUND_DETAIL_SACK_TIED)
    {
        const float2 cell_min = HS_ATLAS_DAISY;
        const float cell_size = HS_ATLAS_CELL;
        const float2 local = (input.Uv - cell_min) / cell_size;
        if (HsInGroundDetailCell(local))
        {
            ctx.uv = cell_min + frac(saturate(local) * 2.0) * cell_size;
            ctx.d_uv_dx = gradients.uvDx * 2.0;
            ctx.d_uv_dy = gradients.uvDy * 2.0;
        }
    }
    if (input.Mesh == HS_MESH_GROUND_DETAIL && input.AnimationClip == HS_GROUND_DETAIL_BIRCH_FIELD)
    {
        const float2 cell_min = HS_ATLAS_LEAF_UNDER;
        const float cell_size = HS_ATLAS_CELL;
        const float2 local = (input.Uv - cell_min) / cell_size;
        if (all(local >= -HsGroundDetailCellEps) && local.x <= 1.0 + HsGroundDetailCellEps && local.y < 0.84)
        {
            ctx.uv = cell_min + float2(frac(saturate(local.x) * 2.0), frac(max(local.y, 0.0) * 3.0 / 0.84) * 0.84) * cell_size;
            ctx.d_uv_dx = gradients.uvDx * float2(2.0, 3.0);
            ctx.d_uv_dy = gradients.uvDy * float2(2.0, 3.0);
        }
    }
#endif
    const float2 card_uv = saturate(input.Uv);
    const float2 card_dx = HsSaturateGradient(input.Uv, gradients.uvDx);
    const float2 card_dy = HsSaturateGradient(input.Uv, gradients.uvDy);
    ctx.actual_world_position = input.WorldPosition;
    ctx.d_actual_world_dx = gradients.worldDx;
    ctx.d_actual_world_dy = gradients.worldDy;
    ctx.stable_world_position = input.EnvironmentStableWorld;
    ctx.d_stable_world_dx = gradients.stableDx;
    ctx.d_stable_world_dy = gradients.stableDy;
    ctx.layer = input.Material;
#ifdef HS_TERRAIN_VISIBILITY_RESOLVE
    const bool foliage = false;
#else
    const bool foliage = input.Mesh == HS_MESH_TREE_CANOPY || input.Mesh == HS_MESH_GRASS;
#endif
    ctx.shading_normal = normalize(foliage && !front ? -input.WorldNormal : input.WorldNormal);
    ctx.tangent = input.WorldTangent;
    ctx.normal = float3(0, 0, 1);
    ctx.eye_distance = length(CameraTime.xyz - input.WorldPosition);
    ctx.mesh = input.Mesh;
    ctx.seed = input.EnvironmentSeed;
    ctx.view_direction = CameraTime.xyz - input.WorldPosition;
    ctx.parameter_base = materialWord >> 1;
    // Legacy sampled-value library calls use neutral values. Authored graphs
    // read their reflected declarations from MaterialParameters.
    ctx.roughness_scale = 1.0;
    ctx.metallic = 0.0;
    ctx.sampled_base_color = input.Color.rgb;
    ctx.sampled_roughness = 1;
    ctx.sampled_alpha = 1;
    ctx.sampled_ao = input.Mesh == HS_MESH_TREE_CANOPY ? input.Color.a : 1.0;
#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
    if (foliage)
    {
        const float4 rect = input.Mesh == HS_MESH_GRASS ? GrassRects[input.Material] : LeafRects[input.Material];
        const float2 scale = rect.zw / 2048.0;
        ctx.uv = rect.xy / 2048.0 + card_uv * scale;
        ctx.d_uv_dx = card_dx * scale;
        ctx.d_uv_dy = card_dy * scale;
        ctx.layer = input.Mesh == HS_MESH_GRASS ? GrassPages[input.Material] : LeafPages[input.Material];
    }
#endif
#ifndef HS_GENERATED_ENVIRONMENT_MATERIAL
    if (input.Mesh == HS_MESH_TREE_TRUNK || input.Mesh == HS_MESH_ROCK)
    {
        EnvMaterial material = EnvOpaque(ctx.uv, ctx.d_uv_dx, ctx.d_uv_dy, ctx.layer,
                                        input.Mesh == HS_MESH_ROCK, ctx.eye_distance);
        ctx.sampled_base_color = material.color;
        ctx.sampled_roughness = material.roughness;
        ctx.sampled_ao = material.ao;
        ctx.normal = material.normal;
    }
    else if (foliage)
    {
        const float3 uv = float3(ctx.uv, ctx.layer);
        const float4 color = input.Mesh == HS_MESH_GRASS
            ? GrassBase.SampleGrad(FoliageClamp, uv, ctx.d_uv_dx, ctx.d_uv_dy)
            : LeafBase.SampleGrad(FoliageClamp, uv, ctx.d_uv_dx, ctx.d_uv_dy);
        ctx.sampled_base_color = color.rgb * (input.Mesh == HS_MESH_GRASS ? input.Color.rgb : float3(1,1,1));
        ctx.sampled_alpha = color.a;
        ctx.normal = EnvDecode(input.Mesh == HS_MESH_GRASS
            ? GrassNormal.SampleGrad(FoliageClamp, uv, ctx.d_uv_dx, ctx.d_uv_dy).rg
            : LeafNormal.SampleGrad(FoliageClamp, uv, ctx.d_uv_dx, ctx.d_uv_dy).rg);
        ctx.sampled_roughness = input.Mesh == HS_MESH_GRASS
            ? GrassRoughness.SampleGrad(FoliageClamp, uv, ctx.d_uv_dx, ctx.d_uv_dy)
            : LeafRoughness.SampleGrad(FoliageClamp, uv, ctx.d_uv_dx, ctx.d_uv_dy);
    }
#endif
#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
    if (input.Mesh == HS_MESH_GRASS)
    {
        const uint entry = input.Material;
        const float blade_t = HsGrassBladeParameter(entry, card_uv.y);
        ctx.sampled_ao = lerp(0.16, 1.0, smoothstep(0.0, 0.8, blade_t));
        ctx.sampled_base_color *= lerp(float3(0.40, 0.50, 0.38), entry == HsGrassPaintedEntry ? float3(1.75, 1.50, 0.95) : float3(3.60, 2.95, 1.50),
            smoothstep(0.15, 1.0, blade_t));
        ctx.sampled_base_color = lerp(ctx.sampled_base_color,
            dot(ctx.sampled_base_color, float3(0.2126, 0.7152, 0.0722)).xxx * float3(1.14, 1.0, 0.66), 0.56);
    }
#endif
    return ctx;
}

HsMaterialContext EnvironmentMaterialContext(SceneOutput input, bool front)
{
    return EnvironmentMaterialContext(input, front, RasterSceneGradients(input),
                                      SceneDrawMaterial);
}

float4 UnpackColor(uint packed)
{
    return float4(
        (packed & 0xff) / 255.0,
        ((packed >> 8) & 0xff) / 255.0,
        ((packed >> 16) & 0xff) / 255.0,
        ((packed >> 24) & 0xff) / 255.0);
}

float3 ShapePlaceholder(float3 position, uint mesh)
{
#ifdef HS_TERRAIN_VISIBILITY_RESOLVE
    if (mesh == HS_MESH_GROUND) position.y *= 0.1;
    else if (mesh == HS_MESH_DIRT_PATCH) position.y *= 0.035;
    return position;
#else
    // Runtime-only primitives: boxes, tapered boxes, wedges, and planes.
    if (mesh == HS_MESH_ENEMY_RANGED) // narrow column
    {
        position.xz *= 0.72;
    }
    else if (mesh == HS_MESH_ENEMY_SUICIDE) // tapered warning shape
    {
        position.xz *= lerp(1.0, 0.28, saturate(position.y + 0.5));
    }
    else if (mesh == HS_MESH_PLAYER_PROJECTILE) // arrow-like wedge
    {
        position.x *= lerp(0.25, 1.0, saturate(0.5 - position.z));
        position.y *= 0.55;
    }
    else if (mesh == HS_MESH_AREA) // ground plane
    {
        position.y *= 0.1;
    }
    else if (mesh == HS_MESH_PICKUP) // tilted marker
    {
        const float sine = 0.70710678;
        const float cosine = 0.70710678;
        position.xy = float2(position.x * cosine - position.y * sine,
                             position.x * sine + position.y * cosine);
    }
    else if (mesh == HS_MESH_GROUND) // test ground
    {
        position.y *= 0.1;
    }
    else if (mesh == HS_MESH_TREE_TRUNK) // faceted tree trunk
    {
        position.xz *= lerp(0.72, 0.42, saturate(position.y + 0.5));
    }
    else if (mesh == HS_MESH_TREE_CANOPY) // faceted tree canopy
    {
        position.y = position.y * 0.72 + 0.55;
        position.xz *= lerp(0.95, 0.58, saturate(position.y));
    }
    else if (mesh == HS_MESH_ROCK) // low-poly rock
    {
        position.y = (position.y + 0.5) * 0.62 - 0.5;
        position.xz *= lerp(0.82, 0.58, saturate(position.y + 0.5));
    }
    else if (mesh == HS_MESH_GRASS) // thin grass blade
    {
        position.x *= 0.08;
        position.z *= 0.8;
        position.y = (position.y + 0.5) * 0.5 - 0.5;
    }
    else if (mesh == HS_MESH_DIRT_PATCH)
    {
        position.y *= 0.035;
    }
    return position;
#endif
}

bool HsTrySampleMeadowGroundHeight(float2 world_xz, out float terrain_y)
{
    terrain_y = 0.0;
#ifdef HS_LOCAL_PROBE_CAPTURE
    return false;
#else
    const uint section_count = asuint(ParticleTerrain.w);
    if (section_count == 0u) return false;
    for (uint index = 0u; index < section_count; ++index)
    {
        const HsTerrainPageSection section = HsTerrainSections[index];
        const float2 delta = world_xz - section.center;
        const float2 local = float2(
            delta.x * section.rotation.x - delta.y * section.rotation.y,
            delta.x * section.rotation.y + delta.y * section.rotation.x);
        if (any(abs(local) > section.span * 0.5)) continue;
        terrain_y = section.heightTransform.x + section.heightTransform.y * MeadowGroundHeight(local);
        return true;
    }
    return false;
#endif
}

float3 InstanceWorldPositionPrecomputed(InstanceData instance, float3 position, float sine_yaw, float cosine_yaw)
{
    const uint mesh = HS_INSTANCE_MESH_ID(instance.Mesh);
    const bool authored = (instance.Mesh & HS_ENVIRONMENT_MESH_FLAG) != 0;
#ifdef HS_TERRAIN_VISIBILITY_RESOLVE
    float3 local = (authored ? position : ShapePlaceholder(position, mesh)) * instance.Scale.xyz;
#else
    float3 local = ((authored || mesh == HS_MESH_TREE_TRUNK || mesh == HS_MESH_TREE_CANOPY || mesh == HS_MESH_GRASS) ? position : ShapePlaceholder(position, mesh)) * instance.Scale.xyz;
#endif
    float3 rotated = float3(
        local.x * cosine_yaw + local.z * sine_yaw,
        local.y,
        -local.x * sine_yaw + local.z * cosine_yaw);
    float3 world = instance.Position.xyz + rotated;
#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
    if (mesh == HS_MESH_GRASS || mesh == HS_MESH_GROUND_DETAIL)
    {
        const uint packed_slope = asuint(instance.Padding);
        if (packed_slope != 0u)
        {
            const float2 surface_slope = float2(
                float(packed_slope & 0xffffu) - 16000.0,
                float(packed_slope >> 16u) - 16000.0) * (1.0 / 8000.0);
            world.y += dot(rotated.xz, surface_slope);
        }
    }
    else if (mesh >= HS_MESH_BOSS_FIVE_MINUTE && mesh <= HS_MESH_BOSS_FINAL)
    {
        float vertex_ground = 0.0;
        float center_ground = 0.0;
        if (HsTrySampleMeadowGroundHeight(world.xz, vertex_ground) &&
            HsTrySampleMeadowGroundHeight(instance.Position.xz, center_ground))
        {
            const float ground_weight = saturate(1.0 - max(0.0, world.y - center_ground) / 1.5);
            world.y += (vertex_ground - center_ground) * ground_weight + 0.02 * ground_weight;
        }
    }
#endif
    return world;
}

#include "environment_vertex.hlsli"

struct HsSceneVertexContext
{
    InstanceData instance;
    StaticDrawRef draw;
    uint skinSlot;
    uint2 skinVertexOffsets;
    uint2 skinVertexStrides;
    bool gpuSceneRefs;
    GeometryDrawRecord geometry;
    bool geometryValid;
    uint rasterRecordId;
    uint2 instanceKey;
    bool restPose;
    // Virtual shadow level-0 sway fades to the cached rest pose at the sway radius.
    float windFade;
};

SceneOutput EvaluateSceneVertexWithMaterialBindings(SceneInput input, HsSceneVertexContext context,
    uint vertex_id, uint2 material_bindings, bool evaluate_history)
{
    const InstanceData instance = context.instance;
    const StaticDrawRef draw = context.draw;
    const uint mesh = HS_INSTANCE_MESH_ID(instance.Mesh);
#ifdef HS_TERRAIN_VISIBILITY_RESOLVE
    const uint environment_seed = asuint(instance.Padding);
#else
    const uint environment_seed = (mesh == HS_MESH_GROUND || mesh == HS_MESH_DIRT_PATCH || mesh == HS_MESH_MEADOW_SURFACE) ? asuint(instance.Padding) : EnvCell(floor(instance.Position.xz * 16), 71);
#endif
#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
    uint environment_entry;
    EnvironmentVertex(input, instance, vertex_id, environment_seed, environment_entry);
#endif
    // Static shadow layers cache the rest pose; their pages redraw at unrelated times.
    const HsEnvironmentInstance environment_instance = HsPrepareEnvironmentInstance(instance, draw,
        context.geometryValid ? context.geometry.Flags : 0u, context.skinSlot, context.skinVertexOffsets, context.skinVertexStrides,
        context.restPose, context.windFade, context.gpuSceneRefs, evaluate_history);
    const HsEnvironmentVertex vertex = HsEvaluateEnvironmentVertex(input, vertex_id, environment_instance);
    const bool previous_instance_basis = environment_instance.previousStaticInstance || environment_instance.previousVertex;

    SceneOutput output;
    output.Position = mul(float4(vertex.world, 1.0), ViewProjection);
    output.WorldNormal = vertex.normal;
    output.WorldPosition = vertex.world;
    output.PreviousUnjitteredClipPosition = evaluate_history
        ? mul(float4(vertex.previousWorld, 1.0), previous_instance_basis
            ? PreviousInstanceUnjitteredViewProjection : PreviousUnjitteredViewProjection)
        : 0.0;
    output.Color = UnpackColor(instance.Color);
#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
    // Rigid canopy vertices carry baked sky occlusion in the unused blend weights.
    if (mesh == HS_MESH_TREE_CANOPY && (instance.Mesh & HS_ENVIRONMENT_MESH_FLAG) != 0u)
        output.Color.a = 1.0 - input.BoneWeights.x;
#endif
    output.Mesh = mesh;
    output.Uv = input.Uv;
    output.WorldTangent = vertex.tangent;
    output.OpticalComponentId = input.OpticalComponentId;
    output.MaterialBindings = material_bindings;
#ifdef HS_TERRAIN_VISIBILITY_RESOLVE
    output.Material = input.Material;
#else
    output.Material = (mesh == HS_MESH_TREE_CANOPY || mesh == HS_MESH_GRASS) ? environment_entry : input.Material;
#endif
    const bool environment = mesh == HS_MESH_GROUND || mesh == HS_MESH_DIRT_PATCH || ((mesh >= HS_MESH_TREE_TRUNK && mesh <= HS_MESH_GRASS) || mesh == HS_MESH_GROUND_DETAIL || mesh == HS_MESH_MEADOW_SURFACE);
    const uint model = environment ? HsSurfaceModelEnvironment :
        (mesh >= HS_MESH_MONSTER_MELEE && mesh <= HS_MESH_MONSTER_SUICIDE ? HsSurfaceModelJelly : HsSurfaceModelCel);
    const uint foliage = HsFoliageLeafSurface(mesh, HS_INSTANCE_MESH_VARIANT(instance.Mesh))
        ? HsSurfaceFoliageLeaf : (mesh == HS_MESH_GRASS ? HsSurfaceFoliageGrass : 0u);
    output.SurfaceFlags = HsPackSurfaceFlags(model, foliage, mesh == HS_MESH_ARCHER ? 1u : 0u);
    output.MaterialId = (mesh == HS_MESH_GROUND || mesh == HS_MESH_DIRT_PATCH) ? HS_ENVIRONMENT_MATERIAL_ID_BASE + HS_RENDER_TERRAIN_MATERIAL_ORDINAL : HS_MESH_MATERIAL_ID_BASE + mesh;
    output.HistoryConfidence = environment_instance.previousVertex ? 1.0 : 0.0;
    if (context.geometryValid)
    {
        // Material binding identity is separate from a foliage atlas entry or
        // a character's vertex submaterial index.
        if ((context.geometry.Flags & HS_GEOMETRY_BUILTIN) == 0u)
            output.MaterialId = HsCharacterOpaqueOrdinalValid(output.MaterialBindings.x)
                ? HsCharacterMaterialIdBase + output.MaterialBindings.x
                : environment ? HS_ENVIRONMENT_MATERIAL_ID_BASE + HsEnvironmentMaterialOrdinal(context.geometry.PageSlot / HsEnvironmentGeometryLodCount)
                : HS_CHARACTER_MATERIAL_ID_BASE + (context.geometry.PageSlot << 16u) + input.Material;
        if ((context.geometry.Flags & HS_GEOMETRY_EXPLICIT_MATERIAL_BINDING) != 0u)
            output.MaterialId = context.geometry.Lod;
        if (environment && !environment_instance.wind && !environment_instance.canopy && environment_instance.previousStaticInstance)
            output.HistoryConfidence = 1.0;
    }
    // GPU selection invalidates history for new instances and skinned LOD swaps;
    // static LOD and cluster swaps keep it under the variance clip.
    if ((draw.MeshFlags & HS_DRAW_HISTORY_INVALID) != 0u)
        output.HistoryConfidence = 0.0;
    if (context.gpuSceneRefs && context.geometryValid && (context.geometry.Flags & HS_GEOMETRY_STATIC_INSTANCES) != 0u &&
        HsHlodHistoryFlags(draw.InstanceIndex, draw.InstanceGeneration) != 0u)
        output.HistoryConfidence = 0.0;
    output.RasterDrawRecordId = context.rasterRecordId;
    output.InstanceKey = context.instanceKey;
    output.EnvironmentSeed = environment_seed;
    output.EnvironmentStableWorld = vertex.stableWorld;
    output.AnimationClip = HS_INSTANCE_MESH_VARIANT(instance.Mesh);
    output.AnimationProgress = saturate(instance.Padding);
    output.ShadowClipDistance = 1.0;
    output.Charge = mesh == HS_MESH_MONSTER_SUICIDE && HS_INSTANCE_MESH_VARIANT(instance.Mesh) == HS_CHARACTER_CLIP_DRAW
        ? saturate(instance.Padding) : 0.0;
    return output;
}

SceneOutput EvaluateSceneVertex(SceneInput input, HsSceneVertexContext context,
                                uint vertex_id, bool evaluate_history = true)
{
    const uint2 bindings = context.geometryValid
        ? HsMeshMaterialOrdinals(context.geometry.MaterialBindingSet, input.Material)
        : HsCharacterInvalidOrdinal.xx;
    return EvaluateSceneVertexWithMaterialBindings(input, context, vertex_id, bindings, evaluate_history);
}

HsSceneVertexContext HsSceneRefVertexContext(uint visible_ref)
{
    HsSceneVertexContext context = (HsSceneVertexContext)0;
    context.skinSlot = 0xffffffffu;
    context.rasterRecordId = 0xffffffffu;
    context.gpuSceneRefs = true;
    context.draw = StaticSceneDraws[visible_ref];
    context.instance = HsLoadGpuSceneInstance(context.draw.InstanceIndex);
    context.instanceKey = uint2(context.draw.InstanceIndex + 1u, context.draw.InstanceGeneration);
    if ((context.draw.MeshFlags & HS_DRAW_CACHED_SKIN) != 0u)
    {
        const uint4 skin = HsLoadGpuSceneSkin(context.draw.InstanceIndex, context.skinVertexStrides);
        context.skinSlot = skin.x;
        context.skinVertexOffsets = skin.zw;
    }
    context.instance.Mesh |= context.draw.MeshFlags;
    const uint resolved_mesh = HS_INSTANCE_MESH_ID(context.instance.Mesh);
    if (resolved_mesh >= HS_MESH_MONSTER_MELEE && resolved_mesh <= HS_MESH_BOSS_FINAL)
        context.instance.Padding = context.draw.LodThreshold;
    return context;
}

SceneOutput EvaluateSceneVertex(SceneInput input, uint instance_id, uint vertex_id,
                                bool gpu_scene_refs, bool evaluate_history, uint shadow_pass)
{
    HsSceneVertexContext context;
    if (gpu_scene_refs)
    {
        context = HsSceneRefVertexContext(instance_id);
    }
    else
    {
        context = (HsSceneVertexContext)0;
        context.skinSlot = 0xffffffffu;
        context.rasterRecordId = 0xffffffffu;
        context.instanceKey = uint2(instance_id + 1u, 0u);
        context.instance = Instances[instance_id];
    }
    if (HsShadowIsDraw(PassValue))
    {
        const HsShadowDrawRecord shadow = HsShadowLoadDraw(shadow_pass);
        context.geometry = LoadGeometryDrawRecord(shadow.geometry_record);
        context.geometryValid = true;
        context.rasterRecordId = shadow_pass;
        // Layer 0 is the cached static bank for both virtual and local shadows.
        context.restPose = shadow.layer == 0u;
        if (HsVirtualShadowIsDraw(PassValue) && !context.restPose)
        {
            const float4 sway = HsShadowFloat4(HS_VSM_OFFSET_Sway);
            const float radius = HS_INSTANCE_MESH_ID(context.instance.Mesh) == HS_MESH_GRASS ? sway.w : sway.z;
            context.windFade = smoothstep(0.7 * radius, radius, distance(context.instance.Position.xz, sway.xy));
        }
    }
    else if (PassValue >= 4u)
    {
        context.geometry = LoadGeometryDrawRecord(PassValue >> 2u);
        context.geometryValid = true;
        context.rasterRecordId = context.geometry.Reserved2 + instance_id -
            context.geometry.VisibleBase;
    }
    return EvaluateSceneVertex(input, context, vertex_id,
        evaluate_history && !HsShadowIsDraw(PassValue));
}

SceneOutput SceneVS(SceneInput input, uint instance_id : SV_InstanceID, uint vertex_id : SV_VertexID)
{
    return EvaluateSceneVertex(input, GeometryVisibleInstance(instance_id), vertex_id,
                               (SceneDrawMaterial & 1u) != 0, true, GeometryShadowPass(instance_id));
}

SceneOutput SceneCurrentVS(SceneInput input, uint instance_id : SV_InstanceID, uint vertex_id : SV_VertexID)
{
    // Coverage/peeling consume current geometry; motion consumers use SceneVS.
    return EvaluateSceneVertex(input, GeometryVisibleInstance(instance_id), vertex_id,
                               (SceneDrawMaterial & 1u) != 0, false, GeometryShadowPass(instance_id));
}

uint ShadowCascadeIndex()
{
    // Record IDs start at 1; legacy procedural draws retain cascades 0..2.
    return PassValue >= 4u ? (PassValue & 3u) - 1u : PassValue;
}

float3 HsShadowWorldPosition(SceneOutput output)
{
    if (output.Mesh == HS_MESH_GRASS)
    {
        const float edge = output.Uv.x - HsGrassBladeCenterU(output.Material);
        const float tangent_len_sq = dot(output.WorldTangent.xyz, output.WorldTangent.xyz);
        if (abs(edge) > 1e-4 && tangent_len_sq > 1e-6)
            return output.WorldPosition + output.WorldTangent.xyz * ((edge > 0.0 ? 1.0 : -1.0) * 0.006 * rsqrt(tangent_len_sq));
    }
    return output.WorldPosition;
}

SceneOutput ShadowVS(SceneInput input, uint instance_id : SV_InstanceID, uint vertex_id : SV_VertexID)
{
    // Shadows consume current coverage only; previous deformation is for motion vectors.
    SceneOutput output = EvaluateSceneVertex(input, GeometryVisibleInstance(instance_id), vertex_id,
        (SceneDrawMaterial & 1u) != 0, false, GeometryShadowPass(instance_id));
    const float3 shadow_world = HsShadowWorldPosition(output);
    if (HsShadowIsDraw(PassValue))
        output.Position = HsShadowProject(shadow_world, output.RasterDrawRecordId, output.ShadowClipDistance);
    else
        output.Position = mul(float4(shadow_world, 1.0), ShadowViewProjection[ShadowCascadeIndex()]);
    return output;
}
void EnvironmentShadowPS(SceneOutput input, bool masked, bool front)
{
    const float slope_depth = HsShadowLevelDepth(input.Position);
    const float level_depth = input.Mesh == HS_MESH_GRASS ? saturate(input.Position.z) : slope_depth;
    if(input.MaterialBindings.y == HS_MATERIAL_PROGRAM_WATER) discard;
    HsShadowRasterClip(input.Position.xy, input.RasterDrawRecordId);
    const HsMaterialContext material_context = EnvironmentMaterialContext(input, front);
    if (masked) clip(HsMaterialEvaluateOpacity(material_context) - HsMaterialOpacityCutoff);
    HsShadowCommit(input.Position.xy, level_depth, input.RasterDrawRecordId);
}

void ShadowPS(SceneOutput input, bool front : SV_IsFrontFace)
{
    const float slope_depth = HsShadowLevelDepth(input.Position);
    const float level_depth = input.Mesh == HS_MESH_GRASS ? saturate(input.Position.z) : slope_depth;
    if(input.MaterialBindings.y == HS_MATERIAL_PROGRAM_WATER) discard;
    HsShadowRasterClip(input.Position.xy, input.RasterDrawRecordId);
    const HsMaterialContext material_context = EnvironmentMaterialContext(input, front);
    if (input.Mesh == HS_MESH_TREE_CANOPY || input.Mesh == HS_MESH_GRASS)
        clip(HsMaterialEvaluateOpacity(material_context) - HsMaterialOpacityCutoff);
    else if (!front) discard;
    HsShadowCommit(input.Position.xy, level_depth, input.RasterDrawRecordId);
}

void EnvironmentOpaqueShadowPS(SceneOutput input, bool front : SV_IsFrontFace)
{
    EnvironmentShadowPS(input, false, front);
}

void EnvironmentMaskedShadowPS(SceneOutput input, bool front : SV_IsFrontFace)
{
    EnvironmentShadowPS(input, true, front);
}

#endif // HS_PROJECT_SCENE_GEOMETRY_HLSLI
