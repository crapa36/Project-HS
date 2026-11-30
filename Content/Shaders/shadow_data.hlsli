#ifndef HS_SHADOW_DATA_HLSLI
#define HS_SHADOW_DATA_HLSLI
#include "shadow_filter.hlsli"
#include "virtual_shadow_abi.hlsli"

// The graphics root uses its existing table32 suffix. Raw metadata reads use
// HS_VSM_OFFSET_* from the ABI; this include adds no CBV/root DWORD.
struct HsShadowPageEntry
{
    int x, y;
    uint level, physical;
    uint epoch, flags, publication, reserved;
};
struct HsShadowDrawRecord
{
    uint geometry_record, source_ref, instance_index, instance_generation;
    uint page_entry, layer, draw_group, reserved;
};
HS_VSM_DECLARE_GRAPHICS_BINDINGS

bool HsVirtualShadowIsDraw(uint pass) { return (pass & 0x80000000u) != 0u; }
HsShadowDrawRecord HsVirtualShadowLoadDraw(uint pass)
{
    return HsShadowDrawRecords[pass & 0x7fffffffu];
}
float4 HsShadowFloat4(uint offset) { return asfloat(HsShadowMetadata.Load4(offset)); }
int4 HsShadowWindow(uint level) { return asint(HsShadowMetadata.Load4(HS_VSM_OFFSET_Windows + 16u * level)); }
float4 HsShadowClipmap(uint level) { return HsShadowFloat4(HS_VSM_OFFSET_Clipmaps + 16u * level); }
float3 HsShadowLightPosition(float3 world)
{
    return float3(dot(world, HsShadowFloat4(HS_VSM_OFFSET_LightRight).xyz),
        dot(world, HsShadowFloat4(HS_VSM_OFFSET_LightUp).xyz), dot(world, HsShadowFloat4(HS_VSM_OFFSET_LightForward).xyz));
}
float4 HsVirtualShadowProject(float3 world, uint pass, out float4 clip_distance)
{
    const HsShadowPageEntry page = HsShadowPageTable[HsVirtualShadowLoadDraw(pass).page_entry];
    const float3 light = HsShadowLightPosition(world);
    if(page.level==3u)
    {
        const float4 bounds=HsShadowFloat4(HS_VSM_OFFSET_RootBounds);
        const float4 extent=HsShadowFloat4(HS_VSM_OFFSET_RootExtent);
        const float4 depth=HsShadowFloat4(HS_VSM_OFFSET_RootDepth);
        clip_distance = float4(light.xy - bounds.xy, bounds.zw - light.xy);
        const float2 pixel=float2((light.x-bounds.x)/extent.z,(bounds.w-light.y)/extent.z);
        return float4(pixel/extent.xy*float2(2.0,-2.0)+float2(-1.0,1.0),
            1.0-(light.z-depth.x)*depth.y,1.0);
    }
    const float4 bank = HsShadowFloat4(HS_VSM_OFFSET_Bank);
    const float4 depth = HsShadowFloat4(HS_VSM_OFFSET_Depth);
    const float4 clipmap = HsShadowClipmap(page.level);
    const float2 page_local = light.xy - float2(page.x, page.y) * clipmap.x;
    const float guard = 2.0 * clipmap.y;
    clip_distance = float4(page_local + guard, clipmap.x + guard - page_local);
    const float2 local = page_local / clipmap.y;
    const uint columns = uint(bank.z);
    // D3D viewport flips NDC Y; absolute page Y increases with light-up.
    const float2 pixel = float2(page.physical % columns, page.physical / columns) * 132.0
        + float2(2.0 + local.x, 130.0 - local.y);
    return float4(pixel / bank.xy * float2(2.0, -2.0) + float2(-1.0, 1.0),
        1.0 - (light.z - depth.x) * depth.y, 1.0);
}
void HsVirtualShadowRasterClip(float2 pixel, uint pass)
{
    if (!HsVirtualShadowIsDraw(pass)) return;
    const HsShadowPageEntry page = HsShadowPageTable[HsVirtualShadowLoadDraw(pass).page_entry];
    if(page.level==3u)
    {
        const float2 extent=HsShadowFloat4(HS_VSM_OFFSET_RootExtent).xy;
        clip(float4(pixel,extent-pixel));
        return;
    }
    const uint columns = uint(HsShadowFloat4(HS_VSM_OFFSET_Bank).z);
    const float2 origin = float2(page.physical % columns, page.physical / columns) * 132.0;
    clip(float4(pixel - origin, origin + 132.0 - pixel));
}

