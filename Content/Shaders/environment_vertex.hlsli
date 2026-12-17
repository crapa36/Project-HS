#ifndef HS_ENVIRONMENT_VERTEX_HLSLI
#define HS_ENVIRONMENT_VERTEX_HLSLI

// The one environment vertex path (grass and bush wind, benders, canopy flex,
// LOD morph, previous position) shared by the scene, visibility, shadow,
// probe and resolve passes. A pass prepares the instance once and differs
// only by the arguments of HsPrepareEnvironmentInstance.
struct HsEnvironmentInstance
{
    InstanceData instance;
    InstanceData previousInstance;
    uint mesh;
    float sineYaw;
    float cosineYaw;
    float previousSineYaw;
    float previousCosineYaw;
    float3 inverseNormalScale;
    float handednessScale;
    float lodThreshold;
    float windFade;
    uint2 skinVertexOffsets;
    uint2 skinVertexStrides;
    bool cachedSkin;
    bool wind;
    bool canopy;
    bool previousStaticInstance;
    bool grassHistory;
    bool previousDynamicGrass;
    bool canopyHistory;
    bool cachedSkinHistory;
    // Cleared by a pass that discards this instance's motion.
    bool previousVertex;
};

struct HsEnvironmentVertex
{
    float3 stableWorld;
    float3 world;
    float3 previousWorld;
    float3 normal;
    float4 tangent;
};

// rest_pose: cached static shadow layers keep the unmorphed, undeformed pose.
// wind_fade: 1 holds wind-deformed vertices at rest (virtual shadow sway radius).
// lod_morph: the draw carries a GPU-selected LOD threshold.
// history: the pass writes motion, so previous-frame terms are evaluated.
HsEnvironmentInstance HsPrepareEnvironmentInstance(InstanceData instance, StaticDrawRef draw,
    uint geometry_flags, uint skin_slot, uint2 skin_vertex_offsets, uint2 skin_vertex_strides,
    bool rest_pose, float wind_fade, bool lod_morph, bool history)
{
    HsEnvironmentInstance e = (HsEnvironmentInstance)0;
    e.instance = instance;
    e.mesh = HS_INSTANCE_MESH_ID(instance.Mesh);
    sincos(instance.Yaw, e.sineYaw, e.cosineYaw);
    const float3 scale_sign = float3(instance.Scale.x < 0.0 ? -1.0 : 1.0,
        instance.Scale.y < 0.0 ? -1.0 : 1.0, instance.Scale.z < 0.0 ? -1.0 : 1.0);
    e.inverseNormalScale = rcp(scale_sign * max(abs(instance.Scale.xyz), 0.0001));
    e.handednessScale = scale_sign.x * scale_sign.y * scale_sign.z;
    e.windFade = wind_fade;
    e.skinVertexOffsets = skin_vertex_offsets;
    e.skinVertexStrides = skin_vertex_strides;
#ifdef HS_TERRAIN_VISIBILITY_RESOLVE
    e.lodThreshold = 1.0;
#else
    e.lodThreshold = lod_morph && !rest_pose ? draw.LodThreshold : 1.0;
    e.cachedSkin = (draw.MeshFlags & HS_DRAW_CACHED_SKIN) != 0u;
    e.cachedSkinHistory = history && (draw.MeshFlags & HS_DRAW_CACHED_SKIN_HISTORY) != 0u;
    e.wind = HsEnvironmentWind(instance.Mesh) && !rest_pose;
    e.canopy = HsCanopyWind(instance.Mesh) && !rest_pose;
#endif
    const bool previous_valid = history && PreviousGrassState.z > 0.5 && SurfaceViewOrigin.w > 0.5;
    const bool previous_static_page = (geometry_flags & (HS_GEOMETRY_STATIC_INSTANCES | HS_GEOMETRY_PREVIOUS_PAGE)) ==
        (HS_GEOMETRY_STATIC_INSTANCES | HS_GEOMETRY_PREVIOUS_PAGE);
    // A retained static lease keeps the same native instance/vertex coordinates.
    e.previousStaticInstance = previous_valid && previous_static_page;
    e.previousDynamicGrass = (geometry_flags & HS_GEOMETRY_PREVIOUS_PAGE) != 0u && (draw.MeshFlags & HS_DRAW_WIND_HISTORY) != 0u;
    e.grassHistory = previous_valid && e.wind && (previous_static_page || e.previousDynamicGrass);
    e.canopyHistory = previous_valid && e.canopy && previous_static_page;
    e.previousVertex = e.grassHistory || e.canopyHistory || e.cachedSkinHistory;
    if (e.cachedSkinHistory || (e.grassHistory && e.previousDynamicGrass))
    {
        e.previousInstance = HsLoadGpuSceneInstance(HsPreviousSceneTables, e.cachedSkinHistory ? skin_slot : draw.InstanceIndex);
        sincos(e.previousInstance.Yaw, e.previousSineYaw, e.previousCosineYaw);
    }
    return e;
}

