#ifndef HS_LIGHT_LIST_HLSLI
#define HS_LIGHT_LIST_HLSLI

#include "light_list_abi.hlsli"

// 96-byte record ABI from renderer_light_list.hpp. CPU converts authored units
// to radiometric quantities; prepared radiometric Point inputs pass through.
#define HS_LIGHT_LIST_SHADER_TYPE_Float4 float4
#define HS_LIGHT_LIST_SHADER_TYPE_Uint4 uint4
#define HS_LIGHT_LIST_SHADER_TYPE_Matrix float4x4
#define HS_LIGHT_LIST_DECLARE_RECORD(kind,native,shader,offset) HS_LIGHT_LIST_SHADER_TYPE_##kind shader;
struct HsGpuLightRecord
{
    HS_LIGHT_LIST_RECORD_FIELDS(HS_LIGHT_LIST_DECLARE_RECORD)
};
#undef HS_LIGHT_LIST_DECLARE_RECORD
#define HS_LIGHT_LIST_DECLARE_OFFSET(kind,native,shader,offset) static const uint HsLightOffset_##native=offset;
HS_LIGHT_LIST_CONSTANT_FIELDS(HS_LIGHT_LIST_DECLARE_OFFSET)
#undef HS_LIGHT_LIST_DECLARE_OFFSET
#undef HS_LIGHT_LIST_SHADER_TYPE_Matrix
#undef HS_LIGHT_LIST_SHADER_TYPE_Uint4
#undef HS_LIGHT_LIST_SHADER_TYPE_Float4
StructuredBuffer<HsGpuLightRecord> HsLightRecords : register(t0, space19);
static const uint HsLightDirectionalMask = 1u;
static const uint HsLightLocalMask = 6u;
static const uint HsLightAllMask = 7u;
static const uint HsLightHeaderBytes = HS_LIGHT_LIST_HEADER_BYTES;
static const uint HsLightMaskWords = HS_LIGHT_LIST_MASK_WORDS; // The CPU rejects more than128 authoritative lights.

#ifndef HS_LIGHT_LIST_BUILD
#include "local_shadow.hlsli"
float HsLocalShadowVisibility(HsGpuLightRecord light,float3 world,float3 normal)
{
    float visibility=1.0;
    if((light.metadata.z&1u)!=0u)
        HsLocalShadowLookup(light.metadata.z >> 1u,light.identity,light.metadata.xy,world,normal,visibility);
    return visibility;
}
float HsLightShadowVisibility(HsGpuLightRecord light,float3 world,float3 normal,bool world_query)
{
    return HsLocalShadowVisibility(light,world,normal);
}
// The header is followed by one complete128-bit local membership mask per cell.
ByteAddressBuffer HsLightGridBuffer : register(t1, space19);

struct HsLightGrid
{
    float4x4 world_to_view;
    float4x4 projection;
    float4 camera_origin_near;
    float4 extent_far_log;
    uint4 grid;
    uint4 limits;
};
HsLightGrid HsLoadLightGrid(uint4 dimensions, uint4 limits)
{
    HsLightGrid grid;
    // CPU stores transposed DirectX matrices for column-major CBVs. A raw SRV
    // has no matrix layout, so reconstruct the same logical matrices explicitly.
    grid.world_to_view = transpose(float4x4(asfloat(HsLightGridBuffer.Load4(HsLightOffset_world_to_view)),
        asfloat(HsLightGridBuffer.Load4(HsLightOffset_world_to_view+16u)),
        asfloat(HsLightGridBuffer.Load4(HsLightOffset_world_to_view+32u)),
        asfloat(HsLightGridBuffer.Load4(HsLightOffset_world_to_view+48u))));
    grid.projection = transpose(float4x4(asfloat(HsLightGridBuffer.Load4(HsLightOffset_projection)),
        asfloat(HsLightGridBuffer.Load4(HsLightOffset_projection+16u)),
        asfloat(HsLightGridBuffer.Load4(HsLightOffset_projection+32u)),
        asfloat(HsLightGridBuffer.Load4(HsLightOffset_projection+48u))));
    grid.camera_origin_near = asfloat(HsLightGridBuffer.Load4(HsLightOffset_camera_origin_near));
    grid.extent_far_log = asfloat(HsLightGridBuffer.Load4(HsLightOffset_extent_far_log));
    grid.grid = dimensions;
    grid.limits = limits;
    return grid;
}

