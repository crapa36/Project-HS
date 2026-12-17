#ifndef HS_ENVIRONMENT_WIND_HLSLI
#define HS_ENVIRONMENT_WIND_HLSLI
#include "gpu_scene_abi.hlsli"
// Bits 8..15 carry the archetype only for ground detail; hero animation uses the same field separately.
bool HsEnvironmentWind(uint packed_mesh)
{
    const uint mesh = HS_INSTANCE_MESH_ID(packed_mesh);
    const uint variant = HS_INSTANCE_MESH_VARIANT(packed_mesh);
    return mesh == HS_MESH_GRASS || (mesh == HS_MESH_GROUND_DETAIL && (variant <= HS_GROUND_DETAIL_CLOVER_PATCH || variant == HS_GROUND_DETAIL_SHRUB_LOW));
}
bool HsBushWind(uint packed_mesh)
{
    return HS_INSTANCE_MESH_ID(packed_mesh) == HS_MESH_GROUND_DETAIL && HS_INSTANCE_MESH_VARIANT(packed_mesh) == HS_GROUND_DETAIL_SHRUB_LOW;
}
bool HsCanopyWind(uint packed_mesh)
{
    const uint mesh = HS_INSTANCE_MESH_ID(packed_mesh);
    const uint variant = HS_INSTANCE_MESH_VARIANT(packed_mesh);
    return mesh == HS_MESH_TREE_CANOPY || (mesh == HS_MESH_GROUND_DETAIL && (variant == HS_GROUND_DETAIL_PINE_FIELD || variant == HS_GROUND_DETAIL_BIRCH_FIELD));
}
// Leaf shading, unlike wind sway, covers canopy cards and excludes grass.
bool HsFoliageLeafSurface(uint mesh, uint variant)
{
    return mesh == HS_MESH_TREE_CANOPY || (mesh == HS_MESH_GROUND_DETAIL &&
        (variant <= HS_GROUND_DETAIL_CLOVER_PATCH || variant == HS_GROUND_DETAIL_SHRUB_LOW ||
         variant == HS_GROUND_DETAIL_PINE_FIELD || variant == HS_GROUND_DETAIL_BIRCH_FIELD));
}
#endif
