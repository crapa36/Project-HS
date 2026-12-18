#include "project_hs.hlsl"
#include "geometry.hlsli"
#include "triangle_sample.hlsli"

// Visibility resources use their own table so the raster and resolve passes
// can share the scene root signature without disturbing the existing GBuffer.
ByteAddressBuffer HsRasterRecords : register(t0, space7);
StructuredBuffer<uint4> HsRasterRanges : register(t1, space7);
ByteAddressBuffer HsStaticScene : register(t2, space7);
ByteAddressBuffer HsDynamicScene : register(t3, space7);
StructuredBuffer<StaticDrawRef> HsStaticVisibleRefs : register(t4, space7);
StructuredBuffer<StaticDrawRef> HsDynamicVisibleRefs : register(t5, space7);
StructuredBuffer<StaticDrawRef> HsStaticRetestRefs : register(t6, space7);
StructuredBuffer<StaticDrawRef> HsStaticInputRefs : register(t7, space7);
StructuredBuffer<StaticDrawRef> HsDynamicInputRefs : register(t8, space7);
Texture2D<uint2> HsVisibility : register(t9, space7);
Texture2D<uint> HsFrontFace : register(t10, space7);
ByteAddressBuffer HsClassifiedPixels : register(t11, space7);
ByteAddressBuffer HsVariantCounts : register(t12, space7);
StructuredBuffer<StaticDrawRef> HsClusterRefs : register(t13, space7);

RWByteAddressBuffer HsRasterRecordsWrite : register(u0, space7);
RWTexture2D<float4> HsSurfaceBaseWrite : register(u1, space7);
RWTexture2D<float2> HsSurfaceNormalWrite : register(u2, space7);
RWTexture2D<uint> HsSurfaceMetaWrite : register(u3, space7);
RWTexture2D<float4> HsSurfaceMaterialWrite : register(u4, space7);
RWTexture2D<float2> HsSurfaceMotionWrite : register(u5, space7);
RWTexture2D<float2> HsSurfaceHistoryWrite : register(u6, space7);
RWTexture2D<uint2> HsVisibilityWrite : register(u7, space7);
RWTexture2D<uint> HsFrontFaceWrite : register(u8, space7);
RWByteAddressBuffer HsClassifiedPixelsWrite : register(u9, space7);
RWByteAddressBuffer HsVariantCountsWrite : register(u10, space7);
RWByteAddressBuffer HsDispatchArgsWrite : register(u11, space7);
RWTexture2D<uint4> HsSurfaceSidecar0Write : register(u12, space7);
RWTexture2D<uint4> HsSurfaceSidecar1Write : register(u13, space7);

#include "visibility_records.hlsli"

StaticDrawRef HsLoadRasterRef(uint source, uint index)
{
    StaticDrawRef draw = (StaticDrawRef)0;
    if (source == 1u)
        draw = HsStaticVisibleRefs[index];
    else if (source == 2u)
        draw = HsDynamicVisibleRefs[index];
    else if (source == 3u)
        draw = HsStaticRetestRefs[index];
    else if (source == 4u)
        draw = HsStaticInputRefs[index];
    else if (source == 5u)
        draw = HsDynamicInputRefs[index];
    else if (source == 6u)
        draw = HsClusterRefs[index];
    return draw;
}

bool HsRasterSourceIsStatic(uint source)
{
    return source == 1u || source == 3u || source == 4u || source == 6u;
}

HsRasterRange HsLoadRasterRange(uint rangeIndex)
{
    const uint4 words = HsRasterRanges[rangeIndex];
    HsRasterRange range;
    range.geometryRecordId = words.x;
    range.rasterBase = words.y;
    range.instanceCapacity = words.z;
    range.materialWord = words.w;
    return range;
}

uint HsRasterRefIndex(GeometryDrawRecord geometry, uint local)
{
    // Every ref SRV is rooted at the beginning of its complete source array;
    // Geometry.VisibleBase selects the draw's span within that array.
    return geometry.VisibleBase + local;
}

uint HsRasterVariantForGeometry(GeometryDrawRecord geometry)
{
    // Geometry families keep their page ordinals; authored terrain uses variant 15.
    if ((geometry.Flags & HS_GEOMETRY_BUILTIN) != 0u && geometry.MeshId == HS_MESH_GROUND) return 15u;
    if ((geometry.Flags & HS_GEOMETRY_EXPLICIT_MATERIAL_BINDING) != 0u) return 1u + (geometry.Lod & 0xffffu);
    return (geometry.PageSlot < HsEnvironmentGeometryPageCount && (geometry.Flags & HS_GEOMETRY_BUILTIN) == 0u)
        ? 1u + HsEnvironmentMaterialOrdinal(geometry.PageSlot / HsEnvironmentGeometryLodCount) : 0u;
}