struct HsLightQuery
{
    uint mask;
    uint directional_cursor;
    uint directional_count;
    uint light_count;
    uint local_cursor;
    uint4 local_mask;
    bool world_query;
};
HsLightQuery HsBeginLightQuery(float3 world, uint type_mask, bool force_world_query)
{
    HsLightQuery query = (HsLightQuery)0;
    query.mask = type_mask;
    query.world_query = force_world_query;
    if ((type_mask & HsLightAllMask) == 0u) return query;
    // Directional-only consumers need just the partition boundary. Avoid
    // loading local-grid dimensions and total-light limits on that path.
    if ((type_mask & HsLightLocalMask) == 0u)
    {
        query.directional_count = HsLightGridBuffer.Load(HsLightOffset_grid+12u);
        return query;
    }
    const uint4 dimensions = HsLightGridBuffer.Load4(HsLightOffset_grid);
    const uint4 limits = HsLightGridBuffer.Load4(HsLightOffset_limits);
    query.directional_count = dimensions.w;
    query.light_count = limits.x;
    if (query.world_query)
    {
        query.local_cursor = query.directional_count;
        return query;
    }
    if (query.light_count == query.directional_count)
    {
        query.local_cursor = HsLightMaskWords;
        return query;
    }
    const HsLightGrid grid = HsLoadLightGrid(dimensions, limits);
    const float3 view = mul(float4(world - grid.camera_origin_near.xyz, 1.0), grid.world_to_view).xyz;
    const float4 clip = mul(float4(view, 1.0), grid.projection);
    if (!all(isfinite(view)) || !all(isfinite(clip)) || clip.w <= 0.0 ||
        view.z <= grid.camera_origin_near.w || view.z >= grid.extent_far_log.z)
        query.world_query = true;
    const float2 uv = clip.w > 0.0 ? float2(clip.x / clip.w * 0.5 + 0.5, 0.5 - clip.y / clip.w * 0.5) : -1.0;
    if (any(uv < 0.0) || any(uv >= 1.0)) query.world_query = true;
    if (!query.world_query)
    {
        const uint2 tile = min((uint2)(uv * grid.extent_far_log.xy) / HS_LIGHT_LIST_TILE_PIXELS, grid.grid.xy - 1u);
        const uint slice = min((uint)(log2(view.z / grid.camera_origin_near.w) * float(grid.grid.z) /
            grid.extent_far_log.w), grid.grid.z - 1u);
        const uint cell = (slice * grid.grid.y + tile.y) * grid.grid.x + tile.x;
        query.local_mask = HsLightGridBuffer.Load4(HsLightHeaderBytes + cell * HS_LIGHT_LIST_MASK_BYTES);
    }
    // Invalid cell bounds retain all local bits; off-frustum queries scan all locals.
    query.local_cursor = query.world_query ? query.directional_count : 0u;
    return query;
}
bool HsNextLight(inout HsLightQuery query, out uint light_index)
{
    light_index = 0u;
    [loop] while ((query.mask & HsLightDirectionalMask) != 0u && query.directional_cursor < query.directional_count)
    {
        light_index = query.directional_cursor++;
#ifdef HS_LOCAL_PROBE_CAPTURE
        if ((HsLightRecords[light_index].metadata.w & 8u) != 0u) continue;
#endif
        return true;
    }
    if ((query.mask & HsLightLocalMask) == 0u) return false;
    [loop] while (query.world_query ? query.local_cursor < query.light_count :
        query.local_cursor < HsLightMaskWords)
    {
        uint index;
        if (query.world_query) index = query.local_cursor++;
        else
        {
            const uint word = query.local_mask[query.local_cursor];
            if (word == 0u) { ++query.local_cursor; continue; }
            // Lowest word/bit first preserves the original stable record order.
            index = query.local_cursor * 32u + uint(firstbitlow(word));
            query.local_mask[query.local_cursor] = word & (word - 1u);
        }
#ifdef HS_LOCAL_PROBE_CAPTURE
        if ((HsLightRecords[index].metadata.w & 8u) != 0u) continue;
#endif
        // An all-type query accepts every type HsLightIncident can light; its
        // callers reject reserved types there, so skip the extra record read.
        bool accepted = (query.mask & HsLightAllMask) == HsLightAllMask;
        [branch] if (!accepted) accepted = (query.mask & (1u << HsLightRecords[index].identity.w)) != 0u;
        if (accepted)
        {
            light_index = index;
            return true;
        }
    }
    return false;
}