HsEnvironmentVertex HsEvaluateEnvironmentVertex(SceneInput input, uint vertex_id, HsEnvironmentInstance e)
{
    const InstanceData instance = e.instance;
    float3 local_position = input.Position;
    float3 local_normal = input.Normal;
    float3 local_tangent = input.Tangent.xyz;
    if (e.cachedSkin)
    {
        const uint cached_offset = (e.skinVertexOffsets.x + vertex_id) * e.skinVertexStrides.x;
        local_position = asfloat(SkinCurrentVertices.Load3(cached_offset));
        local_normal = asfloat(SkinCurrentVertices.Load3(cached_offset + 12u));
        local_tangent = asfloat(SkinCurrentVertices.Load3(cached_offset + 24u));
    }
    local_position = HsLodMorph(local_position, e.mesh, input.BoneWeights, e.lodThreshold);
    HsEnvironmentVertex v;
    v.stableWorld = InstanceWorldPositionPrecomputed(instance, local_position, e.sineYaw, e.cosineYaw);
    v.world = v.stableWorld;
    const float grass_height = local_position.y + ((instance.Mesh & HS_ENVIRONMENT_MESH_FLAG) != 0u ? 0.0 : 0.5);
    const float canopy_flex = e.mesh == HS_MESH_TREE_CANOPY
        ? saturate(1.0 - input.BoneWeights.x)
        : saturate((local_position.y - 1.5) * 0.16);
    const bool bush = HsBushWind(instance.Mesh);
    HsGrassDeformation grass_deformation = (HsGrassDeformation)0;
    HsGrassPressSample grass_press = (HsGrassPressSample)0;
    float4 grass_plant = 0.0;
    const float2 blade_axis = HsGrassBladeAxis(local_tangent, instance.Scale.xyz, e.sineYaw, e.cosineYaw);
    if (e.wind)
    {
        grass_plant = HsGrassPlant(input.BoneIndices, v.stableWorld.xz, instance.Position.xyz, instance.Scale.xyz, e.sineYaw, e.cosineYaw);
        grass_press = HsSampleGrassPress(grass_plant.xy, bush);
        grass_deformation = HsDeformGrass(v.stableWorld, grass_plant, grass_height,
            instance.Scale.y, float3(instance.Position.xz, instance.Yaw), blade_axis, CameraTime.w, GrassBenders, GrassBenderCount.x,
            GrassBenderGrid, GrassBenderMasks, grass_press, bush, true);
        v.world = lerp(grass_deformation.position, v.stableWorld, e.windFade);
    }
    else if (e.canopy)
    {
        v.world = HsDeformTreeCanopy(v.stableWorld, canopy_flex, CameraTime.w);
    }

    local_normal *= e.inverseNormalScale;
    local_tangent *= instance.Scale.xyz;
    v.normal = float3(
        local_normal.x * e.cosineYaw + local_normal.z * e.sineYaw,
        local_normal.y,
        -local_normal.x * e.sineYaw + local_normal.z * e.cosineYaw);
    float3 tangent = float3(
        local_tangent.x * e.cosineYaw + local_tangent.z * e.sineYaw,
        local_tangent.y,
        -local_tangent.x * e.sineYaw + local_tangent.z * e.cosineYaw);
    float handedness = input.Tangent.w * e.handednessScale;
    if (e.wind)
    {
        HsGrassDeformFrame(grass_deformation, v.normal, tangent, handedness);
    }
    else
    {
        v.normal = normalize(v.normal);
        tangent = normalize(tangent);
    }
    v.tangent = float4(tangent, handedness);

    v.previousWorld = v.world;
    if (e.previousVertex)
    {
        if (e.grassHistory)
        {
            float3 previous_stable = v.stableWorld;
            float previous_scale = instance.Scale.y;
            if (e.previousDynamicGrass)
            {
                previous_stable = InstanceWorldPositionPrecomputed(e.previousInstance, local_position, e.previousSineYaw, e.previousCosineYaw);
                previous_scale = e.previousInstance.Scale.y;
            }
            grass_press.lean = grass_press.previous_lean;
            v.previousWorld = HsDeformGrass(previous_stable, grass_plant + (previous_stable - v.stableWorld).xzxz, grass_height,
                previous_scale, float3(instance.Position.xz, instance.Yaw), blade_axis, PreviousGrassState.x, PreviousGrassBenders,
                (uint)PreviousGrassState.y, PreviousGrassBenderGrid,
                PreviousGrassBenderMasks, grass_press, bush, false).position;
        }
        else if (e.canopyHistory)
        {
            v.previousWorld = HsDeformTreeCanopy(v.stableWorld, canopy_flex, PreviousGrassState.x);
        }
        if (e.cachedSkinHistory)
        {
            const float3 previous_local = asfloat(
                SkinPreviousVertices.Load3((e.skinVertexOffsets.y + vertex_id) * e.skinVertexStrides.y));
            v.previousWorld = InstanceWorldPositionPrecomputed(e.previousInstance, previous_local, e.previousSineYaw, e.previousCosineYaw);
        }
    }
    return v;
}

#endif