[numthreads(64, 1, 1)]
void BuildRasterRecordsCS(uint3 groupId : SV_GroupID, uint lane : SV_GroupIndex)
{
    const HsRasterRange range = HsLoadRasterRange(PassValue);
    const GeometryDrawRecord geometry =
        LoadGeometryDrawRecord(range.geometryRecordId);
    const uint local = HsVisibilityGroupOrdinal(groupId) * 64u + lane;
    if (local >= geometry.InstanceCount || local >= range.instanceCapacity)
        return;
    uint rasterRecordBytes;
    HsRasterRecordsWrite.GetDimensions(rasterRecordBytes);
    if (range.rasterBase > rasterRecordBytes / 32u ||
        local >= rasterRecordBytes / 32u - range.rasterBase)
        return;

    const uint source = geometry.Reserved1;
    if (source < 1u || source > 6u)
        return;
    const uint visibleRefIndex = HsRasterRefIndex(geometry, local);
    const StaticDrawRef draw = HsLoadRasterRef(source, visibleRefIndex);
    HsRasterRecord record;
    record.geometryRecordId = range.geometryRecordId;
    record.visibleRefIndex = visibleRefIndex;
    record.refSource = source;
    record.materialWord = range.materialWord;
    record.instanceIndex = draw.InstanceIndex;
    record.instanceGeneration = draw.InstanceGeneration;
    record.pageGeneration = geometry.GeometryGeneration;
    const bool primitiveMaterial = (geometry.Flags & HS_GEOMETRY_BUILTIN) == 0u &&
                                   geometry.MaterialBindingSet != 0u;
    record.flags = HsRasterVariantForGeometry(geometry) |
        (primitiveMaterial ? HsRasterPrimitiveMaterial : 0u);
    HsStoreRasterRecord(HsRasterRecordsWrite,
                        range.rasterBase + local, record);
}

[numthreads(8, 8, 1)]
void ClearVisibilityCS(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID,
                      uint groupIndex : SV_GroupIndex)
{
    const uint2 pixel = groupId.xy * 8u + groupThreadId.xy;
    const uint width = (uint)ScreenSize.x;
    const uint height = (uint)ScreenSize.y;
    if (groupId.x == 0u && groupId.y == 0u && groupIndex == 0u)
    {
        [unroll]
        for (uint index = 0u; index < HsVisibilityCursorBase +
                                      HsVisibilityVariantCount; ++index)
            HsVariantCountsWrite.Store(index * 4u, 0u);
    }
    if (pixel.x >= width || pixel.y >= height)
        return;

    HsVisibilityWrite[pixel] = uint2(HsVisibilityInvalid, HsVisibilityInvalid);
    HsFrontFaceWrite[pixel] = 0u;
    // Surface planes: ClassifyScatterCS clears uncovered pixels and
    // Material.Resolve writes (or clears, on rejection) every classified one.
}

void HsClearSurfacePixel(uint2 pixel)
{
    HsSurfaceBaseWrite[pixel] = 0.0;
    HsSurfaceNormalWrite[pixel] = 0.0;
    HsSurfaceMetaWrite[pixel] = 0u;
    HsSurfaceMaterialWrite[pixel] = 0.0;
    HsSurfaceMotionWrite[pixel] = 0.0;
    HsSurfaceHistoryWrite[pixel] = 0.0;
    if (MaterialSidecarInfo.z > 0u)
        HsSurfaceSidecar0Write[pixel] = 0u;
    if (MaterialSidecarInfo.z > 1u)
        HsSurfaceSidecar1Write[pixel] = 0u;
}

struct HsVisibilityOutput
{
    uint2 visibility : SV_Target0;
    uint frontFace : SV_Target1;
};

HsVisibilityOutput HsVisibilityPSImpl(SceneOutput input, bool front, uint primitiveId)
{
    HsVisibilityOutput output = (HsVisibilityOutput)0;
    const uint rasterId = input.RasterDrawRecordId;
    if (!HsRasterIdValid(rasterId) || rasterId == 0u || PassValue < 4u)
        clip(-1.0);
    const HsSceneGradients gradients = RasterSceneGradients(input);
#ifdef HS_GENERATED_CHARACTER_MATERIAL
    if (!HsCharacterSceneCovered(input, front, gradients))
#else
    if (!HsSceneCovered(input, front, false, gradients, SceneDrawMaterial))
#endif
        clip(-1.0);
    output.visibility = uint2(rasterId, primitiveId);
    output.frontFace = front ? 1u : 0u;
    return output;
}