// Returns incident radiometric intensity after spatial/angular attenuation.
// The positive finite emitter radius bounds inverse-square intensity at origin;
// the zero-distance point itself has no incident direction and no surface lobe.
bool HsLightIncident(HsGpuLightRecord light, float3 world, out float3 direction, out float3 incident)
{
    direction = 0.0; incident = 0.0;
    if (light.color_intensity.w <= 0.0) return false;
    if (light.identity.w >= 3u) return false;
    if (light.identity.w == 0u)
    {
        direction = -light.direction_cos_outer.xyz;
        incident = light.color_intensity.rgb * light.color_intensity.w;
        return true;
    }
    const float3 delta = light.position_range.xyz - world;
    const float distance_squared = dot(delta, delta);
    const float range_squared = light.position_range.w * light.position_range.w;
    if (!isfinite(distance_squared) || distance_squared <= 0.0 || distance_squared >= range_squared) return false;
    direction = delta * rsqrt(distance_squared);
    const float edge = saturate(1.0 - distance_squared / range_squared);
    float attenuation = edge * edge / ((light.metadata.w & 1u) != 0u ?
        1.0 + distance_squared : max(distance_squared, light.shape_cone.x));
    if (light.identity.w == 2u)
    {
        const float cosine = dot(-direction, light.direction_cos_outer.xyz);
        const float ramp = saturate((cosine - light.direction_cos_outer.w) * light.shape_cone.z);
        attenuation *= ramp * ramp;
    }
    incident = light.color_intensity.rgb * light.color_intensity.w * attenuation;
    return attenuation > 0.0;
}
bool HsLightIncident(uint index, float3 world, out float3 direction, out float3 incident)
{
    return HsLightIncident(HsLightRecords[index], world, direction, incident);
}

// Used only by artistic directional response controls. Direct surface energy
// is evaluated by HsLightListEvaluateComponents below, not by this accessor.
bool HsPrimaryDirectional(out float3 toward_light, out float3 incident)
{
    const uint count = HsLightGridBuffer.Load(HsLightOffset_grid+12u);
    toward_light = float3(0.0, 1.0, 0.0); incident = 0.0;
    if (count == 0u) return false;
    uint owner = 0u;
    [loop] for (uint index = 0u; index < count; ++index)
        if ((HsLightRecords[index].metadata.w & 2u) != 0u) { owner = index; break; }
    return HsLightIncident(owner, 0.0, toward_light, incident);
}

