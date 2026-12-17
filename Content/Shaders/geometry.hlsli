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

void HsAssignMeshVertex(inout SceneOutput vertex, SceneOutput value)
{
    vertex = value;
}

template<typename MeshVertex>
void EmitGeometryMesh(uint3 group_id, uint thread_id, bool shadow, bool evaluate_history,
                      out MeshVertex vertices[64], out uint3 triangles[124],
                      out GeometryPrimitive primitives[124])
{
    const bool cached_shadow = HsShadowIsDraw(PassValue);
    const uint record_id = cached_shadow ? HsShadowLoadDraw(PassValue).geometry_record : PassValue >> 2u;
    GeometryDrawRecord record = LoadGeometryDrawRecord(record_id);
    if (cached_shadow)
    {
        record.InstanceCount = 1u;
        record.VisibleBase = HsShadowLoadDraw(PassValue).source_ref;
    }
    const uint group = group_id.x + group_id.y * 65535u;
    // InstanceCount is the actual GPU-compacted count for indirect draws. The
    // CPU capacity only chose a dispatch that fits; padded groups emit nothing.
    const bool active = record_id != 0u && record.MeshletCount != 0u &&
        group < record.MeshletCount * record.InstanceCount;
    const uint descriptors = 1u + record.PageSlot * 4u;
    uint4 header = uint4(0u, 0u, 0u, 0u);
    if (active)
    {
        const uint meshlet = record.FirstMeshlet + group % record.MeshletCount;
        header = GeometryBuffers[NonUniformResourceIndex(descriptors + 2u)].Load4(meshlet * 64u);
    }
    const uint first_ref = header.x;
    const uint vertex_count = header.y;
    const uint first_triangle = header.z;
    const uint triangle_count = header.w;
    // One uniform call per group, including the zero-output padded groups.
    SetMeshOutputCounts(vertex_count, triangle_count);
    if (!active) return;
    const uint visible = record.VisibleBase + group / record.MeshletCount;
    if (thread_id < vertex_count)
    {
        const uint unique_vertex = GeometryBuffers[NonUniformResourceIndex(descriptors + 3u)].Load(
            (first_ref + thread_id) * 4u);
        const SceneInput input = LoadGeometryVertex(descriptors, unique_vertex);
        SceneOutput output = EvaluateSceneVertex(input, visible, unique_vertex,
            (record.Flags & HS_GEOMETRY_GPU_SCENE_REFS) != 0u, evaluate_history && !shadow, PassValue);
        if (shadow)
        {
            const float3 shadow_world = HsShadowWorldPosition(output);
            if (cached_shadow)
                output.Position = HsShadowProject(shadow_world, PassValue, output.ShadowClipDistance);
            else
                output.Position = mul(float4(shadow_world, 1.0), ShadowViewProjection[(PassValue & 3u) - 1u]);
        }
        HsAssignMeshVertex(vertices[thread_id], output);
    }
    for (uint primitive_index = thread_id; primitive_index < triangle_count; primitive_index += 64u)
    {
        const uint canonical_slot = first_triangle + primitive_index;
        const uint packed = GeometryBuffers[NonUniformResourceIndex(descriptors + 3u)].Load(
            record.TriangleOffset + canonical_slot * 4u);
        triangles[primitive_index] = uint3(packed & 255u, (packed >> 8u) & 255u, (packed >> 16u) & 255u);
        primitives[primitive_index].CanonicalPrimitive =
            GeometryBuffers[NonUniformResourceIndex(descriptors + 3u)].Load(
                record.RemapOffset + canonical_slot * 4u);
    }
}
#endif