struct HsVisibilityRasterOutput
{
    float4 Position : SV_Position;
    nointerpolation uint RasterDrawRecordId : TEXCOORD16;
};

struct HsMaskedVisibilityOutput
{
    float4 Position : SV_Position;
    float3 WorldPosition : TEXCOORD0;
    float4 Color : COLOR0;
    nointerpolation uint Mesh : TEXCOORD1;
    float2 Uv : TEXCOORD2;
    nointerpolation uint Material : TEXCOORD4;
    nointerpolation uint EnvironmentSeed : TEXCOORD6;
    float3 EnvironmentStableWorld : TEXCOORD9;
    nointerpolation uint AnimationClip : TEXCOORD10;
    nointerpolation uint RasterDrawRecordId : TEXCOORD16;
};

HsVisibilityRasterOutput HsVisibilityRaster(SceneOutput scene)
{
    HsVisibilityRasterOutput output;
    output.Position = scene.Position;
    output.RasterDrawRecordId = scene.RasterDrawRecordId;
    return output;
}

HsMaskedVisibilityOutput HsMaskedVisibility(SceneOutput scene)
{
    HsMaskedVisibilityOutput output;
    output.Position = scene.Position;
    output.WorldPosition = scene.WorldPosition;
    output.Color = scene.Color;
    output.Mesh = scene.Mesh;
    output.Uv = scene.Uv;
    output.Material = scene.Material;
    output.EnvironmentSeed = scene.EnvironmentSeed;
    output.EnvironmentStableWorld = scene.EnvironmentStableWorld;
    output.AnimationClip = scene.AnimationClip;
    output.RasterDrawRecordId = scene.RasterDrawRecordId;
    return output;
}

void HsAssignMeshVertex(inout HsVisibilityRasterOutput vertex, SceneOutput value)
{
    vertex = HsVisibilityRaster(value);
}

void HsAssignMeshVertex(inout HsMaskedVisibilityOutput vertex, SceneOutput value)
{
    vertex = HsMaskedVisibility(value);
}

HsVisibilityRasterOutput VisibilityRasterVS(SceneInput input, uint instance_id : SV_InstanceID,
                                            uint vertex_id : SV_VertexID)
{
    return HsVisibilityRaster(SceneCurrentVS(input, instance_id, vertex_id));
}

HsVisibilityRasterOutput ClusterVisibilityRasterVS(uint vertex_id : SV_VertexID,
                                                   uint instance_id : SV_InstanceID)
{
    return HsVisibilityRaster(EvaluateClusterVertex(vertex_id, instance_id, false));
}

[outputtopology("triangle")]
[numthreads(64, 1, 1)]
void VisibilityRasterMS(uint3 group_id : SV_GroupID, uint thread_id : SV_GroupIndex,
                        out vertices HsVisibilityRasterOutput vertices[64],
                        out indices uint3 triangles[124],
                        out primitives GeometryPrimitive primitives[124])
{
    EmitGeometryMesh(group_id, thread_id, false, false, vertices, triangles, primitives);
}

HsMaskedVisibilityOutput MaskedVisibilityVS(SceneInput input, uint instance_id : SV_InstanceID,
                                            uint vertex_id : SV_VertexID)
{
    return HsMaskedVisibility(SceneCurrentVS(input, instance_id, vertex_id));
}

HsMaskedVisibilityOutput ClusterMaskedVisibilityVS(uint vertex_id : SV_VertexID,
                                                   uint instance_id : SV_InstanceID)
{
    return HsMaskedVisibility(EvaluateClusterVertex(vertex_id, instance_id, false));
}

[outputtopology("triangle")]
[numthreads(64, 1, 1)]
void MaskedVisibilityMS(uint3 group_id : SV_GroupID, uint thread_id : SV_GroupIndex,
                        out vertices HsMaskedVisibilityOutput vertices[64],
                        out indices uint3 triangles[124],
                        out primitives GeometryPrimitive primitives[124])
{
    EmitGeometryMesh(group_id, thread_id, false, false, vertices, triangles, primitives);
}

