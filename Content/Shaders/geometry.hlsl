#include "project_hs.hlsl"
#include "geometry.hlsli"

SceneOutput ClusterSceneVS(uint vertex_id : SV_VertexID, uint instance_id : SV_InstanceID)
{
    return EvaluateClusterVertex(vertex_id, instance_id, true);
}

SceneOutput ClusterSceneCurrentVS(uint vertex_id : SV_VertexID, uint instance_id : SV_InstanceID)
{
    return EvaluateClusterVertex(vertex_id, instance_id, false);
}

SceneOutput ClusterShadowVS(uint vertex_id : SV_VertexID, uint instance_id : SV_InstanceID)
{
    SceneOutput output = EvaluateClusterVertex(vertex_id, instance_id, false);
    const float3 shadow_world = HsShadowWorldPosition(output);
    if (HsShadowIsDraw(PassValue))
        output.Position = HsShadowProject(shadow_world, output.RasterDrawRecordId, output.ShadowClipDistance);
    else
        output.Position = mul(float4(shadow_world, 1.0), ShadowViewProjection[(PassValue & 3u) - 1u]);
    return output;
}

[outputtopology("triangle")]
[numthreads(64, 1, 1)]
void SceneMS(uint3 group_id : SV_GroupID, uint thread_id : SV_GroupIndex,
             out vertices SceneOutput vertices[64], out indices uint3 triangles[124],
             out primitives GeometryPrimitive primitives[124])
{
    HS_EMIT_GEOMETRY_MESH(group_id, thread_id, false, true, HsMeshSceneVertex, vertices, triangles, primitives);
}

[outputtopology("triangle")]
[numthreads(64, 1, 1)]
void SceneCurrentMS(uint3 group_id : SV_GroupID, uint thread_id : SV_GroupIndex,
             out vertices SceneOutput vertices[64], out indices uint3 triangles[124],
             out primitives GeometryPrimitive primitives[124])
{
    HS_EMIT_GEOMETRY_MESH(group_id, thread_id, false, false, HsMeshSceneVertex, vertices, triangles, primitives);
}

[outputtopology("triangle")]
[numthreads(64, 1, 1)]
void ShadowMS(uint3 group_id : SV_GroupID, uint thread_id : SV_GroupIndex,
              out vertices SceneOutput vertices[64], out indices uint3 triangles[124],
              out primitives GeometryPrimitive primitives[124])
{
    HS_EMIT_GEOMETRY_MESH(group_id, thread_id, true, false, HsMeshSceneVertex, vertices, triangles, primitives);
}
