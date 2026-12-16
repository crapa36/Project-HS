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
    uint page_entry, layer, draw_group, view; // view: clipmap level for virtual draws, cube face for local draws.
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
int2 HsVirtualShadowLevelTexel(float2 pixel) { return int2(pixel) - 2; }
float4 HsVirtualShadowProject(float3 world, uint pass, out float4 clip_distance)
{
    const HsShadowDrawRecord draw = HsVirtualShadowLoadDraw(pass);
    const float3 light = HsShadowLightPosition(world);
    if (draw.layer == 1u)
    {
        const int4 window = HsShadowWindow(draw.view);
        const float4 clipmap = HsShadowClipmap(draw.view);
        const float4 depth = HsShadowFloat4(HS_VSM_OFFSET_Depth);
        clip_distance = 1.0;
        const float2 pixel = float2(light.x - window.x * clipmap.x,
            (window.y + window.z) * clipmap.x - light.y) / clipmap.y + 2.0;
        return float4(pixel / float(HS_VSM_LEVEL_VIEWPORT) * float2(2.0, -2.0) + float2(-1.0, 1.0),
            1.0 - (light.z - depth.x) * depth.y, 1.0);
    }
    const HsShadowPageEntry page = HsShadowPageTable[draw.page_entry];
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
    const HsShadowDrawRecord draw = HsVirtualShadowLoadDraw(pass);
    if (draw.layer == 1u) return;
    const HsShadowPageEntry page = HsShadowPageTable[draw.page_entry];
    const uint columns = uint(HsShadowFloat4(HS_VSM_OFFSET_Bank).z);
    const float2 origin = float2(page.physical % columns, page.physical / columns) * 132.0;
    clip(float4(pixel - origin, origin + 132.0 - pixel));
}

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
    float2 center_offset, float2 slope, float reference)
{
    float sum = 0.0;
    const uint group_count = samples == 16u ? 6u : 4u;
    const uint group_base = samples == 16u ? 4u : 0u;
    [loop] for (uint group = 0u; group < group_count; ++group)
    {
        const int4 footprint = HsShadowGatherFootprints[group + group_base];
        const uint lane_mask = uint(samples == 12u ? footprint.w : footprint.z);
        const float2 uv = (float2(center + footprint.xy) + 1.0) * inverse_extent;
#if defined(HS_LOCAL_PROBE_CAPTURE)
        const float4 caster = HsShadowStaticBank.GatherRed(LinearClamp, uv);
#else
        const float4 caster = HsShadowDynamicBank.GatherRed(LinearClamp, uv);
#endif
        sum += HsVirtualShadowGatherLit(caster, lane_mask,
            reference - dot(slope, center_offset + float2(footprint.xy)), slope);
    }
    return sum;
}
bool HsVirtualShadowLookupLevel(float3 light, uint level, float2 depth_gradient, out float visibility)
{
    visibility = 1.0;
    const float4 map = HsShadowClipmap(level);
    const int2 key = int2(floor(light.xy / map.x));
    const int4 window = HsShadowWindow(level);
    const int2 cell = key - window.xy;
    if (any(cell < 0) || any(cell >= window.z)) return false;
    const uint index = uint(window.w + cell.y * window.z + cell.x);
    const HsShadowPageEntry page = HsShadowPageTable[index];
    if (page.x != key.x || page.y != key.y || page.level != level ||
        page.epoch != HsShadowMetadata.Load(HS_VSM_OFFSET_Identity + 12u) || (page.publication & 1u) == 0u) return false;
    const float2 local = (light.xy - float2(key) * map.x) / map.y;
    const float4 bank = HsShadowFloat4(HS_VSM_OFFSET_Bank);
    const float4 depth = HsShadowFloat4(HS_VSM_OFFSET_Depth);
    const float receiver = 1.0 - (light.z - depth.x) * depth.y;
    if (receiver < 0.0 || receiver > 1.0) return false;
    const uint columns = uint(bank.z);
    const int2 origin = int2(page.physical % columns, page.physical / columns) * 132;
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
            float2(center - origin) + 0.5 - position, slope, receiver + receiver_bias);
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
    return true;
}
// The per-pixel route reads the map bound for this frame; only callers holding
// a separately published identity compare it.
bool HsVirtualShadowLookup(float3 world, float2 depth_gradient, out float visibility)
{
    visibility = 1.0;
    if (HsShadowMetadata.Load(HS_VSM_OFFSET_Options + 4u) == 0u) return false;
    const float3 light = HsShadowLightPosition(world);
    const float4 selection = HsShadowFloat4(HS_VSM_OFFSET_Selection);
    float coarser_weight;
    [loop] for (uint level = HsVirtualShadowLevel(length(light.xy - selection.xy), selection.z, coarser_weight);
        level < HS_VSM_LEVELS; ++level)
    {
        if (!HsVirtualShadowLookupLevel(light, level, depth_gradient, visibility)) continue;
        float coarser;
        if (coarser_weight > 0.0 && level + 1u < HS_VSM_LEVELS &&
            HsVirtualShadowLookupLevel(light, level + 1u, depth_gradient, coarser))
            visibility = lerp(visibility, coarser, coarser_weight);
        return true;
    }
    return false;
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
    result.page_entry=local.page_entry;result.layer=local.layer;result.draw_group=local.draw_group;result.view=local.view;
    return result;
}
float4 HsShadowProject(float3 world, uint pass, out float4 clip_distance)
{
    if (HsLocalShadowIsDraw(pass)) return HsLocalShadowProject(world, pass, clip_distance);
    return HsVirtualShadowProject(world, pass, clip_distance);
}
void HsShadowRasterClip(float2 pixel,uint pass)
{if(HsLocalShadowIsDraw(pass))HsLocalShadowRasterClip(pixel,pass);else HsVirtualShadowRasterClip(pixel,pass);}
float HsShadowLevelDepth(float4 position)
{
    return saturate(position.z - HS_SHADOW_SLOPE_BIAS * max(abs(ddx(position.z)), abs(ddy(position.z))));
}
static const uint HsShadowPageDrawable = HS_VSM_PAGE_REQUESTED | HS_VSM_PAGE_DYNAMIC_DRAWS;
void HsShadowCommit(float2 pixel, float depth, uint pass)
{
    if (!HsVirtualShadowIsDraw(pass)) return;
    const HsShadowDrawRecord draw = HsVirtualShadowLoadDraw(pass);
    if (draw.layer != 1u) return;
    const int4 window = HsShadowWindow(draw.view);
    const uint columns = uint(HsShadowFloat4(HS_VSM_OFFSET_Bank).z);
    const int2 texel = HsVirtualShadowLevelTexel(pixel);
    const int2 base = texel >> 7;
    [unroll] for (int y = -1; y <= 1; ++y)
    [unroll] for (int x = -1; x <= 1; ++x)
    {
        const int2 page = base + int2(x, y);
        const int2 local = texel - page * 128;
        if (any(local < -2) || any(local >= 130) || any(page < 0) || any(page >= window.z)) continue;
        const HsShadowPageEntry entry = HsShadowPageTable[uint(window.w + (window.z - 1 - page.y) * window.z + page.x)];
        if (entry.physical == 0xffffffffu || (entry.flags & (HsShadowPageDrawable | HS_VSM_PAGE_OVERFLOW)) != HsShadowPageDrawable) continue;
        const uint2 target = uint2(int2(entry.physical % columns, entry.physical / columns) * 132 + 2 + local);
        InterlockedMax(HsShadowDynamicBankUav[target], asuint(depth));
    }
}
#endif
