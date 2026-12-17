#pragma once

#include <cstdint>

namespace hs::render_data
{
// GpuInstance mesh word bit above the mesh and variant fields of
// Content/Shaders/gpu_scene_abi.hlsli, for meshes drawn from environment geometry.
inline constexpr std::uint32_t kEnvironmentMeshFlag = 1u << 16;

// StaticDrawRef MeshFlags. Scene shaders OR them into the instance mesh word.
inline constexpr std::uint32_t kDrawCachedSkin = 1u << 18;
inline constexpr std::uint32_t kDrawCachedSkinHistory = 1u << 19;
inline constexpr std::uint32_t kDrawHistoryInvalid = 1u << 20;
inline constexpr std::uint32_t kDrawWindHistory = 1u << 21;
inline constexpr std::uint32_t kDrawCookedSkinBounds = 1u << 22;
// Set by cluster refinement on clusters selected this frame; read only by the occlusion gate.
inline constexpr std::uint32_t kDrawNewCluster = 1u << 23;

// GeometryDrawRecord Flags.
inline constexpr std::uint32_t kGeometryGpuSceneRefs = 1u;
inline constexpr std::uint32_t kGeometryMeshEligible = 2u;
inline constexpr std::uint32_t kGeometryStaticInstances = 4u;
inline constexpr std::uint32_t kGeometryPreviousPage = 8u;
inline constexpr std::uint32_t kGeometryBuiltin = 16u;
inline constexpr std::uint32_t kGeometryExplicitMaterialBinding = 32u;
inline constexpr std::uint32_t kGeometryRasterPrimitiveRemap = 64u;
} // namespace hs::render_data