#ifdef HS_BSDF_METALLIC_ROUGHNESS_HLSLI
void HsLightListEvaluateComponentsForView(HsSurfaceClosure closure, float3 world,
    float primary_directional_visibility, uint type_mask, bool world_query,
    float base_fresnel_override, HsBsdfDirectView bsdf_prepared,
    out float3 diffuse, out float3 specular)
{
    diffuse = 0.0; specular = 0.0;
    HsLightQuery query = HsBeginLightQuery(world, type_mask, world_query);
    uint index;
    if (!HsNextLight(query, index)) return;
    const float3 bsdf_view = bsdf_prepared.view;
    const float3 bsdf_normal = bsdf_prepared.normal;
    [loop] do
    {
        // One record read serves attenuation, the shadow key and the owner bit.
        const HsGpuLightRecord record = HsLightRecords[index];
        float3 light, radiance;
        if (!HsLightIncident(record, world, light, radiance)) continue;
        if (HsBsdfThinTransmissionWeight(closure) <= 0.0 && dot(bsdf_normal, light) <= 0.0) continue;
        const float visibility = (record.metadata.w & 2u) != 0u ? primary_directional_visibility :
            HsLightShadowVisibility(record,world,closure.normal,world_query);
        // A fully shadowed light contributes exactly zero; skip its BSDF lobe.
        if (visibility <= 0.0) continue;
        float3 light_diffuse, light_specular;
        HsBsdfEvaluateComponentsOpticalView(closure, bsdf_view, bsdf_normal,
            light, base_fresnel_override, bsdf_prepared, light_diffuse, light_specular);
        const float3 incident = abs(dot(closure.normal, light)) * radiance * visibility;
        diffuse += light_diffuse * incident;
        specular += light_specular * incident;
    } while (HsNextLight(query, index));
}
void HsLightListEvaluateComponentsForView(HsSurfaceClosure closure, float3 world, float3 view,
    float primary_directional_visibility, uint type_mask, bool world_query,
    float base_fresnel_override, out float3 diffuse, out float3 specular)
{
    const float3 normalized_view = normalize(view);
    const HsSurfaceClosure oriented = HsBsdfOrientThinSurface(closure, normalized_view);
    const HsBsdfDirectView prepared = HsBsdfPrepareDirectView(oriented, normalized_view, normalize(oriented.normal));
    HsLightListEvaluateComponentsForView(oriented, world, primary_directional_visibility,
        type_mask, world_query, base_fresnel_override, prepared, diffuse, specular);
}
void HsLightListEvaluateComponentsOptical(HsSurfaceClosure closure, float3 world, float3 camera_world,
    float primary_directional_visibility, uint type_mask, bool world_query, float base_fresnel_override,
    out float3 diffuse, out float3 specular)
{
    HsLightListEvaluateComponentsForView(closure, world, normalize(camera_world - world),
        primary_directional_visibility, type_mask, world_query, base_fresnel_override, diffuse, specular);
}
void HsLightListEvaluateComponents(HsSurfaceClosure closure, float3 world, float3 camera_world,
    float primary_directional_visibility, uint type_mask, bool world_query,
    out float3 diffuse, out float3 specular)
{
    HsLightListEvaluateComponentsOptical(closure, world, camera_world, primary_directional_visibility,
        type_mask, world_query, -1.0, diffuse, specular);
}
float3 HsLightListEvaluate(HsSurfaceClosure closure, float3 world, float3 camera_world,
    float primary_directional_visibility, uint type_mask, bool world_query)
{
    float3 diffuse, specular;
    HsLightListEvaluateComponents(closure, world, camera_world, primary_directional_visibility,
        type_mask, world_query, diffuse, specular);
    return diffuse + specular;
}
#endif

// Volumetric smoke keeps its authored six-way response rather than inventing a
// surface BSDF. It shares the same candidate traversal and incident-light units.
float3 HsLightListSixWay(float3 world, float3 right, float3 up, float3 forward,
    float3 positive_response, float3 negative_response, uint type_mask, bool world_query)
{
    float3 result = 0.0;
    HsLightQuery query = HsBeginLightQuery(world, type_mask, world_query);
    uint index;
    [loop] while (HsNextLight(query, index))
    {
        const HsGpuLightRecord record = HsLightRecords[index];
        float3 direction, incident;
        if (!HsLightIncident(record, world, direction, incident)) continue;
        const float3 local = float3(dot(direction, right), dot(direction, up), dot(direction, forward));
        const float3 positive = max(local, 0.0), negative = max(-local, 0.0);
        const float response = dot(positive_response, positive * positive) + dot(negative_response, negative * negative);
        result += incident * response * HsLocalShadowVisibility(record,world,0.0);
    }
    return result;
}
#endif // HS_LIGHT_LIST_BUILD
#endif // HS_LIGHT_LIST_HLSLI
