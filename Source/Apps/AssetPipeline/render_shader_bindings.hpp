#pragma once

#include <hs/core/cooked_format.hpp>
#include <hs/render_data/environment_textures.hpp>
#include <hs/render_data/geometry_package.hpp>
#include <hs/render_data/gpu_scene_flags.hpp>
#include <hs/render_data/material_schema.hpp>

#include <cctype>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace hs::shader_content
{
// The same ordered definitions enter compilation, dependency scans and ActionKey.
[[nodiscard]] inline std::vector<std::pair<std::string, std::uint32_t>> RenderBindingDefines()
{
    namespace rd = render_data;
    const auto mesh = [](RenderMesh value) { return static_cast<std::uint32_t>(value); };
    const auto clip = [](CharacterAnimationClip value) { return static_cast<std::uint32_t>(value); };
    std::vector<std::pair<std::string, std::uint32_t>> defines{
        {"HS_RENDER_GEOMETRY_PAGE_CAPACITY", rd::kGeometryPageCapacity},
        {"HS_RENDER_GEOMETRY_BUFFERS_PER_PAGE", rd::kGeometryBuffersPerPage},
        {"HS_RENDER_AUTHORED_MATERIAL_COUNT", static_cast<std::uint32_t>(rd::kAuthoredMaterialNames.size())},
        {"HS_RENDER_CHARACTER_MATERIAL_COUNT", static_cast<std::uint32_t>(rd::kCharacterMaterialNames.size())},
        {"HS_RENDER_ENVIRONMENT_GEOMETRY_COUNT", static_cast<std::uint32_t>(rd::kEnvironmentMaterialNames.size())},
        {"HS_RENDER_ENVIRONMENT_GEOMETRY_LOD_COUNT", rd::kEnvironmentGeometryLodCount},
        {"HS_RENDER_MATERIAL_TEXTURE_SLOT_COUNT", rd::kMaterialTextureSlots},
        {"HS_RENDER_GROUND_DETAIL_GEOMETRY_BEGIN", rd::kGroundDetailGeometryBegin},
        {"HS_RENDER_GROUND_DETAIL_MATERIAL_ORDINAL", rd::kGroundDetailMaterialOrdinal},
        {"HS_RENDER_GRASS_GEOMETRY_BEGIN", rd::kGrassGeometryBegin},
        {"HS_RENDER_GRASS_MATERIAL_ORDINAL", rd::kGrassMaterialOrdinal},
        {"HS_RENDER_GRASS_MATERIAL_COUNT", kGrassMaterialCount},
        {"HS_RENDER_TERRAIN_MATERIAL_ORDINAL", rd::kTerrainMaterialOrdinal},
        {"HS_RENDER_MEADOW_GEOMETRY_BEGIN", rd::kMeadowGeometryBegin},
        {"HS_ENVIRONMENT_MATERIAL_ID_BASE", rd::kEnvironmentMaterialIdBase},
        {"HS_CHARACTER_MATERIAL_ID_BASE", rd::kCharacterMaterialIdBase},
        {"HS_MESH_MATERIAL_ID_BASE", rd::kMeshMaterialIdBase},
        {"HS_BARK_SLICE_SMOOTH", rd::kBarkSliceSmooth},
        {"HS_BARK_SLICE_PLANK", rd::kBarkSlicePlank},
        {"HS_MESH_ARCHER", mesh(RenderMesh::Archer)},
        {"HS_MESH_ENEMY_RANGED", mesh(RenderMesh::EnemyRanged)},
        {"HS_MESH_ENEMY_SUICIDE", mesh(RenderMesh::EnemySuicide)},
        {"HS_MESH_PLAYER_PROJECTILE", mesh(RenderMesh::PlayerProjectile)},
        {"HS_MESH_ENEMY_PROJECTILE", mesh(RenderMesh::EnemyProjectile)},
        {"HS_MESH_AREA", mesh(RenderMesh::Area)},
        {"HS_MESH_PICKUP", mesh(RenderMesh::Pickup)},
        {"HS_MESH_GROUND", mesh(RenderMesh::Ground)},
        {"HS_MESH_MONSTER_MELEE", mesh(RenderMesh::MonsterMelee)},
        {"HS_MESH_MONSTER_SUICIDE", mesh(RenderMesh::MonsterSuicide)},
        {"HS_MESH_BOSS_FIVE_MINUTE", mesh(RenderMesh::BossFiveMinute)},
        {"HS_MESH_BOSS_FINAL", mesh(RenderMesh::BossFinal)},
        {"HS_MESH_TREE_TRUNK", mesh(RenderMesh::TreeTrunk)},
        {"HS_MESH_TREE_CANOPY", mesh(RenderMesh::TreeCanopy)},
        {"HS_MESH_ROCK", mesh(RenderMesh::Rock)},
        {"HS_MESH_GRASS", mesh(RenderMesh::Grass)},
        {"HS_MESH_DIRT_PATCH", mesh(RenderMesh::DirtPatch)},
        {"HS_MESH_GROUND_DETAIL", mesh(RenderMesh::GroundDetail)},
        {"HS_MESH_MEADOW_SURFACE", mesh(RenderMesh::MeadowSurface)},
        {"HS_CHARACTER_CLIP_DRAW", clip(CharacterAnimationClip::Draw)},
        {"HS_CHARACTER_CLIP_DEATH", clip(CharacterAnimationClip::Death)},
        {"HS_ENVIRONMENT_MESH_FLAG", rd::kEnvironmentMeshFlag},
        {"HS_DRAW_CACHED_SKIN", rd::kDrawCachedSkin},
        {"HS_DRAW_CACHED_SKIN_HISTORY", rd::kDrawCachedSkinHistory},
        {"HS_DRAW_HISTORY_INVALID", rd::kDrawHistoryInvalid},
        {"HS_DRAW_WIND_HISTORY", rd::kDrawWindHistory},
        {"HS_DRAW_COOKED_SKIN_BOUNDS", rd::kDrawCookedSkinBounds},
        {"HS_DRAW_NEW_CLUSTER", rd::kDrawNewCluster},
        {"HS_GEOMETRY_GPU_SCENE_REFS", rd::kGeometryGpuSceneRefs},
        {"HS_GEOMETRY_MESH_ELIGIBLE", rd::kGeometryMeshEligible},
        {"HS_GEOMETRY_STATIC_INSTANCES", rd::kGeometryStaticInstances},
        {"HS_GEOMETRY_PREVIOUS_PAGE", rd::kGeometryPreviousPage},
        {"HS_GEOMETRY_BUILTIN", rd::kGeometryBuiltin},
        {"HS_GEOMETRY_EXPLICIT_MATERIAL_BINDING", rd::kGeometryExplicitMaterialBinding},
        {"HS_GEOMETRY_RASTER_PRIMITIVE_REMAP", rd::kGeometryRasterPrimitiveRemap}};
    for (std::uint32_t variant = 0; variant < kGroundDetailVariantCount; ++variant)
    {
        std::string name = "HS_GROUND_DETAIL_";
        for (const char c : rd::kEnvironmentMaterialNames[rd::kGroundDetailGeometryBegin + variant])
            name += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        defines.emplace_back(std::move(name), variant);
    }
    return defines;
}

[[nodiscard]] inline std::string RenderBindingContract()
{
    std::string contract;
    for (const auto &[name, value] : RenderBindingDefines())
        contract += name + "=" + std::to_string(value) + "\n";
    return contract;
}

inline void AppendRenderBindingArguments(std::vector<std::wstring> &arguments)
{
    for (const auto &[name, value] : RenderBindingDefines())
        arguments.push_back(L"-D" + std::wstring(name.begin(), name.end()) + L"=" + std::to_wstring(value));
}

} // namespace hs::shader_content