static const uint HsShadowOutside = 0u, HsShadowMissing = 1u, HsShadowReady = 2u;
bool HsVirtualShadowGatherSamples(uint samples) { return samples == 8u || samples == 12u || samples == 16u; }
// Gather lanes are lower-left, lower-right, upper-right, upper-left (+Y is the
// next texel row). A zero caster is cleared depth and always lit, like the taps.
float HsVirtualShadowGatherLit(float4 caster, uint lane_mask, float reference, float2 slope)
{
    const float4 tap = reference - slope.x * float4(0.0, 1.0, 1.0, 0.0) - slope.y * float4(1.0, 1.0, 0.0, 0.0);
    const float4 lit = max(float4(caster == 0.0), float4(tap >= caster));
    const float4 weights = float4(lane_mask & 1u, (lane_mask >> 1u) & 1u, (lane_mask >> 2u) & 1u, (lane_mask >> 3u) & 1u);
    return dot(lit, weights);
}
// center_offset is the center texel's (texel + 0.5 - receiver position); slope
// maps texel steps to receiver depth. Same tap set as HsShadowFilterOffsets.
float HsVirtualShadowGatherFilter(int2 center, uint samples, float2 inverse_extent,
    float2 center_offset, float2 slope, float reference, bool root)
{
    float sum = 0.0;
    const uint group_count = samples == 16u ? 6u : 4u;
    const uint group_base = samples == 16u ? 4u : 0u;
    [loop] for (uint group = 0u; group < group_count; ++group)
    {
        const int4 footprint = HsShadowGatherFootprints[group + group_base];
        const uint lane_mask = uint(samples == 12u ? footprint.w : footprint.z);
        const float2 uv = (float2(center + footprint.xy) + 1.0) * inverse_extent;
        float4 caster;
        if (root)
        {
#if defined(HS_LOCAL_PROBE_CAPTURE)
            caster = HsShadowRootStatic.GatherRed(LinearClamp, uv);
#else
            caster = max(HsShadowRootStatic.GatherRed(LinearClamp, uv), HsShadowRootDynamic.GatherRed(LinearClamp, uv));
#endif
        }
        else
        {
#if defined(HS_LOCAL_PROBE_CAPTURE)
            caster = HsShadowStaticBank.GatherRed(LinearClamp, uv);
#else
            caster = HsShadowDynamicBank.GatherRed(LinearClamp, uv);
#endif
        }
        sum += HsVirtualShadowGatherLit(caster, lane_mask,
            reference - dot(slope, center_offset + float2(footprint.xy)), slope);
    }
    return sum;
}
uint HsVirtualShadowLookupLevel(float3 light, uint level, float2 depth_gradient,
    out float visibility, out float blend_weight)
{
    visibility = 1.0;
    blend_weight = 1.0;
    const float4 map = HsShadowClipmap(level);
    const float2 page_position = light.xy / map.x;
    const int2 key = int2(floor(page_position));
    const int4 window = HsShadowWindow(level);
    const int2 cell = key - window.xy;
    if (any(cell < 0) || any(cell >= window.z)) return HsShadowOutside;
    const uint index = uint(window.w + cell.y * window.z + cell.x);
    const HsShadowPageEntry page = HsShadowPageTable[index];
    if (page.x != key.x || page.y != key.y || page.level != level ||
        page.epoch != HsShadowMetadata.Load(HS_VSM_OFFSET_Identity + 12u) || (page.publication & 1u) == 0u) return HsShadowMissing;
    const float2 local = (light.xy - float2(key) * map.x) / map.y;
    float neighbor_weight = 0.0;
    const uint neighbors = page.publication >> 1u;
    if (neighbors != 0u)
    {
        const float coarse_texel = level == 0u ? HsShadowClipmap(1u).y : HsShadowFloat4(HS_VSM_OFFSET_RootExtent).z;
        const float band = min(32.0, 3.0 * coarse_texel / map.y);
        const float4 sides = float4(local.x, 128.0 - local.x, local.y, 128.0 - local.y);
        if (any(sides < band))
        {
            const float4 corners = max(sides.xyxy, sides.zzww);
            const float distances[8] = {sides.x, sides.y, sides.z, sides.w,
                corners.x, corners.y, corners.z, corners.w};
            float distance = band;
            [unroll] for (uint i = 0u; i < 8u; ++i)
                if ((neighbors & (1u << i)) != 0u) distance = min(distance, distances[i]);
            neighbor_weight = 1.0 - smoothstep(0.0, band, distance);
        }
    }
    const float4 bank = HsShadowFloat4(HS_VSM_OFFSET_Bank);
    const float4 depth = HsShadowFloat4(HS_VSM_OFFSET_Depth);
    const float receiver = 1.0 - (light.z - depth.x) * depth.y;
    if (receiver < 0.0 || receiver > 1.0) return HsShadowMissing;
    const uint columns = uint(bank.z);
    const int2 origin = int2(page.physical % columns, page.physical / columns) * 132;
    if (level < 2u)
    {
        const float2 window_position = page_position - float2(window.xy);
        const float2 edge = min(window_position, window.z - window_position);
        const float blend_pages = max(1.0, float(window.z) * 0.125);
        blend_weight = min(smoothstep(0.0, blend_pages, min(edge.x, edge.y)), 1.0 - neighbor_weight);
    }
    const float2 position = float2(2.0 + local.x, 130.0 - local.y);
    const int2 center = origin + int2(floor(position));
    float sum = 0.0;
    const float receiver_bias = max(depth.z, map.y * 0.35 * depth.y);
    const uint samples = HsShadowMetadata.Load(HS_VSM_OFFSET_Options + 12u);
    // Interior footprints never clamp, so 2x2 gathers return the same texels
    // as the 8/12/16 point taps with their exact per-texel receiver planes.
    if (HsVirtualShadowGatherSamples(samples) && all(center - 2 >= origin) && all(center + 2 <= origin + 131))
    {
        const float2 slope = depth_gradient * float2(map.y, -map.y) * depth.y;
        sum = HsVirtualShadowGatherFilter(center, samples, rcp(bank.xy),
            float2(center - origin) + 0.5 - position, slope, receiver + receiver_bias, false);
    }
    else
    {
        [loop] for (uint sample_index = 0; sample_index < samples; ++sample_index)
        {
            // Guard texels contain this page's enlarged projection. Never sample
            // a neighboring physical tile, even at floating-point boundaries.
            const int2 pixel = clamp(center + HsShadowFilterOffsets[sample_index], origin, origin + 131);
#if defined(HS_LOCAL_PROBE_CAPTURE)
            const float caster = HsShadowStaticBank.Load(int3(pixel, 0));
#else
            const float caster = HsShadowDynamicBank.Load(int3(pixel, 0));
#endif
            const float2 delta = (float2(pixel - origin) + 0.5 - position) * float2(map.y, -map.y);
            const float tap_receiver = receiver - dot(depth_gradient, delta) * depth.y;
            sum += caster == 0.0 || tap_receiver + receiver_bias >= caster ? 1.0 : 0.0;
        }
    }
    visibility = sum / float(samples);
    return HsShadowReady;
}
bool HsVirtualShadowLookupRoot(float3 light, float2 depth_gradient, out float visibility)
{
    visibility=1.0;
    const uint4 root=HsShadowMetadata.Load4(HS_VSM_OFFSET_RootOptions);
    if(root.x==0u || root.y==0u || root.z==0u || root.w==0u) return false;
    // Root emission uses the same overflow bit as fine pages. Never certify
    // incomplete current-root depth if its preflight count contract is broken.
    const HsShadowPageEntry page = HsShadowPageTable[HsShadowMetadata.Load(HS_VSM_OFFSET_Counts + 8u)];
    if (page.publication == 0u || (page.flags & 8u) != 0u) return false;
    const float4 bounds=HsShadowFloat4(HS_VSM_OFFSET_RootBounds);
    const float4 extent=HsShadowFloat4(HS_VSM_OFFSET_RootExtent);
    const float4 depth=HsShadowFloat4(HS_VSM_OFFSET_RootDepth);
    const float2 position=float2((light.x-bounds.x)/extent.z,(bounds.w-light.y)/extent.z);
    if(!all(isfinite(position))) return false;
    const int2 dimensions=int2(extent.xy);
    // The fixed-root certificate proves every static and fresh caster is inside
    // its guarded XY domain. Far-away receiver taps therefore have no caster.
    if(any(position < -2.0) || any(position >= float2(dimensions)+2.0)) return true;
    const int2 center=int2(floor(position));
    const float receiver=1.0-(light.z-depth.x)*depth.y;
    const float receiver_bias=max(HsShadowFloat4(HS_VSM_OFFSET_Depth).z,extent.z*0.35*depth.y);
    const uint samples=HsShadowMetadata.Load(HS_VSM_OFFSET_Options + 12u);
    float sum=0.0;
    if(HsVirtualShadowGatherSamples(samples) && all(center-2>=0) && all(center+2<dimensions))
    {
        const float2 slope=depth_gradient*float2(extent.z,-extent.z)*depth.y;
        sum=HsVirtualShadowGatherFilter(center,samples,rcp(extent.xy),
            float2(center)+0.5-position,slope,receiver+receiver_bias,true);
    }
    else
    {
        [loop] for(uint sample_index=0;sample_index<samples;++sample_index)
        {
            const int2 pixel=center+HsShadowFilterOffsets[sample_index];
            float caster=0.0;
            if(all(pixel>=0) && all(pixel<dimensions))
            {
                const float static_caster=HsShadowRootStatic.Load(int3(pixel,0));
#if defined(HS_LOCAL_PROBE_CAPTURE)
                caster=static_caster;
#else
                caster=max(static_caster,HsShadowRootDynamic.Load(int3(pixel,0)));
#endif
            }
            const float2 delta=(float2(pixel)+0.5-position)*float2(extent.z,-extent.z);
            const float tap_receiver=receiver-dot(depth_gradient,delta)*depth.y;
            sum+=caster==0.0 || tap_receiver+receiver_bias>=caster ? 1.0 : 0.0;
        }
    }
    visibility=sum/float(samples);
    return true;
}
// The per-pixel route reads the map bound for this frame; only callers holding
// a separately published identity compare it.
bool HsVirtualShadowLookup(float3 world, float2 depth_gradient, out float visibility)
{
    visibility = 1.0;
    if (HsShadowMetadata.Load(HS_VSM_OFFSET_Options + 4u) == 0u) return false;
    const float3 light = HsShadowLightPosition(world);
    // The certified fixed root uses the coarse level's world texel grid.
    const uint paged_levels = HsShadowMetadata.Load(HS_VSM_OFFSET_RootOptions + 12u) != 0u ? 2u : 3u;
    [unroll(3)] for (uint level = 0u; level < paged_levels; ++level)
    {
        float value, weight;
        const uint state = HsVirtualShadowLookupLevel(light, level, depth_gradient, value, weight);
        if (state == HsShadowOutside) continue;
        if (state == HsShadowMissing)
        {
            if (HsShadowMetadata.Load(HS_VSM_OFFSET_BakedDepth + 8u) == 0u) return false;
            continue; // Baked mode reserves current coarse depth before fine.
        }
        if (weight < 1.0)
        {
            float coarser;
            bool available = false;
            float coarse_weight = 1.0;
            if (level + 1u < paged_levels)
                available = HsVirtualShadowLookupLevel(light, level + 1u, depth_gradient,
                    coarser, coarse_weight) == HsShadowReady;
            // Blend toward the same source that will serve the receiver outside this window.
            if (paged_levels == 2u && (!available || coarse_weight < 1.0))
            {
                float root;
                if (HsVirtualShadowLookupRoot(light, depth_gradient, root))
                {
                    coarser = available ? lerp(root, coarser, coarse_weight) : root;
                    available = true;
                }
            }
            else if (!available && level == 0u && HsShadowMetadata.Load(HS_VSM_OFFSET_BakedDepth + 8u) != 0u)
                available = HsVirtualShadowLookupLevel(light, 2u, depth_gradient,
                    coarser, coarse_weight) == HsShadowReady;
            if (available)
                value = lerp(coarser, value, weight);
        }
        visibility = value;
        return true;
    }
    return HsVirtualShadowLookupRoot(light, depth_gradient, visibility);
}
bool HsVirtualShadowLookup(float3 world, uint2 stable_id, uint generation, out float visibility)
{
    visibility = 1.0;
    const uint4 identity = HsShadowMetadata.Load4(HS_VSM_OFFSET_Identity);
    if (any(identity.xy != stable_id) || identity.z != generation) return false;
    return HsVirtualShadowLookup(world,0.0.xx,visibility);
}
#include "local_shadow.hlsli"
// Shared geometry frontends retain the existing virtual route and add the
// independent local route. No draw may set both reserved pass bits.
bool HsShadowIsDraw(uint pass)
{return HsVirtualShadowIsDraw(pass)||HsLocalShadowIsDraw(pass);}
HsShadowDrawRecord HsShadowLoadDraw(uint pass)
{
    if(HsVirtualShadowIsDraw(pass))return HsVirtualShadowLoadDraw(pass);
    const HsLocalShadowDrawRecord local=HsLocalShadowLoadDraw(pass);
    HsShadowDrawRecord result;
    result.geometry_record=local.geometry_record;result.source_ref=local.source_ref;
    result.instance_index=local.instance_index;result.instance_generation=local.instance_generation;
    result.page_entry=local.page_entry;result.layer=local.layer;result.draw_group=local.draw_group;result.reserved=local.reserved;
    return result;
}
float4 HsShadowProject(float3 world, uint pass, out float4 clip_distance)
{
    if (HsLocalShadowIsDraw(pass)) return HsLocalShadowProject(world, pass, clip_distance);
    return HsVirtualShadowProject(world, pass, clip_distance);
}
void HsShadowRasterClip(float2 pixel,uint pass)
{if(HsLocalShadowIsDraw(pass))HsLocalShadowRasterClip(pixel,pass);else HsVirtualShadowRasterClip(pixel,pass);}
#endif