[earlydepthstencil]
HsVisibilityOutput OpaqueVisibilityPS(HsVisibilityRasterOutput input, bool front : SV_IsFrontFace,
                                      uint primitiveId : SV_PrimitiveID)
{
    HsVisibilityOutput output;
    output.visibility = uint2(input.RasterDrawRecordId, primitiveId);
    output.frontFace = front ? 1u : 0u;
    return output;
}

HsVisibilityOutput VisibilityPS(SceneOutput input, bool front : SV_IsFrontFace,
                                uint primitiveId : SV_PrimitiveID)
{
    return HsVisibilityPSImpl(input, front, primitiveId);
}

HsVisibilityOutput HsMaskedVisibilityPSImpl(HsMaskedVisibilityOutput raster, bool front,
                                            uint primitiveId)
{
    SceneOutput input = (SceneOutput)0;
    input.Position = raster.Position;
    input.WorldPosition = raster.WorldPosition;
    input.WorldNormal = float3(0.0, 1.0, 0.0);
    input.WorldTangent = float4(1.0, 0.0, 0.0, 1.0);
    input.Color = raster.Color;
    input.Mesh = raster.Mesh;
    input.Uv = raster.Uv;
    input.Material = raster.Material;
    input.EnvironmentSeed = raster.EnvironmentSeed;
    input.EnvironmentStableWorld = raster.EnvironmentStableWorld;
    input.AnimationClip = raster.AnimationClip;
    input.MaterialBindings = HsCharacterInvalidOrdinal.xx;
    if (!HsSceneCovered(input, front, false, RasterSceneGradients(input), SceneDrawMaterial))
        clip(-1.0);
    HsVisibilityOutput output;
    output.visibility = uint2(raster.RasterDrawRecordId, primitiveId);
    output.frontFace = front ? 1u : 0u;
    return output;
}

HsVisibilityOutput EnvironmentMaskedVisibilityPS(
    HsMaskedVisibilityOutput input, bool front : SV_IsFrontFace,
    uint primitiveId : SV_PrimitiveID)
{
    return HsMaskedVisibilityPSImpl(input, front, primitiveId);
}

HsVisibilityOutput CutoutVisibilityPS(
    HsMaskedVisibilityOutput input, bool front : SV_IsFrontFace,
    uint primitiveId : SV_PrimitiveID)
{
    return HsMaskedVisibilityPSImpl(input, front, primitiveId);
}

#ifdef HS_GENERATED_CHARACTER_MATERIAL
HsVisibilityOutput CharacterVisibilityPS(SceneOutput input, bool front : SV_IsFrontFace,
    uint primitiveId : SV_PrimitiveID)
{
    return HsVisibilityPSImpl(input, front, primitiveId);
}
#endif

#include "visibility_classification.hlsli"

static const uint HsResolveUv = 1u;
static const uint HsResolveColor = 2u;
static const uint HsResolveWorld = 4u;
static const uint HsResolveStable = 8u;
static const uint HsResolveWorldGradients = 16u;
static const uint HsResolveStableGradients = 32u;

uint HsResolveVaryingDemand(uint variant, uint mesh)
{
#if defined(HS_GENERATED_CHARACTER_MATERIAL) || defined(HS_GENERATED_ENVIRONMENT_MATERIAL)
#ifdef HS_GENERATED_CHARACTER_MATERIAL
    const uint mask = HsCharacterSurfaceContextDemand(variant - HsCharacterVisibilityVariantBegin) |
        HsContextShadingNormal | HsContextTangent;
    const uint sampled = HsContextSampledBaseColor | HsContextSampledRoughness |
        HsContextSampledAlpha | HsContextSampledAo | HsContextSampledMetallic |
        HsContextSampledEmission | HsContextShadingNormal;
#else
    const uint mask = HsEnvironmentSurfaceContextDemand();
    const uint sampled = 0u;
#endif
    uint demand = 0u;
    if ((mask & (HsContextUv | HsContextDUvDx | HsContextDUvDy | sampled)) != 0u)
        demand |= HsResolveUv;
    if ((mask & (HsContextActualWorldPosition | HsContextEyeDistance | HsContextViewDirection)) != 0u)
        demand |= HsResolveWorld;
    if ((mask & (HsContextDActualWorldDx | HsContextDActualWorldDy)) != 0u)
        demand |= HsResolveWorldGradients;
#ifdef HS_GENERATED_CHARACTER_MATERIAL
    // Character stable coordinates use the same deformed world basis.
    if ((mask & HsContextStableWorldPosition) != 0u)
        demand |= HsResolveWorld;
    if ((mask & (HsContextDStableWorldDx | HsContextDStableWorldDy)) != 0u)
        demand |= HsResolveWorldGradients;
#else
    if ((mask & HsContextSampledBaseColor) != 0u || (mesh == HS_MESH_TREE_CANOPY && (mask & HsContextSampledAo) != 0u))
        demand |= HsResolveColor;
    if ((mask & HsContextStableWorldPosition) != 0u)
        demand |= HsResolveStable;
    if ((mask & (HsContextDStableWorldDx | HsContextDStableWorldDy)) != 0u)
        demand |= HsResolveStableGradients;
    // Post-graph surface blocks read world position outside the authored graph.
    if (mesh == HS_MESH_GROUND_DETAIL || mesh == HS_MESH_TREE_CANOPY || mesh == HS_MESH_MEADOW_SURFACE ||
        mesh == HS_MESH_TREE_TRUNK || mesh == HS_MESH_ROCK)
        demand |= HsResolveWorld;
    if ((LodClock.w & HS_FRAME_GRID_FLOOR_PROBE) != 0u && (mesh == HS_MESH_GROUND || mesh == HS_MESH_DIRT_PATCH))
        demand |= HsResolveStable | HsResolveStableGradients;
#endif
    return demand;
#else
    return 63u;
#endif
}

