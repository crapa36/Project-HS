#ifndef HS_PROJECT_ITEMS_HLSLI
#define HS_PROJECT_ITEMS_HLSLI

bool HsIsItemMesh(uint mesh)
{
    return mesh == HS_MESH_PICKUP || mesh == HS_MESH_PLAYER_PROJECTILE;
}

struct HsItemPart
{
    float3 color;
    float tint; // Share of the instance colour.
    float roughness;
    float metallic;
    float glow; // Own light, as a multiple of the base colour in units of HsItemGlowScale.
};
static const float HsItemGlowScale = 8.0;

// Order of item_meshes::Part.
static const HsItemPart HsItemParts[13] = {
    {float3(0.0, 0.0, 0.0), 1.0, 0.08, 0.0, 0.22},    // crystal
    {float3(0.30, 0.42, 0.46), 0.0, 0.05, 0.0, 0.0},   // glass
    {float3(0.0, 0.0, 0.0), 1.0, 0.04, 0.0, 0.10},     // liquid
    {float3(0.26, 0.13, 0.055), 0.0, 0.85, 0.0, 0.0},  // cork
    {float3(0.80, 0.36, 0.07), 0.0, 0.30, 1.0, 0.0},   // gold
    {float3(0.62, 0.78, 0.60), 0.0, 0.35, 0.0, 0.06},  // emblem
    {float3(0.42, 0.006, 0.012), 0.0, 0.16, 0.0, 0.02},// magnet red
    {float3(0.50, 0.54, 0.60), 0.0, 0.24, 1.0, 0.0},   // steel
    {float3(0.075, 0.018, 0.045), 0.0, 0.36, 0.0, 0.0},// lacquered wood
    {float3(0.0, 0.0, 0.0), 1.0, 0.15, 0.0, 0.32},     // relic light
    {float3(0.20, 0.095, 0.035), 0.12, 0.55, 0.0, 0.0},// arrow shaft
    {float3(0.50, 0.54, 0.60), 0.45, 0.20, 0.6, 0.18}, // arrow head
    {float3(0.55, 0.50, 0.42), 0.6, 0.75, 0.0, 0.06},  // arrow vane
};

// Writes the authored surface of an item; the light it gives off travels in the last material channel.
void HsEvaluateItemSurface(float2 uv, float3 tint, out float4 base_color, out float4 material)
{
    const HsItemPart part = HsItemParts[min(uint(max(uv.x, 0.0)), 12u)];
    // Matter without its own light darkens toward the ground it stands on.
    const float3 color = lerp(part.color * lerp(0.5, 1.15, saturate(uv.y)), tint * tint, part.tint);
    // Glowing matter is brighter toward its heart.
    const float heart = part.tint > 0.9 ? lerp(0.55, 1.5, saturate(uv.y)) : 1.0;
    base_color = float4(saturate(color), 1.0);
    material = float4(part.roughness, part.metallic, 1.0, saturate(part.glow * heart));
}

float3 HsItemEmission(float3 base_color, float glow, float3 normal, float3 view)
{
    // Each facet holds a different share of the light, as a cut stone does.
    const float edge = 1.0 - saturate(dot(normal, view)), facet = saturate(dot(normal, float3(-0.48, 0.72, -0.5)));
    return base_color * (glow * HsItemGlowScale * (0.1 + 0.8 * facet * facet + 1.0 * edge * edge));
}

#endif
