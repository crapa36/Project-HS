#ifndef HS_GEOMETRY_HLSLI
#define HS_GEOMETRY_HLSLI

#include "geometry_records.hlsli"

SceneInput LoadGeometryVertex(uint descriptor, uint vertex_id)
{
    const uint offset = vertex_id * 76u;
    SceneInput input;
    input.Position = asfloat(GeometryBuffers[NonUniformResourceIndex(descriptor)].Load3(offset));
    input.Normal = asfloat(GeometryBuffers[NonUniformResourceIndex(descriptor)].Load3(offset + 12u));
    const uint2 bones = GeometryBuffers[NonUniformResourceIndex(descriptor)].Load2(offset + 24u);
    input.BoneIndices = uint4(bones.x & 65535u, bones.x >> 16u,
                        bones.y & 65535u, bones.y >> 16u);
    input.BoneWeights = asfloat(GeometryBuffers[NonUniformResourceIndex(descriptor)].Load4(offset + 32u));
    input.Uv = asfloat(GeometryBuffers[NonUniformResourceIndex(descriptor)].Load2(offset + 48u));
    input.Tangent = asfloat(GeometryBuffers[NonUniformResourceIndex(descriptor)].Load4(offset + 56u));
    const uint material_and_optical_component = GeometryBuffers[NonUniformResourceIndex(descriptor)].Load(offset + 72u);
    input.Material = material_and_optical_component & 65535u;
    input.OpticalComponentId = material_and_optical_component >> 16u;
    return input;
}

uint HsCanonicalPrimitive(GeometryDrawRecord geometry, uint primitive)
{
    if ((geometry.Flags & HS_GEOMETRY_MESH_ELIGIBLE) != 0u)
        return primitive;
    primitive += geometry.FirstIndex / 3u;
    if ((geometry.Flags & HS_GEOMETRY_RASTER_PRIMITIVE_REMAP) != 0u)
        primitive = GeometryBuffers[NonUniformResourceIndex(1u + geometry.PageSlot * 4u + 3u)].Load(
            geometry.RemapOffset + primitive * 4u);
    return primitive;
}

SceneOutput EvaluateClusterVertex(uint vertex_id, uint instance_id, bool evaluate_history)
{
    const uint shadow_pass = GeometryShadowPass(instance_id);
    const GeometryDrawRecord record = LoadGeometryDrawRecord(HsShadowIsDraw(PassValue)
        ? HsShadowLoadDraw(shadow_pass).geometry_record : PassValue >> 2u);
    const uint descriptors = 1u + record.PageSlot * 4u;
    const uint canonical_vertex = GeometryBuffers[NonUniformResourceIndex(descriptors + 1u)].Load(
        (record.FirstIndex + vertex_id) * 4u);
    return EvaluateSceneVertex(LoadGeometryVertex(descriptors, canonical_vertex),
        GeometryVisibleInstance(instance_id), canonical_vertex, (SceneDrawMaterial & 1u) != 0,
        evaluate_history, shadow_pass);
}

struct GeometryPrimitive
{
    uint CanonicalPrimitive : SV_PrimitiveID;
};

struct HsGeometryMeshDispatch
{
    GeometryDrawRecord record;
    uint descriptors;
    uint4 header;
    uint visible;
    bool active;
};

SceneOutput HsMeshSceneVertex(SceneOutput value)
{
    return value;
}