struct HsResolveCorner
{
    float4 clipPosition;
    float3 worldPosition;
    float3 worldNormal;
    float4 worldTangent;
    float3 stableWorld;
    float2 uv;
    float4 previousClipPosition;
    uint material;
};

struct HsResolveInstanceParams
{
    HsEnvironmentInstance environment;
    uint environmentSeed;
    uint demand;
#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
    // Canopy and grass card terms shared by all three corners of one card triangle.
    bool sharedFoliageCard;
    HsFoliageCard foliageCard;
#endif
};

HsResolveCorner HsEvaluateResolveCorner(SceneInput input, uint vertex_id, HsResolveInstanceParams p)
{
    HsResolveCorner corner = (HsResolveCorner)0;
#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
    uint environment_entry = 0u;
    if (p.sharedFoliageCard)
        HsFoliageCardVertex(input, vertex_id % 6u, p.foliageCard, environment_entry);
    else
        EnvironmentVertex(input, p.environment.instance, vertex_id, p.environmentSeed, environment_entry);
    corner.material = (p.environment.mesh == HS_MESH_TREE_CANOPY || p.environment.mesh == HS_MESH_GRASS) ? environment_entry : input.Material;
#else
    corner.material = input.Material;
#endif
    const HsEnvironmentVertex vertex = HsEvaluateEnvironmentVertex(input, vertex_id, p.environment);
    corner.clipPosition = mul(float4(vertex.world, 1.0), ViewProjection);
    corner.worldPosition = vertex.world;
    corner.worldNormal = vertex.normal;
    corner.worldTangent = vertex.tangent;
    if ((p.demand & (HsResolveStable | HsResolveStableGradients)) != 0u)
        corner.stableWorld = vertex.stableWorld;
    if ((p.demand & HsResolveUv) != 0u)
        corner.uv = input.Uv;
    if (p.environment.previousVertex)
        corner.previousClipPosition = mul(float4(vertex.previousWorld, 1.0), PreviousInstanceUnjitteredViewProjection);
    return corner;
}

