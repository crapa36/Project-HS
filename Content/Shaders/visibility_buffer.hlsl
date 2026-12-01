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

bool HsRasterRefIndexValid(GeometryDrawRecord geometry, HsRasterRecord record)
{
    return record.visibleRefIndex >= geometry.VisibleBase &&
        record.visibleRefIndex - geometry.VisibleBase < geometry.InstanceCount;
}

uint HsRasterVariantForGeometry(GeometryDrawRecord geometry)
{
    // Geometry families keep their page ordinals; authored terrain uses variant 15.
    if ((geometry.Flags & 16u) != 0u && geometry.MeshId == 9u) return 15u;
    if ((geometry.Flags & 32u) != 0u) return 1u + (geometry.Lod & 0xffffu);
    return (geometry.PageSlot < HsEnvironmentGeometryPageCount && (geometry.Flags & 16u) == 0u)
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
    const bool primitiveMaterial = (geometry.Flags & 16u) == 0u &&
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

HsVisibilityOutput HsVisibilityPSImpl(SceneOutput input, bool front,
                                      bool environmentOpaque,
                                      uint primitiveId)
{
    HsVisibilityOutput output = (HsVisibilityOutput)0;
    const uint rasterId = input.RasterDrawRecordId;
    if (!HsRasterIdValid(rasterId) || rasterId == 0u || PassValue < 4u)
        clip(-1.0);
    const HsSceneGradients gradients = RasterSceneGradients(input);
#ifdef HS_GENERATED_CHARACTER_MATERIAL
    if (!HsCharacterSceneCovered(input, front, gradients))
#else
    if (!HsSceneCovered(input, front, environmentOpaque, gradients, SceneDrawMaterial))
#endif
        clip(-1.0);

    const GeometryDrawRecord geometry =
        LoadGeometryDrawRecord(PassValue >> 2u);
    if (geometry.PageSlot >= HsGeometryPageCapacity ||
        geometry.IndexCount == 0u)
        clip(-1.0);
    const bool meshPrimitive = (geometry.Flags & 2u) != 0u;
    uint canonicalPrimitive = meshPrimitive
        ? primitiveId : geometry.FirstIndex / 3u + primitiveId;
    if (canonicalPrimitive < geometry.FirstIndex / 3u ||
        canonicalPrimitive - geometry.FirstIndex / 3u >= geometry.IndexCount / 3u)
        clip(-1.0);
    if (!meshPrimitive && (geometry.Flags & 64u) != 0u)
    {
        canonicalPrimitive = GeometryBuffers[NonUniformResourceIndex(1u + geometry.PageSlot * 4u + 3u)].Load(
            geometry.RemapOffset + canonicalPrimitive * 4u);
        if (canonicalPrimitive < geometry.FirstIndex / 3u ||
            canonicalPrimitive - geometry.FirstIndex / 3u >= geometry.IndexCount / 3u)
            clip(-1.0);
    }
    output.visibility = uint2(rasterId, canonicalPrimitive);
    output.frontFace = front ? 1u : 0u;
    return output;
}

HsVisibilityOutput VisibilityPS(SceneOutput input, bool front : SV_IsFrontFace,
                                uint primitiveId : SV_PrimitiveID)
{
    return HsVisibilityPSImpl(input, front, false, primitiveId);
}

HsVisibilityOutput EnvironmentOpaqueVisibilityPS(
    SceneOutput input, bool front : SV_IsFrontFace,
    uint primitiveId : SV_PrimitiveID)
{
    return HsVisibilityPSImpl(input, front, true, primitiveId);
}

HsVisibilityOutput EnvironmentMaskedVisibilityPS(
    SceneOutput input, bool front : SV_IsFrontFace,
    uint primitiveId : SV_PrimitiveID)
{
    return HsVisibilityPSImpl(input, front, false, primitiveId);
}

#ifdef HS_GENERATED_CHARACTER_MATERIAL
HsVisibilityOutput CharacterVisibilityPS(SceneOutput input, bool front : SV_IsFrontFace,
    uint primitiveId : SV_PrimitiveID)
{
    return HsVisibilityPSImpl(input, front, false, primitiveId);
}
#endif

#include "visibility_classification.hlsli"

float3 HsInterpolate3(float3 a, float3 b, float3 c, float3 barycentric)
{
    return a * barycentric.x + b * barycentric.y + c * barycentric.z;
}

float2 HsInterpolate2(float2 a, float2 b, float2 c, float3 barycentric)
{
    return a * barycentric.x + b * barycentric.y + c * barycentric.z;
}

float3 HsGradient3(float3 a, float3 b, float3 c, float3 derivative)
{
    return a * derivative.x + b * derivative.y + c * derivative.z;
}

float2 HsGradient2(float2 a, float2 b, float2 c, float3 derivative)
{
    return a * derivative.x + b * derivative.y + c * derivative.z;
}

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
    if ((mask & HsContextSampledBaseColor) != 0u || (mesh == 17u && (mask & HsContextSampledAo) != 0u))
        demand |= HsResolveColor;
    if ((mask & HsContextStableWorldPosition) != 0u)
        demand |= HsResolveStable;
    if ((mask & (HsContextDStableWorldDx | HsContextDStableWorldDy)) != 0u)
        demand |= HsResolveStableGradients;
    if ((LodClock.w & 1u) != 0u && (mesh == 9u || mesh == 20u))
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
    InstanceData instance;
    InstanceData previousInstance;
    GeometryDrawRecord geometry;
    uint drawInstanceIndex;
    uint skinSlot;
    uint2 skinVertexOffsets;
    uint2 skinVertexStrides;
    uint environmentSeed;
    uint mesh;
    uint demand;
    float sineYaw;
    float cosineYaw;
    float prevSineYaw;
    float prevCosineYaw;
    float3 invNormalScale;
    float handednessScale;
    bool cachedSkin;
    bool cachedSkinHistory;
    bool windDeformed;
    bool canopyDeformed;
    bool grassHistory;
    bool canopyHistory;
    bool previousDynamicGrass;
    bool previousStaticInstance;
    bool deformedHistory;
    bool computePerVertexHistory;
#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
    // Mesh 17/19 card terms shared by all three corners of one card triangle.
    bool sharedFoliageCard;
    HsFoliageCard foliageCard;
#endif
};

