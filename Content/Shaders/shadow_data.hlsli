#ifndef HS_SHADOW_DATA_HLSLI
#define HS_SHADOW_DATA_HLSLI
#include "shadow_filter.hlsli"
#include "virtual_shadow_abi.hlsli"

struct HsShadowPageEntry
{
    int x, y;
    uint level, physical;
    uint epoch, flags, publication, reserved;
};
struct HsShadowDrawRecord
{
    uint geometry_record, source_ref, instance_index, instance_generation;
    uint page_entry, layer, draw_group, view;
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

// Percentage-closer filter over 4x4 texels. The outer rows and columns fade with the receiver's
// position inside its texel, so a magnified page shows smooth edges instead of its texel grid.
// Gather lanes are lower-left, lower-right, upper-right, upper-left (+Y is the next texel row).
// slope maps texel steps to receiver depth; a zero caster is cleared depth and always lit.
float HsVirtualShadowFilter(int2 origin, float2 position, float2 inverse_extent, float2 slope, float reference)
{
    const float2 base = floor(position - 0.5);
    const float2 blend = position - 0.5 - base;
    const float4 columns = float4(1.0 - blend.x, 1.0, 1.0, blend.x);
    const float4 rows = float4(1.0 - blend.y, 1.0, 1.0, blend.y);
    float sum = 0.0;
    [unroll] for (uint y = 0u; y < 4u; y += 2u)
    [unroll] for (uint x = 0u; x < 4u; x += 2u)
    {
        const float2 texel = base - 1.0 + float2(x, y);
        const float2 uv = (float2(origin) + texel + 1.0) * inverse_extent;
#if defined(HS_LOCAL_PROBE_CAPTURE)
        const float4 caster = HsShadowStaticBank.GatherRed(LinearClamp, uv);
#else
        const float4 caster = HsShadowDynamicBank.GatherRed(LinearClamp, uv);
#endif
        const float4 tap = reference - dot(slope, texel + 0.5 - position) -
            slope.x * float4(0.0, 1.0, 1.0, 0.0) - slope.y * float4(1.0, 1.0, 0.0, 0.0);
        const float4 lit = max(float4(caster == 0.0), float4(tap >= caster));
        sum += dot(lit, float4(columns[x] * rows[y + 1u], columns[x + 1u] * rows[y + 1u],
                               columns[x + 1u] * rows[y], columns[x] * rows[y]));
    }
    return sum / 9.0;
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
    const float receiver_bias = max(depth.z, map.y * 0.35 * depth.y);
    visibility = HsVirtualShadowFilter(origin, position, rcp(bank.xy),
        depth_gradient * float2(map.y, -map.y) * depth.y, receiver + receiver_bias);
    return true;
}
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
    const int2 base = texel >> 7, inner = texel & 127;
    // A page repeats two texels of each neighbour, so only a texel by an edge belongs to more than its own page.
    const int2 beside = int2(inner >= 126) - int2(inner < 2);
    [loop] for (uint corner = 0u; corner < 4u; ++corner)
    {
        const int2 toward = int2(corner & 1u, corner >> 1u);
        if (any(toward > abs(beside))) continue;
        const int2 page = base + toward * beside;
        if (any(page < 0) || any(page >= window.z)) continue;
        const HsShadowPageEntry entry = HsShadowPageTable[uint(window.w + (window.z - 1 - page.y) * window.z + page.x)];
        if (entry.physical == 0xffffffffu || (entry.flags & (HsShadowPageDrawable | HS_VSM_PAGE_OVERFLOW)) != HsShadowPageDrawable) continue;
        const uint2 target = uint2(int2(entry.physical % columns, entry.physical / columns) * 132 + 2 + texel - page * 128);
        InterlockedMax(HsShadowDynamicBankUav[target], asuint(depth));
    }
}
#endif