void HsSurfaceResolveImpl(uint3 groupId, uint lane)
{
    const uint variant = PassValue;
    if (variant >= HsVisibilityVariantCount)
        return;
    const uint count = HsVariantCounts.Load(variant * 4u);
    const uint local = HsVisibilityGroupOrdinal(groupId) * 64u + lane;
    if (local >= count)
        return;
    const uint offset = HsVariantCounts.Load(
        (HsVisibilityOffsetBase + variant) * 4u);
    const uint linearPixel = HsClassifiedPixels.Load((offset + local) * 4u);
    const uint width = (uint)ScreenSize.x;
    const uint2 pixel = uint2(linearPixel % width, linearPixel / width);
    const uint2 visibility = HsVisibility[pixel];
    const HsRasterRecord record = HsLoadRasterRecord(HsRasterRecords, visibility.x);
    // Raster records and classification fix this pixel's records and variant.
    const GeometryDrawRecord geometry =
        LoadGeometryDrawRecord(record.geometryRecordId);
    const uint primitive = HsCanonicalPrimitive(geometry, visibility.y);
    const StaticDrawRef draw =
        HsLoadRasterRef(record.refSource, record.visibleRefIndex);

    uint4 sceneHeader1, sceneHeader2, sceneHeader3;
    const bool staticSource = HsRasterSourceIsStatic(record.refSource);
    if (staticSource)
        HsLoadGpuSceneHeaders(HsStaticScene, sceneHeader1, sceneHeader2, sceneHeader3);
    else
        HsLoadGpuSceneHeaders(HsDynamicScene, sceneHeader1, sceneHeader2, sceneHeader3);

    const uint descriptors = 1u + geometry.PageSlot * 4u;
    const uint indexByteOffset = primitive * 12u;
    const uint3 indices = GeometryBuffers[NonUniformResourceIndex(descriptors + 1u)].Load3(indexByteOffset);
    const SceneInput input0 = LoadGeometryVertex(descriptors, indices.x);
    const uint2 material_bindings = HsMeshMaterialOrdinals(geometry.MaterialBindingSet, input0.Material);
    const SceneInput input1 = LoadGeometryVertex(descriptors, indices.y);
    const SceneInput input2 = LoadGeometryVertex(descriptors, indices.z);

    InstanceData instance;
    if (staticSource)
        instance = HsLoadGpuSceneInstance(HsStaticScene, draw.InstanceIndex, sceneHeader1, sceneHeader2, sceneHeader3);
    else
        instance = HsLoadGpuSceneInstance(HsDynamicScene, draw.InstanceIndex, sceneHeader1, sceneHeader2, sceneHeader3);
    uint skin_slot = 0xffffffffu;
    uint2 skin_vertex_offsets = 0u;
    uint2 skin_vertex_strides = 0u;
#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
    if ((draw.MeshFlags & HS_DRAW_CACHED_SKIN) != 0u)
    {
        uint4 skin;
        if (staticSource)
            skin = HsLoadGpuSceneSkin(HsStaticScene, draw.InstanceIndex, sceneHeader1, sceneHeader2, sceneHeader3, skin_vertex_strides);
        else
            skin = HsLoadGpuSceneSkin(draw.InstanceIndex, skin_vertex_strides);
        skin_slot = skin.x;
        skin_vertex_offsets = skin.zw;
    }
#endif
    instance.Mesh |= draw.MeshFlags;
    const uint mesh = HS_INSTANCE_MESH_ID(instance.Mesh);
    if (mesh >= HS_MESH_MONSTER_MELEE && mesh <= HS_MESH_BOSS_FINAL)
        instance.Padding = draw.LodThreshold;

    HsResolveInstanceParams p = (HsResolveInstanceParams)0;
    p.environment = HsPrepareEnvironmentInstance(instance, draw, geometry.Flags,
        skin_slot, skin_vertex_offsets, skin_vertex_strides, false, 0.0, true, true);
#ifdef HS_TERRAIN_VISIBILITY_RESOLVE
    p.environmentSeed = asuint(instance.Padding);
#else
    p.environmentSeed = (mesh == HS_MESH_GROUND || mesh == HS_MESH_DIRT_PATCH || mesh == HS_MESH_MEADOW_SURFACE)
        ? asuint(instance.Padding) : EnvCell(floor(instance.Position.xz * 16.0), 71u);
#endif
    p.demand = HsResolveVaryingDemand(variant, mesh);

    const bool environment = mesh == HS_MESH_GROUND || mesh == HS_MESH_DIRT_PATCH || ((mesh >= HS_MESH_TREE_TRUNK && mesh <= HS_MESH_GRASS) || mesh == HS_MESH_GROUND_DETAIL || mesh == HS_MESH_MEADOW_SURFACE);
    float historyConfidence = p.environment.previousVertex ? 1.0 : 0.0;
    if (environment && !p.environment.wind && !p.environment.canopy && p.environment.previousStaticInstance)
        historyConfidence = 1.0;
    if ((draw.MeshFlags & HS_DRAW_HISTORY_INVALID) != 0u)
        historyConfidence = 0.0;
    if ((geometry.Flags & HS_GEOMETRY_STATIC_INSTANCES) != 0u && HsHlodHistoryFlags(draw.InstanceIndex, draw.InstanceGeneration) != 0u)
        historyConfidence = 0.0;
    const bool deformedHistory = p.environment.previousVertex;
    p.environment.previousVertex = deformedHistory && historyConfidence > 0.0 && SurfaceViewOrigin.w > 0.5;

#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
    {
        // Same gates as EnvironmentVertex's canopy and grass card path.
        const uint foliageCard = indices.x / 6u;
        p.sharedFoliageCard = (instance.Mesh & HS_ENVIRONMENT_MESH_FLAG) == 0u &&
            (mesh == HS_MESH_TREE_CANOPY || mesh == HS_MESH_GRASS) &&
            indices.y / 6u == foliageCard && indices.z / 6u == foliageCard;
        if (p.sharedFoliageCard)
            p.foliageCard = HsPrepareFoliageCard(mesh, p.environmentSeed, foliageCard);
    }
#endif
    const HsResolveCorner c0 = HsEvaluateResolveCorner(input0, indices.x, p);
    const HsResolveCorner c1 = HsEvaluateResolveCorner(input1, indices.y, p);
    const HsResolveCorner c2 = HsEvaluateResolveCorner(input2, indices.z, p);

    const float2 extent = ScreenSize.xy;
    const float2 sampleNdc = float2(
        ((float)pixel.x + 0.5) * (2.0 / extent.x) - 1.0,
        1.0 - ((float)pixel.y + 0.5) * (2.0 / extent.y));
    const HsTriangleSample sample = HsSampleTriangle(
        c0.clipPosition, c1.clipPosition, c2.clipPosition, sampleNdc, extent);
    if (!sample.valid)
    {
        HsClearSurfacePixel(pixel);
        return;
    }

    SceneOutput input = (SceneOutput)0;
    input.Position = float4((float2)pixel + 0.5,
        SurfaceDepth.Load(int3(pixel, 0)), rcp(sample.clipW));
    input.WorldNormal = HsInterpolate3(c0.worldNormal, c1.worldNormal, c2.worldNormal, sample.barycentric);
    const float3 interpolatedWorld = HsInterpolate3(c0.worldPosition, c1.worldPosition, c2.worldPosition, sample.barycentric);
    if ((p.demand & HsResolveWorld) != 0u)
        input.WorldPosition = interpolatedWorld;
    if (historyConfidence > 0.0 && SurfaceViewOrigin.w > 0.5)
    {
        if (deformedHistory)
            input.PreviousUnjitteredClipPosition = c0.previousClipPosition * sample.barycentric.x +
                c1.previousClipPosition * sample.barycentric.y + c2.previousClipPosition * sample.barycentric.z;
        else
            input.PreviousUnjitteredClipPosition = mul(float4(interpolatedWorld, 1.0),
                p.environment.previousStaticInstance ? PreviousInstanceUnjitteredViewProjection : PreviousUnjitteredViewProjection);
    }
    if ((p.demand & HsResolveColor) != 0u)
    {
        input.Color = UnpackColor(instance.Color);
#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
        if (mesh == HS_MESH_TREE_CANOPY && (instance.Mesh & HS_ENVIRONMENT_MESH_FLAG) != 0u)
        {
            const float bw = input0.BoneWeights.x * sample.barycentric.x +
                input1.BoneWeights.x * sample.barycentric.y +
                input2.BoneWeights.x * sample.barycentric.z;
            input.Color.a = 1.0 - bw;
        }
#endif
    }
    if ((p.demand & HsResolveUv) != 0u)
        input.Uv = HsInterpolate2(c0.uv, c1.uv, c2.uv, sample.barycentric);
    input.WorldTangent = c0.worldTangent * sample.barycentric.x +
        c1.worldTangent * sample.barycentric.y + c2.worldTangent * sample.barycentric.z;
    if ((p.demand & HsResolveStable) != 0u)
        input.EnvironmentStableWorld = HsInterpolate3(c0.stableWorld, c1.stableWorld, c2.stableWorld, sample.barycentric);

    input.Mesh = mesh;
    input.Material = c0.material;
    input.Charge = mesh == HS_MESH_MONSTER_SUICIDE && HS_INSTANCE_MESH_VARIANT(instance.Mesh) == HS_CHARACTER_CLIP_DRAW
        ? saturate(instance.Padding) : 0.0;
    input.EnvironmentSeed = p.environmentSeed;
    input.AnimationClip = HS_INSTANCE_MESH_VARIANT(instance.Mesh);
    input.AnimationProgress = saturate(instance.Padding);
    const uint model = environment ? HsSurfaceModelEnvironment :
        (mesh >= HS_MESH_MONSTER_MELEE && mesh <= HS_MESH_MONSTER_SUICIDE ? HsSurfaceModelJelly : HsSurfaceModelCel);
    const uint foliage = HsFoliageLeafSurface(mesh, input.AnimationClip)
        ? HsSurfaceFoliageLeaf : (mesh == HS_MESH_GRASS ? HsSurfaceFoliageGrass : 0u);
    input.SurfaceFlags = HsPackSurfaceFlags(model, foliage, mesh == HS_MESH_ARCHER ? 1u : 0u);
    uint materialId = (mesh == HS_MESH_GROUND || mesh == HS_MESH_DIRT_PATCH) ? HS_ENVIRONMENT_MATERIAL_ID_BASE + HS_RENDER_TERRAIN_MATERIAL_ORDINAL : HS_MESH_MATERIAL_ID_BASE + mesh;
    if ((geometry.Flags & HS_GEOMETRY_BUILTIN) == 0u)
        materialId = HsCharacterOpaqueOrdinalValid(material_bindings.x)
            ? HsCharacterMaterialIdBase + material_bindings.x
            : environment ? HS_ENVIRONMENT_MATERIAL_ID_BASE + HsEnvironmentMaterialOrdinal(geometry.PageSlot / HsEnvironmentGeometryLodCount)
            : HS_CHARACTER_MATERIAL_ID_BASE + (geometry.PageSlot << 16u) + input0.Material;
    if ((geometry.Flags & HS_GEOMETRY_EXPLICIT_MATERIAL_BINDING) != 0u)
        materialId = geometry.Lod;
    input.MaterialId = materialId;
    input.HistoryConfidence = historyConfidence;
    input.RasterDrawRecordId = visibility.x;
    input.InstanceKey = uint2(draw.InstanceIndex + 1u, draw.InstanceGeneration);
    input.OpticalComponentId = input0.OpticalComponentId;
    input.MaterialBindings = material_bindings;

    HsSceneGradients gradients = (HsSceneGradients)0;
    if ((p.demand & HsResolveUv) != 0u)
    {
        gradients.uvDx = HsGradient2(c0.uv, c1.uv, c2.uv, sample.dx);
        gradients.uvDy = HsGradient2(c0.uv, c1.uv, c2.uv, sample.dy);
    }
    if ((p.demand & HsResolveWorldGradients) != 0u)
    {
        gradients.worldDx = HsGradient3(c0.worldPosition, c1.worldPosition, c2.worldPosition, sample.dx);
        gradients.worldDy = HsGradient3(c0.worldPosition, c1.worldPosition, c2.worldPosition, sample.dy);
    }
    if ((p.demand & HsResolveStableGradients) != 0u)
    {
        gradients.stableDx = HsGradient3(c0.stableWorld, c1.stableWorld, c2.stableWorld, sample.dx);
        gradients.stableDy = HsGradient3(c0.stableWorld, c1.stableWorld, c2.stableWorld, sample.dy);
    }
    const bool front = HsFrontFace[pixel] != 0u;
#ifdef HS_GENERATED_CHARACTER_MATERIAL
#ifdef HS_TEXTURE_FEEDBACK_SET_PIXEL
    HS_TEXTURE_FEEDBACK_SET_PIXEL(pixel);
#endif
    const GBufferOutput surface = HsCharacterEvaluateSceneSurface(input, front, gradients);
#else
#ifdef HS_TEXTURE_FEEDBACK_SET_PIXEL
    HS_TEXTURE_FEEDBACK_SET_PIXEL(pixel);
#endif
    const GBufferOutput surface = HsEvaluateSceneSurface(input, front, false, gradients, record.materialWord);
#endif
    HsSurfaceBaseWrite[pixel] = surface.BaseColor;
    HsSurfaceNormalWrite[pixel] = surface.Normal;
    HsSurfaceMetaWrite[pixel] = surface.Metadata;
    HsSurfaceMaterialWrite[pixel] = surface.Material;
    HsSurfaceMotionWrite[pixel] = surface.Motion;
    HsSurfaceHistoryWrite[pixel] = surface.History;
#if HS_SURFACE_SIDECAR_PLANES > 0
    HsSurfaceSidecar0Write[pixel] = surface.Sidecar0;
#endif
#if HS_SURFACE_SIDECAR_PLANES > 1
    HsSurfaceSidecar1Write[pixel] = surface.Sidecar1;
#endif
}

[numthreads(64, 1, 1)]
void SurfaceResolveCS(uint3 groupId : SV_GroupID, uint lane : SV_GroupIndex)
{
    HsSurfaceResolveImpl(groupId, lane);
}

#ifdef HS_GENERATED_CHARACTER_MATERIAL
[numthreads(64, 1, 1)]
void CharacterSurfaceResolveCS(uint3 groupId : SV_GroupID, uint lane : SV_GroupIndex)
{
    HsSurfaceResolveImpl(groupId, lane);
}
#endif