HsResolveCorner HsEvaluateResolveCorner(SceneInput input, uint vertex_id, HsResolveInstanceParams p)
{
    HsResolveCorner corner = (HsResolveCorner)0;
    const InstanceData instance = p.instance;
    uint environment_entry = 0u;
#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
    if (p.sharedFoliageCard)
        HsFoliageCardVertex(input, vertex_id % 6u, p.foliageCard, environment_entry);
    else
        EnvironmentVertex(input, instance, vertex_id, p.environmentSeed, environment_entry);
    corner.material = (p.mesh == 17u || p.mesh == 19u) ? environment_entry : input.Material;
#else
    corner.material = input.Material;
#endif
    float3 local_position = input.Position;
    float3 local_normal = input.Normal;
    float3 local_tangent = input.Tangent.xyz;
#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
    if (p.cachedSkin)
    {
        const uint cached_vertex = p.skinVertexOffsets.x + vertex_id;
        const uint cached_offset = cached_vertex * p.skinVertexStrides.x;
        local_position = asfloat(SkinCurrentVertices.Load3(cached_offset));
        local_normal = asfloat(SkinCurrentVertices.Load3(cached_offset + 12u));
        local_tangent = asfloat(SkinCurrentVertices.Load3(cached_offset + 24u));
    }
#endif
    const float3 stable_world = InstanceWorldPositionPrecomputed(instance, local_position, p.sineYaw, p.cosineYaw);
    float3 world = stable_world;
#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
    const float grass_height = local_position.y + ((instance.Mesh & 0x10000u) != 0u ? 0.0 : 0.5);
    HsGrassDeformation grass_deformation = (HsGrassDeformation)0;
    if (p.windDeformed)
    {
        const uint bender_total = GrassBenderCount.y > 0u ? GrassBenderCount.y : GrassBenderCount.x;
        grass_deformation = HsDeformGrass(stable_world, grass_height,
            instance.Scale.y, float3(instance.Position.xz, instance.Yaw), CameraTime.w, GrassBenders, bender_total,
            GrassBenderGrid, GrassBenderMasks, true);
        world = grass_deformation.position;
    }
    else if (p.canopyDeformed)
    {
        const float canopy_flex = p.mesh == 17u
            ? saturate(1.0 - input.BoneWeights.x)
            : saturate((local_position.y - 1.5) * 0.16);
        world = HsDeformTreeCanopy(stable_world, canopy_flex, CameraTime.w);
    }
#endif
    local_normal *= p.invNormalScale;
    local_tangent *= instance.Scale.xyz;
    float3 normal = float3(
        local_normal.x * p.cosineYaw + local_normal.z * p.sineYaw,
        local_normal.y,
        -local_normal.x * p.sineYaw + local_normal.z * p.cosineYaw);
    float3 tangent = float3(
        local_tangent.x * p.cosineYaw + local_tangent.z * p.sineYaw,
        local_tangent.y,
        -local_tangent.x * p.sineYaw + local_tangent.z * p.cosineYaw);
    float tangent_handedness = input.Tangent.w * p.handednessScale;
#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
    // The bent frame renormalizes both vectors, so wind-deformed corners skip
    // the pre-normalize (it only falls back to it on a degenerate frame).
    if (p.windDeformed)
        HsGrassDeformFrameUnnormalized(grass_deformation, normal, tangent, tangent_handedness);
    else
#endif
    {
        normal = normalize(normal);
        tangent = normalize(tangent);
    }
    corner.clipPosition = mul(float4(world, 1.0), ViewProjection);
    corner.worldPosition = world;
    corner.worldNormal = normal;
    corner.worldTangent = float4(tangent, tangent_handedness);
    if ((p.demand & (HsResolveStable | HsResolveStableGradients)) != 0u)
        corner.stableWorld = stable_world;
    if ((p.demand & HsResolveUv) != 0u)
        corner.uv = input.Uv;
#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
    if (p.computePerVertexHistory)
    {
        float3 previous_world = world;
        if (p.grassHistory)
        {
            float3 previous_stable = stable_world;
            float previous_scale = instance.Scale.y;
            if (p.previousDynamicGrass)
            {
                previous_stable = InstanceWorldPositionPrecomputed(p.previousInstance, local_position, p.prevSineYaw, p.prevCosineYaw);
                previous_scale = p.previousInstance.Scale.y;
            }
            previous_world = HsDeformGrass(previous_stable, grass_height,
                previous_scale, float3(instance.Position.xz, instance.Yaw), PreviousGrassState.x, PreviousGrassBenders,
                (uint)PreviousGrassState.y, PreviousGrassBenderGrid,
                PreviousGrassBenderMasks, false).position;
        }
        else if (p.canopyHistory)
        {
            const float canopy_flex = p.mesh == 17u
                ? saturate(1.0 - input.BoneWeights.x)
                : saturate((local_position.y - 1.5) * 0.16);
            previous_world = HsDeformTreeCanopy(stable_world, canopy_flex, PreviousGrassState.x);
        }
        if (p.cachedSkinHistory)
        {
            const uint previous_vertex = p.skinVertexOffsets.y + vertex_id;
            const float3 previous_local = asfloat(
                SkinPreviousVertices.Load3(previous_vertex * p.skinVertexStrides.y));
            previous_world = InstanceWorldPositionPrecomputed(p.previousInstance, previous_local, p.prevSineYaw, p.prevCosineYaw);
        }
        corner.previousClipPosition = mul(float4(previous_world, 1.0), PreviousInstanceUnjitteredViewProjection);
    }
#endif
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
    const GeometryDrawRecord geometry =
        LoadGeometryDrawRecord(record.geometryRecordId);
    if (geometry.PageSlot >= HsGeometryPageCapacity || geometry.IndexCount == 0u ||
        record.pageGeneration != geometry.GeometryGeneration ||
        visibility.y < geometry.FirstIndex / 3u ||
        visibility.y - geometry.FirstIndex / 3u >= geometry.IndexCount / 3u ||
        !HsRasterRefIndexValid(geometry, record))
    {
        HsClearSurfacePixel(pixel);
        return;
    }
    const StaticDrawRef draw =
        HsLoadRasterRef(record.refSource, record.visibleRefIndex);
    if (draw.InstanceIndex != record.instanceIndex ||
        draw.InstanceGeneration != record.instanceGeneration)
    {
        HsClearSurfacePixel(pixel);
        return;
    }

    uint4 sceneHeader0, sceneHeader1, sceneHeader2, sceneHeader3;
    const bool staticSource = HsRasterSourceIsStatic(record.refSource);
    bool sceneSlotValid;
    if (staticSource)
        sceneSlotValid = HsGpuSceneSlotValid(HsStaticScene, draw.InstanceIndex, sceneHeader0, sceneHeader1, sceneHeader2, sceneHeader3);
    else
        sceneSlotValid = HsGpuSceneSlotValid(HsDynamicScene, draw.InstanceIndex, sceneHeader0, sceneHeader1, sceneHeader2, sceneHeader3);
    if (!sceneSlotValid)
    {
        HsClearSurfacePixel(pixel);
        return;
    }

    const uint descriptors = 1u + geometry.PageSlot * 4u;
    const uint indexByteOffset = visibility.y * 12u;
    const uint3 indices = GeometryBuffers[NonUniformResourceIndex(descriptors + 1u)].Load3(indexByteOffset);
    const SceneInput input0 = LoadGeometryVertex(descriptors, indices.x);
    uint classifiedVariant;
    uint2 material_bindings;
    if (!HsClassifiedMaterialVariant(record, geometry, input0.Material, classifiedVariant, material_bindings) ||
        classifiedVariant != variant)
    {
        HsClearSurfacePixel(pixel);
        return;
    }
    const SceneInput input1 = LoadGeometryVertex(descriptors, indices.y);
    const SceneInput input2 = LoadGeometryVertex(descriptors, indices.z);

    HsResolveInstanceParams p = (HsResolveInstanceParams)0;
    p.geometry = geometry;
    p.drawInstanceIndex = draw.InstanceIndex;
    if (staticSource)
        p.instance = HsLoadGpuSceneInstance(HsStaticScene, draw.InstanceIndex, sceneHeader1, sceneHeader2, sceneHeader3);
    else
        p.instance = HsLoadGpuSceneInstance(HsDynamicScene, draw.InstanceIndex, sceneHeader1, sceneHeader2, sceneHeader3);
    p.skinSlot = 0xffffffffu;
#ifdef HS_TERRAIN_VISIBILITY_RESOLVE
    p.cachedSkin = false;
    p.cachedSkinHistory = false;
#else
    p.cachedSkin = (draw.MeshFlags & 0x40000u) != 0u;
    p.cachedSkinHistory = (draw.MeshFlags & 0x80000u) != 0u;
    if (p.cachedSkin)
    {
        uint4 skin;
        if (staticSource)
            skin = HsLoadGpuSceneSkin(HsStaticScene, draw.InstanceIndex, sceneHeader1, sceneHeader2, sceneHeader3, p.skinVertexStrides);
        else
            skin = HsLoadGpuSceneSkin(draw.InstanceIndex, p.skinVertexStrides);
        p.skinSlot = skin.x;
        p.skinVertexOffsets = skin.zw;
    }
#endif
    p.instance.Mesh |= draw.MeshFlags;
    p.mesh = p.instance.Mesh & 0xffu;
    if (p.mesh >= 10u && p.mesh <= 15u)
        p.instance.Padding = draw.LodThreshold;
    else
        p.instance.Scale.w = draw.LodThreshold;

#ifdef HS_TERRAIN_VISIBILITY_RESOLVE
    p.environmentSeed = asuint(p.instance.Padding);
    p.windDeformed = false;
    p.canopyDeformed = false;
#else
    p.environmentSeed = (p.mesh == 9u || p.mesh == 20u || p.mesh == 22u)
        ? asuint(p.instance.Padding) : EnvCell(floor(p.instance.Position.xz * 16.0), 71u);
    p.windDeformed = HsEnvironmentWind(p.instance.Mesh);
    p.canopyDeformed = HsCanopyWind(p.instance.Mesh);
#endif
    p.demand = HsResolveVaryingDemand(variant, p.mesh);
    // Birch bark lenticels and leaf shading read world position and its footprint.
    if (p.mesh == 21u && ((p.instance.Mesh >> 8u) & 0xffu) == 27u)
        p.demand |= HsResolveWorld | HsResolveWorldGradients;
    sincos(p.instance.Yaw, p.sineYaw, p.cosineYaw);
    const float3 scale_sign = float3(
        p.instance.Scale.x < 0.0 ? -1.0 : 1.0,
        p.instance.Scale.y < 0.0 ? -1.0 : 1.0,
        p.instance.Scale.z < 0.0 ? -1.0 : 1.0);
    p.invNormalScale = rcp(scale_sign * max(abs(p.instance.Scale.xyz), 0.0001));
    p.handednessScale = scale_sign.x * scale_sign.y * scale_sign.z;

    const bool environment = p.mesh == 9u || p.mesh == 20u || ((p.mesh >= 16u && p.mesh <= 19u) || p.mesh == 21u || p.mesh == 22u);
    const bool previous_static_grass = (geometry.Flags & 12u) == 12u;
    p.previousStaticInstance = previous_static_grass && PreviousGrassState.z > 0.5 && SurfaceViewOrigin.w > 0.5;
#ifdef HS_TERRAIN_VISIBILITY_RESOLVE
    p.previousDynamicGrass = false;
    p.grassHistory = false;
    p.canopyHistory = false;
#else
    p.previousDynamicGrass = (geometry.Flags & 8u) != 0u && (draw.MeshFlags & 0x200000u) != 0u;
    p.grassHistory = p.windDeformed && PreviousGrassState.z > 0.5 && SurfaceViewOrigin.w > 0.5 &&
        (previous_static_grass || p.previousDynamicGrass);
    p.canopyHistory = p.canopyDeformed && PreviousGrassState.z > 0.5 && SurfaceViewOrigin.w > 0.5 && previous_static_grass;
#endif
    float historyConfidence = (p.cachedSkinHistory || p.grassHistory || p.canopyHistory) ? 1.0 : 0.0;
    if (environment && !p.windDeformed && !p.canopyDeformed && p.previousStaticInstance)
        historyConfidence = 1.0;
    if ((draw.MeshFlags & 0x100000u) != 0u)
        historyConfidence = 0.0;
    if ((geometry.Flags & 4u) != 0u && HsHlodHistoryFlags(draw.InstanceIndex, draw.InstanceGeneration) != 0u)
        historyConfidence = 0.0;

    p.deformedHistory = p.grassHistory || p.canopyHistory || p.cachedSkinHistory;
    p.computePerVertexHistory = p.deformedHistory && historyConfidence > 0.0 && SurfaceViewOrigin.w > 0.5;
#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
    if (p.computePerVertexHistory && (p.previousDynamicGrass || p.cachedSkinHistory))
    {
        p.previousInstance = HsLoadGpuSceneInstance(HsPreviousSceneTables,
            p.cachedSkinHistory ? p.skinSlot : draw.InstanceIndex);
        sincos(p.previousInstance.Yaw, p.prevSineYaw, p.prevCosineYaw);
    }
#endif

#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
    {
        // Same gates as EnvironmentVertex's mesh 17/19 card path.
        const uint foliageMesh = p.instance.Mesh & 255u;
        const uint foliageCard = indices.x / 6u;
        p.sharedFoliageCard = (p.instance.Mesh & 0x10000u) == 0u &&
            (foliageMesh == 17u || foliageMesh == 19u) &&
            indices.y / 6u == foliageCard && indices.z / 6u == foliageCard;
        if (p.sharedFoliageCard)
            p.foliageCard = HsPrepareFoliageCard(foliageMesh, p.environmentSeed, foliageCard);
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
        if (p.deformedHistory)
            input.PreviousUnjitteredClipPosition = c0.previousClipPosition * sample.barycentric.x +
                c1.previousClipPosition * sample.barycentric.y + c2.previousClipPosition * sample.barycentric.z;
        else
            input.PreviousUnjitteredClipPosition = mul(float4(interpolatedWorld, 1.0),
                p.previousStaticInstance ? PreviousInstanceUnjitteredViewProjection : PreviousUnjitteredViewProjection);
    }
    if ((p.demand & HsResolveColor) != 0u)
    {
        input.Color = UnpackColor(p.instance.Color);
#ifndef HS_TERRAIN_VISIBILITY_RESOLVE
        if (p.mesh == 17u && (p.instance.Mesh & 0x10000u) != 0u)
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

    input.Mesh = p.mesh;
    input.Material = c0.material;
    input.Charge = p.mesh == 12u && ((p.instance.Mesh >> 8) & 0xffu) == 2u
        ? saturate(p.instance.Padding) : 0.0;
    input.EnvironmentSeed = p.environmentSeed;
    input.EnvironmentFade = p.instance.Scale.w;
    input.EnvironmentFlags = p.instance.Mesh & 0x30000u;
    input.AnimationClip = (p.instance.Mesh >> 8) & 0xffu;
    input.AnimationProgress = saturate(p.instance.Padding);
    const uint model = environment ? HsSurfaceModelEnvironment :
        (p.mesh >= 10u && p.mesh <= 12u ? HsSurfaceModelJelly : HsSurfaceModelCel);
    const uint foliage = (p.mesh == 17u || (p.mesh == 21u && (input.AnimationClip <= 3u || input.AnimationClip == 7u || input.AnimationClip == 26u || input.AnimationClip == 27u)))
        ? HsSurfaceFoliageLeaf : (p.mesh == 19u ? HsSurfaceFoliageGrass : 0u);
    input.SurfaceFlags = HsPackSurfaceFlags(model, foliage, p.mesh == 0u ? 1u : 0u);
    uint materialId = (p.mesh == 9u || p.mesh == 20u) ? 0x1000000eu : 0x30000000u + p.mesh;
    if ((geometry.Flags & 16u) == 0u)
        materialId = HsCharacterOpaqueOrdinalValid(material_bindings.x)
            ? HsCharacterMaterialIdBase + material_bindings.x
            : environment ? 0x10000000u + HsEnvironmentMaterialOrdinal(geometry.PageSlot / HsEnvironmentGeometryLodCount)
            : 0x20000000u + (geometry.PageSlot << 16u) + input0.Material;
    if ((geometry.Flags & 32u) != 0u)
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
    if (variant < HsCharacterVisibilityVariantBegin || !HsCharacterOpaqueOrdinalValid(variant - HsCharacterVisibilityVariantBegin) ||
        input.MaterialId != HsCharacterMaterialIdBase + variant - HsCharacterVisibilityVariantBegin)
    {
        HsClearSurfacePixel(pixel);
        return;
    }
#ifdef HS_TEXTURE_FEEDBACK_SET_PIXEL
    HS_TEXTURE_FEEDBACK_SET_PIXEL(pixel);
#endif
    const GBufferOutput surface = HsCharacterEvaluateSceneSurface(input, front, gradients);
#else
    if (variant >= HsCharacterVisibilityVariantBegin)
    {
        HsClearSurfacePixel(pixel);
        return;
    }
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