HsGeometryMeshDispatch HsPrepareGeometryMesh(uint3 group_id)
{
    HsGeometryMeshDispatch dispatch;
    const bool cached_shadow = HsShadowIsDraw(PassValue);
    const uint record_id = cached_shadow ? HsShadowLoadDraw(PassValue).geometry_record : PassValue >> 2u;
    dispatch.record = LoadGeometryDrawRecord(record_id);
    if (cached_shadow)
    {
        dispatch.record.InstanceCount = 1u;
        dispatch.record.VisibleBase = HsShadowLoadDraw(PassValue).source_ref;
    }
    const uint group = group_id.x + group_id.y * 65535u;
    // InstanceCount is the actual GPU-compacted count for indirect draws. The
    // CPU capacity only chose a dispatch that fits; padded groups emit nothing.
    dispatch.active = record_id != 0u && dispatch.record.MeshletCount != 0u &&
        group < dispatch.record.MeshletCount * dispatch.record.InstanceCount;
    dispatch.descriptors = 1u + dispatch.record.PageSlot * 4u;
    dispatch.header = uint4(0u, 0u, 0u, 0u);
    if (dispatch.active)
    {
        const uint meshlet = dispatch.record.FirstMeshlet + group % dispatch.record.MeshletCount;
        dispatch.header = GeometryBuffers[NonUniformResourceIndex(dispatch.descriptors + 2u)].Load4(meshlet * 64u);
    }
    dispatch.visible = dispatch.active ? dispatch.record.VisibleBase + group / dispatch.record.MeshletCount : 0u;
    return dispatch;
}

SceneOutput HsEvaluateGeometryMeshVertex(HsGeometryMeshDispatch dispatch, uint thread_id, bool shadow, bool evaluate_history)
{
    const uint unique_vertex = GeometryBuffers[NonUniformResourceIndex(dispatch.descriptors + 3u)].Load(
        (dispatch.header.x + thread_id) * 4u);
    const SceneInput input = LoadGeometryVertex(dispatch.descriptors, unique_vertex);
    SceneOutput output = EvaluateSceneVertex(input, dispatch.visible, unique_vertex,
        (dispatch.record.Flags & HS_GEOMETRY_GPU_SCENE_REFS) != 0u, evaluate_history && !shadow, PassValue);
    if (shadow)
    {
        const float3 shadow_world = HsShadowWorldPosition(output);
        if (HsShadowIsDraw(PassValue))
            output.Position = HsShadowProject(shadow_world, PassValue, output.ShadowClipDistance);
        else
            output.Position = mul(float4(shadow_world, 1.0), ShadowViewProjection[(PassValue & 3u) - 1u]);
    }
    return output;
}

uint3 HsLoadGeometryMeshTriangle(HsGeometryMeshDispatch dispatch, uint primitive_index, out uint canonical_primitive)
{
    const uint canonical_slot = dispatch.header.z + primitive_index;
    const uint packed = GeometryBuffers[NonUniformResourceIndex(dispatch.descriptors + 3u)].Load(
        dispatch.record.TriangleOffset + canonical_slot * 4u);
    canonical_primitive = GeometryBuffers[NonUniformResourceIndex(dispatch.descriptors + 3u)].Load(
        dispatch.record.RemapOffset + canonical_slot * 4u);
    return uint3(packed & 255u, (packed >> 8u) & 255u, (packed >> 16u) & 255u);
}

// Entry points write directly to their output arrays so DXC emits dynamic
// vertex/primitive stores instead of per-thread copy-out allocas.
#define HS_EMIT_GEOMETRY_MESH(group_id, thread_id, shadow, evaluate_history, convert_vertex, vertices, triangles, primitives) \
    do \
    { \
        const HsGeometryMeshDispatch hs_mesh_dispatch = HsPrepareGeometryMesh(group_id); \
        SetMeshOutputCounts(hs_mesh_dispatch.header.y, hs_mesh_dispatch.header.w); \
        if (!hs_mesh_dispatch.active) return; \
        if ((thread_id) < hs_mesh_dispatch.header.y) \
        { \
            (vertices)[(thread_id)] = convert_vertex(HsEvaluateGeometryMeshVertex( \
                hs_mesh_dispatch, (thread_id), (shadow), (evaluate_history))); \
        } \
        for (uint hs_prim = (thread_id); hs_prim < hs_mesh_dispatch.header.w; hs_prim += 64u) \
        { \
            uint hs_canonical = 0u; \
            (triangles)[hs_prim] = HsLoadGeometryMeshTriangle(hs_mesh_dispatch, hs_prim, hs_canonical); \
            (primitives)[hs_prim].CanonicalPrimitive = hs_canonical; \
        } \
    } while (false)
#endif
