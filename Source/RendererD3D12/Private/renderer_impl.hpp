#pragma once

#include <hs/core/dds_format.hpp>
#include <hs/core/process_info.hpp>
#include <hs/render_data/character_package.hpp>
#include <hs/render_data/character_animation_extension.hpp>
#include <hs/render_data/character_descriptor.hpp>
#include <hs/render_data/environment_textures.hpp>
#include <hs/render_data/geometry_package.hpp>
#include <hs/render_data/material_schema.hpp>
#include <hs/render_data/material_sidecar.hpp>
#include <hs/render_data/surface_layout.hpp>
#include <hs/render_data/texture_package.hpp>
#include <hs/render_data/terrain_surface.hpp>
#include "../../../Content/Shaders/terrain_page_abi.hlsli"
#define HS_STREAMING_PRIORITY_NATIVE
#include "../../../Content/Shaders/streaming_priority.hlsli"
#undef HS_STREAMING_PRIORITY_NATIVE
#include <hs/render_data/quality_profiles.hpp>
#include <hs/renderer/renderer.hpp>
#include <hs/render_data/ui_draw_content.hpp>

#include "renderer_options.hpp"
#include "renderer_caster_storage.hpp"
#include "renderer_geometry.hpp"
#include "renderer_grass_benders.hpp"
#include "renderer_geometry_demand.hpp"
#include "renderer_skin_ranges.hpp"
#include "renderer_vfx_candidates.hpp"
#include "render_graph.hpp"
#include "render_graph_membership.hpp"

#include "d3d12_resources.hpp"
#include "persistent_gpu_scene.hpp"
#include "renderer_entity_surface.hpp"
#include "renderer_instance_order.hpp"
#include "renderer_monster_lod.hpp"
#include <hs/render_data/render_instance_lookup.hpp>
#include "renderer_diagnostics.hpp"
#include "renderer_lod.hpp"
#include "renderer_visibility.hpp"
#include "residency_manager.hpp"
#include "skin_cache.hpp"
#include "streaming_manager.hpp"
#include "renderer_asset_io.hpp"
#include "renderer_content.hpp"
#include "renderer_startup.hpp"
#include "renderer_texture_streaming.hpp"
#include "renderer_texture_feedback.hpp"
#include "vfx_ribbon_gpu.hpp"
#include "vfx_ribbon_state.hpp"
#include "view_state.hpp"
#include "reconstruction_plan.hpp"
#include "renderer_reconstruction_provider.hpp"
#include "renderer_display.hpp"
#include "renderer_cluster_catalog.hpp"
#include "renderer_cluster_runtime.hpp"
#include "renderer_cluster_graph.hpp"
#include "renderer_ambient_occlusion.hpp"
#include "renderer_adaptive_shading.hpp"
#include "renderer_reconstruction_guides.hpp"
#include "renderer_sdk_presentation.hpp"
#include "presentation-guides.hpp"
#include "renderer_subsurface.hpp"
#include "renderer_reflections.hpp"
#include "renderer_transparency.hpp"
#include "renderer_post_subgraphs.hpp"
#include "renderer_probe.hpp"
#include "renderer_hdr_post.hpp"
#include "renderer_screen_overlay.hpp"
#include "renderer_virtual_shadow.hpp"
#include "renderer_local_shadow.hpp"
#include "renderer_volumetrics.hpp"
#include "renderer_hlod_runtime.hpp"
#include "renderer_local_probe_runtime.hpp"
#include "renderer_feature_resolve.hpp"
#include "renderer_pipeline_cache.hpp"
#include "renderer_light_list.hpp"
#include "renderer_decal_surface.hpp"
#include "renderer_resident_assets.hpp"

#include <D3D12MemAlloc.h>

#include <Windows.h>
#ifdef DrawText
#undef DrawText
#endif
#include <dcommon.h>
#include <d3d12.h>
#include <dwrite_3.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <DirectXMath.h>
#include <DirectXCollision.h>

#include <algorithm>
#include <array>
#include <bitset>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#pragma comment(lib, "dwrite.lib")

namespace hs
{
namespace renderer_detail
{

using Microsoft::WRL::ComPtr;

constexpr std::uint32_t kFrameCount = 3;
// Square CSM cascade tile; the shadow atlas holds 2x2 tiles.
[[nodiscard]] constexpr std::uint32_t CsmShadowResolution(std::uint32_t requested) noexcept
{ return std::clamp(requested, 1024u, 2048u); }
constexpr auto &kEnvironmentMaterialNames = render_data::kEnvironmentMaterialNames;
constexpr auto &kAuthoredMaterialNames = render_data::kAuthoredMaterialNames;
constexpr auto &kCharacterMaterialNames = render_data::kCharacterMaterialNames;
constexpr auto kResidentMaterialCount = kAuthoredMaterialNames.size() + kCharacterMaterialNames.size();
constexpr auto kTerrainMaterialOrdinal = render_data::kTerrainMaterialOrdinal;
[[nodiscard]] constexpr bool EnvironmentGeometryCutout(std::size_t ordinal) noexcept
{
    const auto name = kEnvironmentMaterialNames[ordinal];
    return name.starts_with("trunk_") || name == "pine_field" || name == "birch_field";
}
constexpr std::uint32_t kVisibilityVariantCount = static_cast<std::uint32_t>(kResidentMaterialCount + 1);
constexpr std::uint32_t kParticleCount = 10'000;
constexpr std::uint32_t kParticleDrawBinCount = 9; // sprite, seven atlas meshes, legacy shell
constexpr std::uint32_t kUiWidth = 1'920;
constexpr std::uint32_t kUiHeight = 1'080;
constexpr std::uint32_t kPostTextureDescriptorCount = 10;
constexpr std::uint32_t kCharacterDescriptorCount = 3;
constexpr std::uint32_t kMonsterPbrDescriptorCount = 5;
constexpr std::uint32_t kEnvironmentTextureCount = render_data::kEnvironmentResidentTextureCount;
constexpr std::uint32_t kEnvironmentDescriptorCount = 23;
constexpr std::array<DXGI_FORMAT, kPostTextureDescriptorCount> kPostTextureSrvFormats{
    DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R16G16_SNORM, DXGI_FORMAT_R32_UINT,
    DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT,
    DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_R16G16_FLOAT,
    DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT,
    DXGI_FORMAT_B8G8R8A8_UNORM};
constexpr std::array<D3D12_SRV_DIMENSION, kCharacterDescriptorCount> kCharacterSrvDimensions{
    D3D12_SRV_DIMENSION_TEXTURE2DARRAY, D3D12_SRV_DIMENSION_TEXTURE2DARRAY,
    D3D12_SRV_DIMENSION_TEXTURE2DARRAY};
constexpr std::array<DXGI_FORMAT, kCharacterDescriptorCount> kCharacterSrvFormats{
    DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8_UNORM};
constexpr std::array<D3D12_SRV_DIMENSION, kMonsterPbrDescriptorCount> kMonsterPbrSrvDimensions{
    D3D12_SRV_DIMENSION_TEXTURE2D, D3D12_SRV_DIMENSION_TEXTURE2D,
    D3D12_SRV_DIMENSION_TEXTURE2D, D3D12_SRV_DIMENSION_TEXTURE2DARRAY,
    D3D12_SRV_DIMENSION_TEXTURE2DARRAY};
constexpr std::array<DXGI_FORMAT, kMonsterPbrDescriptorCount> kMonsterPbrSrvFormats{
    DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM,
    DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM,
    DXGI_FORMAT_R8G8B8A8_UNORM};
constexpr std::array<D3D12_SRV_DIMENSION, kEnvironmentDescriptorCount> kEnvironmentSrvDimensions{
    D3D12_SRV_DIMENSION_TEXTURE2DARRAY, D3D12_SRV_DIMENSION_TEXTURE2DARRAY,
    D3D12_SRV_DIMENSION_TEXTURE2DARRAY, D3D12_SRV_DIMENSION_TEXTURE2DARRAY,
    D3D12_SRV_DIMENSION_TEXTURE2D,
    D3D12_SRV_DIMENSION_TEXTURE2DARRAY, D3D12_SRV_DIMENSION_TEXTURE2DARRAY,
    D3D12_SRV_DIMENSION_TEXTURE2DARRAY, D3D12_SRV_DIMENSION_TEXTURE2DARRAY,
    D3D12_SRV_DIMENSION_TEXTURE2DARRAY, D3D12_SRV_DIMENSION_TEXTURE2DARRAY,
    D3D12_SRV_DIMENSION_TEXTURE2DARRAY, D3D12_SRV_DIMENSION_TEXTURE2DARRAY,
    D3D12_SRV_DIMENSION_TEXTURE2DARRAY, D3D12_SRV_DIMENSION_TEXTURE2DARRAY,
    D3D12_SRV_DIMENSION_TEXTURE2DARRAY, D3D12_SRV_DIMENSION_TEXTURE2DARRAY,
    D3D12_SRV_DIMENSION_TEXTURE2DARRAY, D3D12_SRV_DIMENSION_TEXTURE2DARRAY,
    D3D12_SRV_DIMENSION_TEXTURE2DARRAY, D3D12_SRV_DIMENSION_TEXTURE2DARRAY,
    D3D12_SRV_DIMENSION_TEXTURE2D, D3D12_SRV_DIMENSION_TEXTURE2D};
constexpr std::array<DXGI_FORMAT, kEnvironmentDescriptorCount> kEnvironmentSrvFormats{
    DXGI_FORMAT_BC7_UNORM, DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC5_UNORM,
    DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT,
    DXGI_FORMAT_BC7_UNORM_SRGB, DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC5_UNORM,
    DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC7_UNORM_SRGB, DXGI_FORMAT_BC5_UNORM,
    DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC7_UNORM_SRGB,
    DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC4_UNORM, DXGI_FORMAT_BC7_UNORM_SRGB,
    DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC4_UNORM, DXGI_FORMAT_R32G32B32A32_FLOAT,
    DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R16G16_FLOAT};
constexpr std::uint32_t kVfxGradientDescriptorCount = 1;
constexpr std::uint32_t kCharacterTextureSize = 2'048;
constexpr std::uint32_t kBaseTextureDescriptorCount =
    kPostTextureDescriptorCount + kCharacterDescriptorCount + kMonsterPbrDescriptorCount +
    kEnvironmentDescriptorCount + kVfxGradientDescriptorCount + 1 + 3 + 3 + 3 + 2 + 3 + 2;
constexpr std::uint32_t kBloomTextureDescriptorOffset = kBaseTextureDescriptorCount - 5;
constexpr std::uint32_t kTemporalTextureDescriptorOffset = kBaseTextureDescriptorCount - 2;
constexpr std::uint32_t kToneMapInputDescriptorOffset = kBaseTextureDescriptorCount;
constexpr std::uint32_t kFxaaInputDescriptorOffset =
    kToneMapInputDescriptorOffset + kPostTextureDescriptorCount;
constexpr std::uint32_t kMaterialTextureDescriptorOffset =
    kBaseTextureDescriptorCount + 2 * kPostTextureDescriptorCount;
constexpr std::uint32_t kMaterialTextureDescriptorCount =
    static_cast<std::uint32_t>(kAuthoredMaterialNames.size() * render_data::kMaterialTextureSlots);
constexpr std::uint32_t kGeometryPageCapacity = render_data::kGeometryPageCapacity;
constexpr std::uint32_t kGeometryBuffersPerPage = render_data::kGeometryBuffersPerPage;
constexpr std::uint32_t kTerrainPageDescriptorOffset = kMaterialTextureDescriptorOffset + kMaterialTextureDescriptorCount;
constexpr std::uint32_t kTerrainPagePlaneCapacity = HS_TERRAIN_PAGE_PLANE_CAPACITY;
static_assert(kTerrainPagePlaneCapacity == 3 * render_data::kTerrainSurfaceMaxTiles);
static_assert(render_data::kTerrainSurfacePageMips <= HS_TERRAIN_REQUEST_MIP_BITS);
constexpr std::uint32_t kTerrainPageDescriptorCount = HS_TERRAIN_DESCRIPTOR_COUNT;
constexpr std::uint32_t kGeometryDescriptorOffset = kTerrainPageDescriptorOffset + kTerrainPageDescriptorCount;
constexpr std::uint32_t kGeometryDescriptorCount =
    1 + kGeometryPageCapacity * kGeometryBuffersPerPage;
constexpr std::uint32_t kSurfaceDescriptorOffset =
    kGeometryDescriptorOffset + kGeometryDescriptorCount;
constexpr std::uint32_t kSurfaceDescriptorCount = 4;
constexpr std::uint32_t kVisibilitySrvDescriptorOffset =
    kSurfaceDescriptorOffset + kSurfaceDescriptorCount;
constexpr std::uint32_t kVisibilitySrvDescriptorCount = 14;
constexpr std::uint32_t kVisibilityUavDescriptorOffset =
    kVisibilitySrvDescriptorOffset + kVisibilitySrvDescriptorCount;
constexpr std::uint32_t kVisibilityUavDescriptorCount = 14;
constexpr std::uint32_t kMaterialParameterDescriptorOffset =
    kVisibilityUavDescriptorOffset + kVisibilityUavDescriptorCount;
constexpr std::uint32_t kViewDescriptorOffset = kMaterialParameterDescriptorOffset + 1;
constexpr std::uint32_t kViewDescriptorCount = 5;
constexpr std::uint32_t kCharacterBindingDescriptorOffset = kViewDescriptorOffset + kViewDescriptorCount;
constexpr std::uint32_t kProbeDescriptorOffset = kCharacterBindingDescriptorOffset + 1;
constexpr std::uint32_t kLightListDescriptorOffset = kProbeDescriptorOffset + ProbeSrvCount;
constexpr std::uint32_t kVirtualShadowDescriptorOffset = kLightListDescriptorOffset + kLightListResourceCount;
constexpr std::uint32_t kLocalProbeDescriptorOffset = kVirtualShadowDescriptorOffset + kVirtualShadowDescriptorCount;
constexpr std::uint32_t kVolumetricDescriptorOffset = kLocalProbeDescriptorOffset + kLocalProbeSrvCount;
constexpr std::uint32_t kHlodDescriptorOffset = kVolumetricDescriptorOffset + kVolumetricFrameDescriptorCount;
constexpr std::uint32_t kLocalShadowDescriptorOffset = kHlodDescriptorOffset + kHlodExportDescriptorCount;
constexpr std::uint32_t kTextureFeedbackDescriptorOffset = kLocalShadowDescriptorOffset + kLocalShadowDescriptorCount;
constexpr std::uint32_t kVfxScreenReadDescriptorOffset = kTextureFeedbackDescriptorOffset + kTextureFeedbackDescriptorCount;
constexpr std::uint32_t kEntitySurfaceNoiseDescriptorOffset = kVfxScreenReadDescriptorOffset + 1;
constexpr std::uint32_t kDecalSurfaceDescriptorOffset = kEntitySurfaceNoiseDescriptorOffset + 1;
constexpr std::uint32_t kLayeredTranslucencyDescriptorOffset = kDecalSurfaceDescriptorOffset + kDecalSurfaceDescriptorCount;
constexpr std::uint32_t kViewSkinDescriptorOffset = kLayeredTranslucencyDescriptorOffset + kLayeredTranslucencyDescriptorsPerFrame;
// Previous scene, view skin and contact map for scene draws, then the same table shape for ribbons.
constexpr std::uint32_t kTextureDescriptorCount = kViewSkinDescriptorOffset + 6;
struct VolumetricFrameInputCopy { std::uint32_t target, source, count; };

// Native latency token for the Main view, advanced in this order by
// BeginInputFrame, InputSampled and SimulationCompleted; presenting Main or
// shutting down returns it to Idle.
enum class NativeInputPhase : std::uint8_t
{
    Idle,
    InputBegun,
    InputSampled,
    SimulationCompleted,
};
constexpr std::array kVolumetricFrameInputCopies{
    VolumetricFrameInputCopy{kVolumetricGradientOffset, kPostTextureDescriptorCount + kCharacterDescriptorCount +
        kMonsterPbrDescriptorCount + kEnvironmentDescriptorCount, VmExternalCountGradient},
    VolumetricFrameInputCopy{kVolumetricLightOffset, kLightListDescriptorOffset, VmExternalCountLight},
    VolumetricFrameInputCopy{kVolumetricShadowOffset, kVirtualShadowDescriptorOffset, VmExternalCountShadow},
    VolumetricFrameInputCopy{kVolumetricLocalShadowOffset, kLocalShadowDescriptorOffset, VmExternalCountLocalShadow}};
constexpr std::uint32_t kArcherGeometryPage =
    static_cast<std::uint32_t>(kEnvironmentMaterialNames.size() * render_data::kEnvironmentGeometryLodCount);
constexpr std::uint32_t kMonsterGeometryPage = kArcherGeometryPage + 1;
constexpr std::size_t kGpuVisibilityBucketCount = kMonsterGeometryPage + 18;
constexpr std::size_t kGpuVisibilityViewCount = 4; // Camera and three light cascades.
constexpr std::uint32_t kProjectileGeometryPage = kMonsterGeometryPage + 6;
constexpr std::uint32_t kProceduralGeometryPage = kProjectileGeometryPage + 1;
constexpr std::uint32_t kMonsterReducedGeometryPage = kProceduralGeometryPage + 1;
constexpr std::uint32_t kMonsterReducedGeometryPageCount = 12;
constexpr std::uint32_t kClusterGeometryPageBegin = kMonsterReducedGeometryPage + kMonsterReducedGeometryPageCount;
static_assert(kClusterGeometryPageBegin < kGeometryPageCapacity);
// Every slot below kClusterGeometryPageBegin is a startup page with a fixed
// owner; cluster slots are physical pages the hierarchy streams in and out.
enum class GeometryPageRange : std::uint8_t
{
    Environment,
    Archer,
    Monster,
    Projectile,
    Procedural,
    MonsterReduced,
    Cluster,
};
constexpr GeometryPageRange GeometryPageRangeOf(std::uint32_t page_slot) noexcept
{
    if (page_slot < kArcherGeometryPage) return GeometryPageRange::Environment;
    if (page_slot == kArcherGeometryPage) return GeometryPageRange::Archer;
    if (page_slot < kProjectileGeometryPage) return GeometryPageRange::Monster;
    if (page_slot == kProjectileGeometryPage) return GeometryPageRange::Projectile;
    if (page_slot == kProceduralGeometryPage) return GeometryPageRange::Procedural;
    if (page_slot < kClusterGeometryPageBegin) return GeometryPageRange::MonsterReduced;
    return GeometryPageRange::Cluster;
}
static_assert(render_data::kMaterialTextureSlots == 6);
static_assert(kVisibilityVariantCount == 24);
constexpr std::uint32_t kVfxDistortionDescriptorOffset =
    kPostTextureDescriptorCount + kCharacterDescriptorCount +
    kMonsterPbrDescriptorCount + kEnvironmentDescriptorCount +
    kVfxGradientDescriptorCount + 1 + 2 + 1 + 3;
constexpr std::uint32_t kDistortionRtvOffset = 13;
constexpr std::uint32_t kBloomRtvOffset = kDistortionRtvOffset + kFrameCount;
constexpr std::uint32_t kTemporalRtvOffset = kBloomRtvOffset + 3 * kFrameCount;
constexpr std::uint32_t kSurfaceHistoryRtvOffset = kTemporalRtvOffset + 2;
constexpr std::uint32_t kVisibilityRtvOffset = kSurfaceHistoryRtvOffset + 1;
constexpr std::uint32_t kMaterialSidecarRtvOffset = kVisibilityRtvOffset + 2;
constexpr std::uint32_t kViewRtvOffset = kMaterialSidecarRtvOffset + 2;
constexpr std::uint32_t kViewRtvCount = 2;
constexpr std::uint32_t kLightingAuxRtvOffset = kViewRtvOffset + kViewRtvCount;
constexpr std::uint32_t kLightingAuxRtvCount = 2;
constexpr std::uint32_t kUiRtvOffset = kLightingAuxRtvOffset + kLightingAuxRtvCount;
constexpr std::uint32_t kRtvBankStride = kUiRtvOffset + 1;
constexpr std::array<std::string_view, 25> kRenderPassNames{
    "Scene Buffer Upload", "GPU Particle Spawn/Update", "3-cascade Directional Shadow",
    "Static Visibility", "GBuffer+Depth", "Lighting.Deferred", "VFX Distortion Vectors",
    "Forward Transparent/OIT", "OIT Composite", "Temporal Resolve", "Bloom Half Extract",
    "Bloom Quarter Downsample", "Bloom Half Upsample", "Bloom", "ToneMap",
    "Reserved", "FXAA", "Game UI", "Depth Pyramid", "Visibility Retest",
    "GBuffer Retest", "Final Depth Pyramid", "Skin Cache", "UI Draw", "Temporal Initialization"};
constexpr DXGI_FORMAT kBackBufferFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr DXGI_FORMAT kDepthFormat = DXGI_FORMAT_D32_FLOAT;

#if defined(HS_DEVELOPMENT_TOOLS)
constexpr std::array<const char *, 8> kDebugSkillNames{
    "관통 사격", "다중 사격", "충전 사격", "폭발 화살",
    "도탄 화살", "화살비", "덫", "후퇴 사격"};
constexpr std::array<std::array<const char *, 8>, 8> kDebugUpgradeNames{{
    {{"후속 화살", "사거리 끝 분열", "관통 출혈", "피해 궤적",
      "관통 연쇄 사격", "적 밀어 정렬", "화상 전달", "빠른 재사용"}},
    {{"2차 부채", "적중 분열", "추가 관통", "후방 사격",
      "출혈 부채", "화상 전달", "근거리 집중 사격", "빗나감 재추적"}},
    {{"과충전 폭발", "빠른 충전", "이동 충전", "관통 감쇠 제거",
      "완전 충전 출혈", "관통 분열", "화상 폭발", "다중 처치 쿨타임 회수"}},
    {{"재폭발", "소형 폭탄", "파편 폭발", "화상 지대",
      "출혈 연쇄 폭발", "폭발 흡인", "액티브 연계 표식", "빠른 재사용"}},
    {{"귀환 도탄", "분기 도탄", "출혈 도탄 연장", "화상 전달",
      "처치 소형 화살", "처치 연쇄 갱신", "귀환 쿨타임 회수", "빠른 재사용"}},
    {{"2차 화살비", "첫 타격 흡인", "반복 적중 출혈", "화상 지대",
      "추적 화살", "둔화 지대", "처치 추적 화살", "추가 타격과 둔화"}},
    {{"연속 덫", "착지 둔화", "덫 재활성", "출혈 덫",
      "화상 덫", "흡인 덫", "액티브 연계 표식", "처치 덫"}},
    {{"세 갈래 사격", "출발점 덫", "둔화 궤적", "출혈 추적 화살",
      "착지 충격", "다음 스킬 쿨타임 회수", "다중 적중 회복", "추가 후퇴"}}
}};
constexpr std::array<const char *, 20> kDebugRelicNames{
     "피의 회복", "번지는 불꽃", "한기 폭발", "피와 불", "팔방 사격", "추격 본능",
     "잔상 사격", "연계 숙련", "교차 사격", "충격 반격", "위기 회복", "경험의 파동",
     "Projectile Cadence", "Pre-Damage Guard", "Slow Synergy", "Area Resonance",
     "Boss Pressure", "Hit Streak", "Pickup Reward", "Low-Health Survival"};
constexpr std::array<const char *, 6> kDebugStatNames{
    "최대 체력", "이동속도", "공격력", "공격속도", "쿨타임 감소", "자석 반경"};
#endif

using Vertex = SkinnedVertex;

#define HS_STATIC_VISIBILITY_NATIVE
#include "../../../Content/Shaders/static_visibility_abi.hlsli"
#undef HS_STATIC_VISIBILITY_NATIVE

struct HzbLevelLayout
{
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint64_t offset{};
};

struct HzbLayout
{
    std::array<HzbLevelLayout, 16> levels{};
    std::uint32_t count{};
    std::uint64_t elements{};
};

[[nodiscard]] inline HzbLayout MakeHzbLayout(std::uint32_t width,
                                             std::uint32_t height) noexcept
{
    HzbLayout layout;
    width = std::max(width, 1u);
    height = std::max(height, 1u);
    while (layout.count < layout.levels.size())
    {
        auto &level = layout.levels[layout.count++];
        level = {width, height, layout.elements};
        layout.elements += static_cast<std::uint64_t>(width) * height;
        if (width == 1 && height == 1) break;
        width = std::max((width + 1u) / 2u, 1u);
        height = std::max((height + 1u) / 2u, 1u);
    }
    return layout;
}

struct alignas(16) GpuFresnelShell
{
    std::array<float, 16> current_transform{};
    std::array<float, 16> previous_transform{};
    DirectX::XMFLOAT4 color{};
    DirectX::XMFLOAT4 geometry{}; // Footprint radius, source progress, elapsed seconds, HDR.
    DirectX::XMFLOAT4 motion{};   // Rate, amplitude, inset fraction, crown rotation Hz.
    DirectX::XMFLOAT4 signature{}; // Transition Fresnel power.
    DirectX::XMUINT4 metadata{};  // Kind, sector count, end crack, gradient row.
    DirectX::XMUINT4 identity{};  // Render-instance and effect stable IDs, split low/high.
};
static_assert(sizeof(GpuFresnelShell) == 224);

// One immutable resident page. The auxiliary buffer packs refs, local triangles,
// then canonical remap; offsets are bytes. A missing page resolves its resident
// fallback before constructing draw records or touching GPU resources.
struct GeometryPageGpu
{
    AssetId source_asset{};
    std::string source_product;
    std::array<std::byte, 32> source_digest{};
    AllocationResource storage;
    std::array<std::uint64_t,4> offsets{}, sizes{};
    ResidencyTicket residency;
    D3D12_VERTEX_BUFFER_VIEW vertex_view{};
    D3D12_INDEX_BUFFER_VIEW index_view{};
    std::uint32_t raster_index_offset{};
    std::uint32_t vertex_count{};
    std::uint32_t index_count{};
    std::uint32_t meshlet_count{};
    std::uint32_t triangle_offset{};
    std::uint32_t remap_offset{};
    std::uint32_t page_slot{UINT32_MAX};
    std::uint32_t fallback_page_slot{UINT32_MAX};
    std::uint32_t generation{1};
    render_data::GeometryMetadata metadata;
    std::vector<render_data::GeometrySubmesh> submeshes;

    void Reset() noexcept
    {
        storage.Reset(); offsets={}; sizes={};
        residency = {};
        vertex_view = {}; index_view = {};
        raster_index_offset = 0;
        vertex_count = index_count = meshlet_count = triangle_offset = remap_offset = 0;
        page_slot = fallback_page_slot = UINT32_MAX;
        generation = 1;
        metadata = {};
        submeshes.clear();
        source_asset = {}; source_product.clear(); source_digest = {};
    }
};
struct EnvironmentMeshGpu : GeometryPageGpu
{
    float bounding_radius{};
};

struct GeometryPageDescriptorCache
{
    struct View
    {
        std::uint64_t offset{}, size{};
    };
    ComPtr<ID3D12Resource> resource_owner;
    std::array<View, kGeometryBuffersPerPage> views{};
    std::uint32_t resolved_page_slot{UINT32_MAX};
    bool valid{};
};

struct GeometryPageDescriptorBank
{
    std::array<GeometryPageDescriptorCache, kGeometryPageCapacity> pages{};
    mutable bool publish_dirty{true};
};

struct MonsterAsset : GeometryPageGpu
{
    std::vector<render_data::CharacterMaterialBinding> owned_material_bindings;
    std::vector<render_data::GeometryMetadata> owned_geometry_lods;
    std::vector<render_data::CharacterIntervalBound> owned_interval_bounds;
    std::span<const render_data::CharacterMaterialBinding> material_bindings;
    std::uint32_t bone_count{};
    std::uint32_t material_count{};
    float ground_offset{};
    std::uint32_t skin_offset{};
    std::array<DirectX::XMUINT4, static_cast<std::size_t>(CharacterAnimationClip::Count)> clip_meta{};
#if defined(HS_DEVELOPMENT_TOOLS)
    std::array<float, static_cast<std::size_t>(CharacterAnimationClip::Count)> clip_durations{};
#endif
    std::array<std::byte,32> skeleton_binding{};
    std::uint32_t deformation_flags{};
    std::span<const render_data::GeometryMetadata> geometry_lods;
    std::span<const render_data::CharacterIntervalBound> interval_bounds;
    std::array<std::size_t, static_cast<std::size_t>(CharacterAnimationClip::Count)> interval_clip_offsets{};
    std::size_t interval_rows_per_lod{};
    std::array<double, 3> interval_maximum_extent{};
    bool interval_lookup_valid{};

    void PrepareIntervalLookup() noexcept
    {
        interval_lookup_valid = false;
        interval_clip_offsets = {};
        interval_rows_per_lod = 0;
        interval_maximum_extent = {};
        if (!bone_count || geometry_lods.empty() || geometry_lods.size() > 3) return;
        bool gap{};
        for (std::size_t clip = 0; clip < clip_meta.size(); ++clip)
        {
            const auto &meta = clip_meta[clip];
            interval_clip_offsets[clip] = interval_rows_per_lod;
            if (!meta.y) { gap = true; continue; }
            if (gap || meta.y < 2 || meta.w != bone_count ||
                interval_rows_per_lod > UINT32_MAX / bone_count ||
                meta.x != interval_rows_per_lod * bone_count ||
                interval_rows_per_lod > interval_bounds.size() ||
                meta.y > interval_bounds.size() - interval_rows_per_lod)
                return;
            interval_rows_per_lod += meta.y;
        }
        if (interval_rows_per_lod == 0 ||
            interval_rows_per_lod > interval_bounds.size() / geometry_lods.size() ||
            interval_rows_per_lod * geometry_lods.size() != interval_bounds.size()) return;
        for (std::size_t lod = 0; lod < geometry_lods.size(); ++lod)
        {
            if (geometry_lods[lod].lod != lod) return;
            for (std::size_t clip = 0; clip < clip_meta.size(); ++clip)
                for (std::uint32_t frame = 0; frame < clip_meta[clip].y; ++frame)
                {
                    const auto &bound = interval_bounds[lod * interval_rows_per_lod +
                        interval_clip_offsets[clip] + frame];
                    if (bound.lod != lod || static_cast<std::size_t>(bound.clip) != clip ||
                        bound.frame != frame) return;
                    for (std::size_t axis = 0; axis < 3; ++axis)
                    {
                        if (!std::isfinite(bound.minimum[axis]) ||
                            !std::isfinite(bound.maximum[axis]) ||
                            bound.minimum[axis] > bound.maximum[axis]) return;
                        interval_maximum_extent[axis] = std::max(interval_maximum_extent[axis],
                            std::max(std::abs(double(bound.minimum[axis])),
                                std::abs(double(bound.maximum[axis]))));
                    }
                }
        }
        interval_lookup_valid = true;
    }

    [[nodiscard]] const render_data::CharacterIntervalBound *IntervalBound(
        std::uint16_t lod, CharacterAnimationClip clip, std::uint32_t frame) const noexcept
    {
        const auto clip_index = static_cast<std::size_t>(clip);
        if (!interval_lookup_valid || lod >= geometry_lods.size() ||
            clip_index >= clip_meta.size() || frame >= clip_meta[clip_index].y) return nullptr;
        return &interval_bounds[std::size_t(lod) * interval_rows_per_lod +
            interval_clip_offsets[clip_index] + frame];
    }

    void Reset() noexcept
    {
        GeometryPageGpu::Reset(); material_bindings = {}; geometry_lods = {}; interval_bounds = {};
        owned_material_bindings.clear(); owned_geometry_lods.clear(); owned_interval_bounds.clear();
        bone_count=material_count=skin_offset=deformation_flags=0; ground_offset=0;
        clip_meta={}; skeleton_binding={}; interval_clip_offsets={};
#if defined(HS_DEVELOPMENT_TOOLS)
        clip_durations={};
#endif
        interval_rows_per_lod=0; interval_maximum_extent={}; interval_lookup_valid=false;
    }
};

struct FrameConstants
{
    DirectX::XMFLOAT4X4 view_projection;
    DirectX::XMFLOAT4X4 previous_view_projection;
    DirectX::XMFLOAT4 temporal_options;
    DirectX::XMFLOAT4 camera_time;
    DirectX::XMFLOAT4 light_direction_intensity;
    DirectX::XMFLOAT4 light_color;
    DirectX::XMFLOAT4 screen_size;
    DirectX::XMFLOAT4 camera_forward_softness;
    DirectX::XMFLOAT4X4 shadow_view_projection[3];
    DirectX::XMFLOAT4 shadow_atlas_scale_offset[3];
    DirectX::XMFLOAT4 shadow_atlas_texel_size;
    DirectX::XMUINT4 monster_asset_meta[6];
    DirectX::XMUINT4 monster_clip_meta[6][static_cast<std::size_t>(CharacterAnimationClip::Count)];
    DirectX::XMFLOAT4 render_options;
    DirectX::XMUINT4 particle_options;
    DirectX::XMFLOAT4 grass_benders[32];
    DirectX::XMUINT4 grass_bender_count;
    DirectX::XMUINT4 authored_particle_clock;
    DirectX::XMUINT4 vfx_decal_count;
    DirectX::XMUINT4 skin_cache_options;
    DirectX::XMFLOAT4X4 inverse_view_projection;
    DirectX::XMFLOAT4X4 current_unjittered_view_projection;
    DirectX::XMFLOAT4X4 previous_unjittered_view_projection;
    DirectX::XMFLOAT4 surface_view_origin;
    DirectX::XMFLOAT4 surface_jitter_uv;
    DirectX::XMFLOAT4 lod_view_right, lod_view_up, lod_view_forward;
    DirectX::XMFLOAT4 lod_projection, lod_options;
    DirectX::XMUINT4 lod_clock;
    std::array<DirectX::XMUINT4, 4> material_parameter_bases;
    std::array<DirectX::XMUINT4, 4> material_varying_masks;
    DirectX::XMUINT4 material_sidecar_offsets[2];
    DirectX::XMUINT4 material_sidecar_info;
    DirectX::XMFLOAT4 output_size;
    DirectX::XMFLOAT4 post_options;
    DirectX::XMFLOAT4 material_quality_options;
    DirectX::XMFLOAT4 display_options;
    DirectX::XMFLOAT4X4 inverse_unjittered_view_projection;
    DirectX::XMFLOAT4 lighting_options;
    std::array<DirectX::XMUINT4, 2> character_material_parameter_bases;
    std::array<DirectX::XMUINT4, 2> character_material_varying_masks;
    DirectX::XMFLOAT4 probe_options;
    std::array<DirectX::XMFLOAT4, 32> previous_grass_benders;
    DirectX::XMFLOAT4 previous_grass_state;
    DirectX::XMUINT4 scene_table_bounds;
    DirectX::XMFLOAT4 grass_bender_grid;
    std::array<DirectX::XMUINT4, 16> grass_bender_masks;
    DirectX::XMFLOAT4 previous_grass_bender_grid;
    std::array<DirectX::XMUINT4, 16> previous_grass_bender_masks;
    DirectX::XMFLOAT4 particle_terrain;
    DirectX::XMFLOAT4X4 previous_instance_unjittered_view_projection;
    DirectX::XMFLOAT4 ripple_grid;
    std::array<DirectX::XMUINT4, 16> ripple_masks;
    std::array<DirectX::XMFLOAT4, kWaterRippleCapacity> ripples;
    DirectX::XMFLOAT4 contact_body;
    DirectX::XMFLOAT4 contact_scale;
    DirectX::XMFLOAT4 contact_step;
    DirectX::XMINT4 contact_window;
};

constexpr std::uint32_t kDisabledVolumetricConstantsOffset = (sizeof(FrameConstants) + 255u) & ~255u;
constexpr std::uint32_t kDisabledVolumetricConstantsSize = (sizeof(VolumetricConstants) + 255u) & ~255u;
constexpr std::uint32_t kInstanceDataOffset =
    kDisabledVolumetricConstantsOffset + kDisabledVolumetricConstantsSize;
static_assert(sizeof(FrameConstants) == 4400 && sizeof(FrameConstants) <= D3D12_REQ_CONSTANT_BUFFER_ELEMENT_COUNT * 16);
static_assert(offsetof(FrameConstants, screen_size) == 192);
static_assert(offsetof(FrameConstants, lod_clock) == 1968);
static_assert(offsetof(FrameConstants, output_size) == 2160);
static_assert(offsetof(FrameConstants, probe_options) == 2368);
static_assert(offsetof(FrameConstants, previous_grass_benders) == 2384);
static_assert(offsetof(FrameConstants, previous_grass_state) == 2896);
static_assert(offsetof(FrameConstants, scene_table_bounds) == 2912);
static_assert(offsetof(FrameConstants, grass_bender_grid) == 2928);
static_assert(offsetof(FrameConstants, grass_bender_masks) == 2944);
static_assert(offsetof(FrameConstants, previous_grass_bender_grid) == 3200);
static_assert(offsetof(FrameConstants, previous_grass_bender_masks) == 3216);
static_assert(offsetof(FrameConstants, particle_terrain) == 3472);
static_assert(offsetof(FrameConstants, previous_instance_unjittered_view_projection) == 3488);

struct GpuParticle
{
    DirectX::XMFLOAT4 position_life;
    DirectX::XMFLOAT4 initial_position_spawn_time;
    DirectX::XMFLOAT4 initial_velocity_max_life;
    DirectX::XMFLOAT4 start_color;
    DirectX::XMFLOAT4 end_color;
    DirectX::XMFLOAT4 size_rotation;
    DirectX::XMFLOAT4 physics_metadata;
    DirectX::XMFLOAT4 current_velocity_drag;
    DirectX::XMFLOAT4 collision_material;
    DirectX::XMUINT4 authored;
};
static_assert(sizeof(GpuParticle) == 160);

struct GpuParticleSpawnCommand
{
    DirectX::XMFLOAT4 position_lifetime_min;
    DirectX::XMFLOAT4 direction_lifetime_max;
    DirectX::XMFLOAT4 shape_extent_speed_min;
    DirectX::XMFLOAT4 speed_cone_gravity_stretch;
    DirectX::XMFLOAT4 start_color;
    DirectX::XMFLOAT4 end_color;
    DirectX::XMFLOAT4 size_range;
    DirectX::XMFLOAT4 rotation_range;
    DirectX::XMUINT4 modes;
    DirectX::XMUINT4 metadata;
    DirectX::XMFLOAT4 current_velocity_drag;
    DirectX::XMFLOAT4 collision_material;
    DirectX::XMUINT4 authored;
};
static_assert(sizeof(GpuParticleSpawnCommand) == 208);


#define HS_UI_DRAW_NATIVE
#include "../../../Content/Shaders/ui_draw_abi.hlsli"
#undef HS_UI_DRAW_NATIVE

struct UiTextLayout
{
    struct CachedQuad { UiQuad quad; std::uint32_t page{}; };
    std::string utf8;
    UiModel::Kind kind{};
    float font_size{}, width{}, height{};
    ComPtr<IDWriteTextLayout> layout;
    std::vector<CachedQuad> quads;
    D2D1_RECT_F clip{};
    float origin_x{}, origin_y{}, scale{}, offset_x{}, offset_y{};
    bool quads_valid{};
};

struct UiAtlasPage
{
    AllocationResource buffer;
    std::uint32_t used{}, capacity{};
};

struct UiGlyph
{
    ComPtr<IDWriteFontFace> face;
    RECT bounds{};
    std::uint32_t page{}, offset{};
};

struct UiBatch
{
    std::uint32_t page{}, first{}, count{};
};

[[nodiscard]] inline D3D12_RESOURCE_DESC BufferDescription(std::uint64_t size,
                                                    D3D12_RESOURCE_FLAGS flags =
                                                        D3D12_RESOURCE_FLAG_NONE)
{
    D3D12_RESOURCE_DESC description{};
    description.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    description.Alignment = 0;
    description.Width = size;
    description.Height = 1;
    description.DepthOrArraySize = 1;
    description.MipLevels = 1;
    description.Format = DXGI_FORMAT_UNKNOWN;
    description.SampleDesc = {1, 0};
    description.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    description.Flags = flags;
    return description;
}

[[nodiscard]] inline D3D12_HEAP_PROPERTIES HeapProperties(D3D12_HEAP_TYPE type)
{
    D3D12_HEAP_PROPERTIES properties{};
    properties.Type = type;
    properties.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    properties.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    properties.CreationNodeMask = 1;
    properties.VisibleNodeMask = 1;
    return properties;
}

[[nodiscard]] inline std::string Utf8(std::wstring_view text)
{
    if (text.empty()) return {};
    const auto size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
                                          static_cast<int>(text.size()), nullptr, 0,
                                          nullptr, nullptr);
    if (size <= 0) return {};
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
                        static_cast<int>(text.size()), result.data(), size,
                        nullptr, nullptr);
    return result;
}

[[nodiscard]] inline Result ReadBinary(const std::filesystem::path &path,
                                       std::vector<std::byte> &bytes,
                                       std::optional<std::uint64_t> expected_bytes = std::nullopt)
{
    StartupOperationScope timing(RendererStartupOperation::CheckedBinaryRead);
    return ReadCheckedBinary(path, bytes, expected_bytes);
}

[[nodiscard]] inline Result ReadBinary(const RendererAssetSource &source,
                                       std::vector<std::byte> &bytes,
                                       std::optional<std::uint64_t> expected_bytes = std::nullopt)
{
    StartupOperationScope timing(RendererStartupOperation::CheckedBinaryRead);
    return source.Read(bytes, expected_bytes);
}

struct DdsHeaderDx10
{
    DXGI_FORMAT format;
    D3D12_RESOURCE_DIMENSION dimension;
    std::uint32_t misc_flag;
    std::uint32_t array_size;
    std::uint32_t misc_flags2;
};

constexpr std::array<Vertex, 36> kCubeVertices = {
    Vertex{{-0.5f, -0.5f, -0.5f}, {0, 0, -1}}, Vertex{{0.5f, 0.5f, -0.5f}, {0, 0, -1}},
    Vertex{{0.5f, -0.5f, -0.5f}, {0, 0, -1}},  Vertex{{-0.5f, -0.5f, -0.5f}, {0, 0, -1}},
    Vertex{{-0.5f, 0.5f, -0.5f}, {0, 0, -1}},  Vertex{{0.5f, 0.5f, -0.5f}, {0, 0, -1}},
    Vertex{{-0.5f, -0.5f, 0.5f}, {0, 0, 1}},   Vertex{{0.5f, -0.5f, 0.5f}, {0, 0, 1}},
    Vertex{{0.5f, 0.5f, 0.5f}, {0, 0, 1}},     Vertex{{-0.5f, -0.5f, 0.5f}, {0, 0, 1}},
    Vertex{{0.5f, 0.5f, 0.5f}, {0, 0, 1}},     Vertex{{-0.5f, 0.5f, 0.5f}, {0, 0, 1}},
    Vertex{{-0.5f, -0.5f, -0.5f}, {-1, 0, 0}}, Vertex{{-0.5f, -0.5f, 0.5f}, {-1, 0, 0}},
    Vertex{{-0.5f, 0.5f, 0.5f}, {-1, 0, 0}},   Vertex{{-0.5f, -0.5f, -0.5f}, {-1, 0, 0}},
    Vertex{{-0.5f, 0.5f, 0.5f}, {-1, 0, 0}},   Vertex{{-0.5f, 0.5f, -0.5f}, {-1, 0, 0}},
    Vertex{{0.5f, -0.5f, -0.5f}, {1, 0, 0}},   Vertex{{0.5f, 0.5f, 0.5f}, {1, 0, 0}},
    Vertex{{0.5f, -0.5f, 0.5f}, {1, 0, 0}},    Vertex{{0.5f, -0.5f, -0.5f}, {1, 0, 0}},
    Vertex{{0.5f, 0.5f, -0.5f}, {1, 0, 0}},    Vertex{{0.5f, 0.5f, 0.5f}, {1, 0, 0}},
    Vertex{{-0.5f, 0.5f, -0.5f}, {0, 1, 0}},   Vertex{{-0.5f, 0.5f, 0.5f}, {0, 1, 0}},
    Vertex{{0.5f, 0.5f, 0.5f}, {0, 1, 0}},     Vertex{{-0.5f, 0.5f, -0.5f}, {0, 1, 0}},
    Vertex{{0.5f, 0.5f, 0.5f}, {0, 1, 0}},     Vertex{{0.5f, 0.5f, -0.5f}, {0, 1, 0}},
    Vertex{{-0.5f, -0.5f, -0.5f}, {0, -1, 0}}, Vertex{{0.5f, -0.5f, 0.5f}, {0, -1, 0}},
    Vertex{{-0.5f, -0.5f, 0.5f}, {0, -1, 0}},  Vertex{{-0.5f, -0.5f, -0.5f}, {0, -1, 0}},
    Vertex{{0.5f, -0.5f, -0.5f}, {0, -1, 0}},  Vertex{{0.5f, -0.5f, 0.5f}, {0, -1, 0}},
};

} // namespace renderer_detail

using namespace renderer_detail;


struct FinalGraphLayout
{
    bool output_dependency_interval{}, output_ready{}, presentation{};
    std::array<std::uint32_t, 2> pass_indices{};
    ResourceVersion back_buffer{};
};

struct FrameUploadGraphLayout
{
    std::uint32_t pass_index{};
    ResourceVersion dynamic_lod{}, static_lod{}, geometry_records{}, dynamic_instances{};
    ResourceVersion static_instances{}, static_refs{};
    std::vector<ResourceVersion> geometry_streams;
    std::uint32_t geometry_pass_index{UINT32_MAX};
};

struct ParticleGraphLayout
{
    std::uint32_t pass_index{};
    std::array<ResourceVersion, 9> outputs{};
};

struct SingleOutputGraphLayout
{
    std::uint32_t pass_index{};
    ResourceVersion output{};
};

struct DoubleOutputGraphLayout
{
    std::uint32_t pass_index{};
    ResourceVersion first{}, second{};
};

struct SkinGraphLayout
{
    std::uint32_t pass_index{};
    ResourceVersion vertices{}, bounds{}, contact_map{};
};

struct InitialGraphLayout
{
    SingleOutputGraphLayout exposure;
    SingleOutputGraphLayout ui;
    std::uint32_t temporal_pass_index{};
    std::array<ResourceVersion, 2> temporal{};
};

struct VisibilityGraphLayout
{
    struct Outputs
    {
        ResourceVersion dynamic_lod{}, static_lod{}, geometry_records{};
        ResourceVersion static_visible_refs{}, static_draw_args{}, dynamic_visible_refs{}, dynamic_draw_args{};
        ResourceVersion static_rejected_refs{}, static_rejected_args{};
    };
    std::uint32_t pass_index{};
    Outputs outputs;
};

struct RetestGraphLayout
{
    std::uint32_t pass_index{};
    ResourceVersion records{}, refs{}, args{};
};

struct LightingGraphLayout
{
    std::uint32_t pass_index{};
    std::array<ResourceVersion, 3> outputs{};
};

struct SurfacePassGraphLayout
{
    std::uint32_t pass_index{};
    std::array<ResourceVersion, 10> versions{};
    std::array<ResourceVersion, 2> sidecars{};
    std::uint32_t sidecar_count{};
};

struct FrameGraphLayout
{
    struct ResourceShape
    {
        D3D12_RESOURCE_DIMENSION dimension{D3D12_RESOURCE_DIMENSION_UNKNOWN};
        DXGI_FORMAT format{DXGI_FORMAT_UNKNOWN};
        std::uint64_t width{};
        std::uint32_t height{}, sample_count{}, sample_quality{};
        std::uint16_t depth_or_array{}, mip_levels{};
        D3D12_TEXTURE_LAYOUT layout{D3D12_TEXTURE_LAYOUT_UNKNOWN};
        D3D12_RESOURCE_FLAGS flags{D3D12_RESOURCE_FLAG_NONE};
        D3D12_HEAP_TYPE buffer_heap{D3D12_HEAP_TYPE_DEFAULT};
        std::uint32_t alias_group{}; // Current equivalence pattern, never a retained pointer.
        [[nodiscard]] bool operator==(const ResourceShape &) const noexcept = default;
    };
    struct ImportSlot
    {
        std::uint64_t name_hash{};
        ResourceHandle handle;
    };
    // Fast rejection only; helper variants, import descriptors and use ranges must also match.
    struct EarlyKey
    {
        std::uint32_t frame_slot{}, render_width{}, render_height{}, output_width{}, output_height{};
        std::uint32_t material_sidecar_planes{};
        bool visibility{}, enhanced{}, skinned{}, previous_skin{}, static_scene_present{};
        bool exposure_initialization{}, ui_draw{}, temporal_initialization{};
        bool static_scene_upload{}, static_refs_upload{}, dynamic_scene_upload{}, geometry_upload{};
        bool separate_previous_instance_scene{};
        bool geometry_draw_upload{}, has_water_contributors{}, has_slime_contributors{}, has_distortion{}, hero_capture{};
        bool composite_gradient_read{};
        bool dynamic_lod_initialized{}, static_lod_initialized{}, dynamic_lod_prefix{}, static_lod_prefix{};
        bool visibility_target_initialization{}, csm{}, authored_material{}, masked_material{};
        bool static_authored_material{}, static_masked_material{}, native_reconstruction{};
        bool bloom{}, fxaa_identity{}, post_target_initialization{};
        bool screen_overlay_requested{}, entity_surface{}, decal_commands{};
        bool hdr_motion{}, hdr_dof{}, hdr_grade{}, sdk_presentation{}, devtools_ui{};
        bool output_dependency_interval{}, output_ready{};
        bool contact_shadows{}, adaptive_raster{}, adaptive_compute{}, overlap_ao_csm{};
        GraphicsAoMode ao_mode{};
        GraphicsGiMode gi_mode{};
        GraphicsReflectionMode reflection_mode{};
        GraphicsShadowMode shadow_mode{};
        bool share_ssr_hierarchy{};
        std::uint32_t geometry_upload_count{};
        std::array<std::uint64_t, (kGpuVisibilityBucketCount * 2 + 63) / 64> translucency_diagnostics_sources{};
        std::bitset<kTerrainPagePlaneCapacity> terrain_sampling;
        [[nodiscard]] bool operator==(const EarlyKey &) const noexcept = default;
    } early;
    RenderGraphBuilder::PlanHandle handle{};
    std::uint64_t last_used{};
    bool certified_imports{true};
    std::vector<std::uint32_t> geometry_page_slots;
    std::vector<ResourceShape> direct_import_shapes;
    std::vector<ImportSlot> imports;
    bool output_closure_cached{};
    std::vector<std::uint32_t> output_closure_slots;
    TextureStreamingLayout texture_streaming;
    TextureFeedbackLayout texture_feedback;
    TextureHandle distortion{}, bloom_half{}, bloom_quarter{}, bloom_combined{}, back_buffer{};
    InitialGraphLayout initial;
    FinalGraphLayout final;
    FrameUploadGraphLayout upload;
    ParticleGraphLayout particle;
    SkinGraphLayout skin;
    VisibilityGraphLayout visibility;
    SurfacePassGraphLayout visibility_discard, visibility_clear, gbuffer;
    SingleOutputGraphLayout depth_pyramid;
    DoubleOutputGraphLayout final_depth_pyramid;
    RetestGraphLayout retest;
    SurfacePassGraphLayout gbuffer_retest, surface_resolve, material_scatter_surface;
    SingleOutputGraphLayout raster_records, material_count;
    DoubleOutputGraphLayout material_prefix, material_scatter;
    LightingGraphLayout lighting;
    SingleOutputGraphLayout cascaded_shadow;
    SingleOutputGraphLayout devtools_ui, sdk_copy;
    SingleOutputGraphLayout distortion_pass;
    DoubleOutputGraphLayout transparent_pass;
    SingleOutputGraphLayout composite_pass;
    AdaptiveShadingLayout adaptive;
    AmbientOcclusionLayout ambient;
    SubsurfaceLayout subsurface;
    ScreenReflectionsLayout reflections;
    ScreenOverlayLayout screen_overlay;
    VolumetricLayout volumetrics;
    LayeredTranslucencyLayout hero;
    PostSubgraphLayout post;
    LightListLayout light_list;
    DecalSurfaceLayout decal_surface;
    VirtualShadowLayout virtual_shadows;
    LocalShadowLayout local_shadows;
    HdrPostMotionLayout hdr_motion;
    HdrPostGradeLayout hdr_grade;
    ClusterGraphLayout cluster;
    HlodRuntimeFrameLayout hlod;
    ResourceVersion hlod_input_geometry_records{}, hlod_input_static_instances{};
    LightingProbeLayout probe;
    LocalProbeRuntimeLayout local_probe;
    ReconstructionGuidesLayout reconstruction_guides;
    PresentationGuidesLayout presentation_guides;
    PresentationTagLayout presentation_tag;
};

// CPU/device discovery for one output extent. No SDK or device object is
// retained; the option catalog is rebuilt from these values when policy changes.
struct NativeGraphicsCapabilitySnapshot
{
    struct Admission
    {
        bool available{};
        GraphicsCapabilityReason reason{GraphicsCapabilityReason::Unavailable};
    };

    bool valid{};
    ViewExtent output{};
    std::array<Admission, 7> dlss_quality{}, fsr_quality{}, xess_quality{}, dsr_quality{};
    Admission dlss_sr{}, fsr_sr{}, xess_sr{}, directsr{};
    Admission fsr_fg{}, dlss_fg{}, reflex{}, xell_fg{}, xell_standalone{}, intel_fg{};
    std::uint32_t dlss_fg_maximum_multiplier{};
    std::uint32_t dlss_fg_minimum_dimension{};
    std::uint32_t xess_fg_maximum_generated_frames{};
    bool dlss_fg_vsync_supported{};
    bool dlss_fg_dynamic_supported{};
};
struct ShadowOpacityTexture
{
    TextureStreamId id;
    std::bitset<kAuthoredMaterialNames.size()> materials;
};
// Material ordinals whose texture streams form the preferred working set.
struct PreferredTextureSet
{
    std::shared_ptr<const StaticRenderScene> scene;
    std::array<bool, kEnvironmentMaterialNames.size()> materials{};
    float foliage_density{};
    bool initialized{};
};
struct PreparedArcherPalette
{
    RenderPoseSampleKey key;
    std::array<DirectX::XMFLOAT4X4, kMaxCharacterBones> bones{};
};
struct MonsterProjection
{
    MonsterLodProjection projection;
    double world_scale{};
    std::size_t source_index{};
};
struct GeometryMaterialDomains { bool opaque{true}, translucent{}; std::uint32_t binding_set{}; };
using ShadowCasterKey = std::tuple<bool, std::uint64_t, std::uint32_t>;
struct ShadowCasterKeyHash
{
    std::size_t operator()(const ShadowCasterKey &key) const noexcept
    {
        auto hash = std::hash<std::uint64_t>{}(std::get<1>(key));
        hash ^= std::hash<std::uint32_t>{}(std::get<2>(key)) + 0x9e3779b9u + (hash << 6) + (hash >> 2);
        return hash ^ (std::get<0>(key) + 0x9e3779b9u + (hash << 6) + (hash >> 2));
    }
};
struct ShadowCasterRecord
{
    VirtualShadowCaster caster;
    std::uint64_t prepared_epoch{};
};
using ShadowCasterMap = std::unordered_map<ShadowCasterKey, ShadowCasterRecord, ShadowCasterKeyHash>;
struct StaticShadowCasterBatch;
struct InstanceHistory
{
    std::uint32_t generation{}, mesh{};
    Sequence motion_epoch{};
};
struct GpuTerrainSection
{
    static GpuTerrainSection From(const render_data::TerrainSurfaceSection &, const RenderInstance &);
#define HS_TERRAIN_F2(name) DirectX::XMFLOAT2 name{};
#define HS_TERRAIN_U1(name) UINT name{};
#define HS_TERRAIN_U2(name) std::array<UINT,2> name{};
    HS_TERRAIN_GPU_SECTION_FIELDS(HS_TERRAIN_F2, HS_TERRAIN_U1, HS_TERRAIN_U2)
#undef HS_TERRAIN_F2
#undef HS_TERRAIN_U1
#undef HS_TERRAIN_U2
};
static_assert(sizeof(GpuTerrainSection)==56);
struct DynamicTerrainSection
{
    std::size_t source_index;
    GpuTerrainSection row;
};
// Dynamic section indices follow the static sections; other sources keep their seed.
[[nodiscard]] UINT DynamicTerrainSectionIndex(std::span<const DynamicTerrainSection> sections,
    std::size_t static_section_count, std::size_t source_index, const RenderInstance &source);
struct StaticDrawData
{
    struct ShadowBase
    {
        DirectX::XMFLOAT4 sphere{};
        std::uint64_t geometry_revision{};
        bool valid{};
    };
    // The leaf prefix is immutable until foliage density changes; HLOD owns only the tail.
    std::vector<GpuStaticDrawRef> refs;
    std::vector<ShadowCasterKey> shadow_keys;
    // Indexed by the immutable leaf-reference prefix, without frame wind expansion.
    std::vector<ShadowBase> shadow_bases;
    std::size_t leaf_count{};
    std::array<std::pair<std::size_t, std::size_t>, kEnvironmentMaterialNames.size() * 3> ranges{};
    std::pair<std::size_t, std::size_t> ground_range{};
    std::array<std::shared_ptr<const std::vector<GpuClusterCandidate>>, kEnvironmentMaterialNames.size()> candidates;
    std::array<std::array<std::uint32_t, 3>, kEnvironmentMaterialNames.size()> candidate_catalogs{};
    std::array<bool, kEnvironmentMaterialNames.size()> candidates_valid{};
    std::array<std::vector<GeometryDemandCell>, kEnvironmentMaterialNames.size()> geometry_demand_cells;
    float foliage_density{};
    bool valid{};
};

struct ShadowBinding
{
    const GeometryPageGpu *page{};
    ID3D12PipelineState *pipeline{};
    UINT material{};
    bool immutable{};
    std::uint32_t source_material{UINT32_MAX};
};

struct D3D12Renderer::Impl
{
#if defined(HS_DEVELOPMENT_TOOLS)
    RendererStartupTimings startup_timings;
#endif
    struct UiResources
    {
        std::array<AllocationResource, kFrameCount> textures;
        std::vector<UiTextLayout> text_layouts;
        std::vector<UiAtlasPage> atlas;
        using GlyphKey = std::tuple<IDWriteFontFace *, float, UINT16, UINT8, BOOL, DWRITE_MEASURING_MODE>;
        std::map<GlyphKey, UiGlyph> glyphs;
        std::vector<UiQuad> quads;
        std::vector<UiBatch> batches;
        std::shared_ptr<const UiDrawContent> geometry_content;
        std::vector<std::size_t> bar_fill_indices;
    };
    struct OptionTargets
    {
        AllocationResource depth;
        AllocationResource gbuffer_base, gbuffer_normal, gbuffer_metadata, gbuffer_material,
            gbuffer_motion, gbuffer_surface_history;
        std::array<AllocationResource, 2> material_sidecars;
        AllocationResource visibility_ids, visibility_front_face, visibility_pixels,
            visibility_counts, visibility_dispatch_args;
        AllocationResource hdr_color, oit_accumulation, oit_revealage;
        AllocationResource subsurface_diffuse, environment_specular;
        AllocationResource post_a, post_b;
        std::array<AllocationResource, 2> temporal_history;
        AllocationResource display_linear, composite_hdr;
        std::array<AllocationResource, 2> hzb_history;
        HzbLayout hzb_layout{};
        std::array<TransientResourcePool, kFrameCount> transient_pools;
    };
    struct CanonicalSkinFrame
    {
        AllocationResource skin_cache_vertices, skin_cache_bounds;
        CompletionSet skin_cache_use_completion;
        std::size_t skin_cache_vertex_capacity{}, skin_cache_bound_capacity{};
        std::uint32_t vertex_stride{SkinVertexRanges::kVertexBytes};
        SkinVertexRanges vertex_ranges;
        bool skin_cache_valid{};
    };
    static AllocationResource RetainViewAllocation(const AllocationResource &source)
    {
        AllocationResource retained;
        retained.resource = source.resource;
        retained.allocation = source.allocation;
        if (retained.allocation) retained.allocation->AddRef();
        retained.graph_access = source.graph_access;
        retained.graph_queue = source.graph_queue;
        retained.graph_completion = source.graph_completion;
        if (source.NativeContract())
        {
            retained.native_contract = source.native_contract;
            retained.contract_resource = source.contract_resource;
            retained.contract_allocation = source.contract_allocation;
            retained.contract_device_input = source.contract_device_input;
        }
        return retained;
    }
    struct FresnelDraw
    {
        std::size_t instance_index{};
        std::size_t asset_index{};
        std::size_t command_index{};
        bool archer{};
        std::uint16_t lod{};
        std::uint32_t geometry_pass{};
    };
    struct DynamicSceneCopyRegion
    {
        std::size_t destination_offset{};
        std::size_t byte_count{};
        std::size_t staging_offset{};
    };
    struct SkinDispatch
    {
        UINT64 source{}, palette{}, output{}, bounds{};
        UINT vertex_count{};
        std::array<UINT, 2> constants{};
        bool reduce_bounds{};
    };
    struct SubmittedInstanceFrame
    {
        AllocationResource scene;
        std::vector<InstanceHistory> identities;
        ID3D12Device *device{};
        std::uint64_t uploaded_revision{};
        std::uint64_t clock_epoch{};
        RenderClockMode clock_mode{RenderClockMode::Scripted};
        std::chrono::nanoseconds simulation_time{};
        std::size_t capacity{}, slot_count{}, entity_surface_bytes{};
        bool initialized{};
    };
    // View targets/history; submission slots own the waited banks.
    // Scene/assets/canonical deformation remain common owners.
    struct OwnedView
    {
        enum class HistoryReset : std::uint8_t
        {
            // Frame was not committed: drop reprojection inputs only.
            FailedSubmission,
            // Discontinuous camera: also restart exposure and the denoiser histories.
            CameraCut,
        };
        void ResetHistory(HistoryReset scope)
        {
            temporal_history_valid = false;
            hzb_history_valid = false;
            last_history_frame_slot = UINT32_MAX;
            previous_submission_valid = false;
            previous_skin_deformation.reset();
            previous_instances.reset();
            skin_history.Clear();
            if (scope != HistoryReset::CameraCut) return;
            exposure_initialized = false;
            ambient_occlusion.ResetHistory();
            screen_reflections.ResetHistory();
            volumetrics.ResetHistory();
        }

        ViewId view_id{kMainRenderViewId};
        OptionTargets targets;
        AllocationResource shadow_atlas;
        ComPtr<ID3D12DescriptorHeap> depth_heap;
        UiResources ui;
        std::vector<ParticleSpawnCommand> particle_spawn_scratch;
        AllocationResource exposure_value, initial_exposure;
        std::array<std::shared_ptr<const UiDrawContent>, kFrameCount> ui_draw_content;
        AmbientOcclusionSystem ambient_occlusion;
        AdaptiveShadingSystem adaptive_shading;
        SubsurfaceSystem subsurface;
        ScreenReflectionsSystem screen_reflections;
        TranslucencySystem translucency;
#if defined(HS_DEVELOPMENT_TOOLS)
        bool translucency_capture_active{};
        bool shadow_atlas_active{};
#endif
        HdrPostSystem hdr_post;
        ScreenOverlaySystem screen_overlay;
        VirtualShadowSystem virtual_shadows;
        LocalShadowSystem local_shadows;
        VolumetricSystem volumetrics;
        LightListSystem light_list;
        DecalSurfaceSystem decal_surface;
        bool decal_surface_active{};
        ReconstructionGuidesSystem reconstruction_guides;
        std::unique_ptr<ReconstructionProvider> reconstruction_provider;
        ReconstructionPlan reconstruction_plan;
        SdkCamera sdk_camera;
        SdkFrameIdentity sdk_frame_identity;
        ViewState state;
        DisplayState display_state;
        DynamicResolutionController dynamic_resolution_controller;
        GpuFrameTiming completed_gpu_timings;
        std::uint64_t dynamic_resolution_sample_id{};
        std::uint64_t timing_source_sequence{};
        CompletionSet timing_source_output_completion;
        ViewExtent timing_last_active;
        const ReconstructionProvider *timing_last_provider{};
        SkinCache skin_history;
        std::shared_ptr<CanonicalSkinFrame> previous_skin_deformation;
        std::shared_ptr<SubmittedInstanceFrame> previous_instances;
        std::array<DirectX::XMFLOAT4, 32> previous_grass_benders{};
        DirectX::XMFLOAT4 previous_grass_state{};
        std::shared_ptr<const StaticRenderScene> scene_lease;
        std::uint64_t view_session_id{};
        GpuLodStateBuffer dynamic_lod_states;
        std::uint32_t lod_session_epoch{};
        VolumetricCamera previous_volumetric_camera;
        ShadowCasterMap previous_shadow_casters;
        ShadowCasterMap scratch_shadow_casters;
        std::vector<VirtualShadowDrawGroup> scratch_shadow_groups;
        std::vector<VirtualShadowCaster> scratch_shadow_caster_rows, scratch_removed_static_casters;
        std::vector<VirtualShadowReceiver> scratch_shadow_receivers;
        std::vector<ShadowSurfaceReceiver> scratch_shadow_surface_receivers;
        std::vector<VirtualShadowNativeRead> scratch_shadow_reads;
        std::vector<TextureStreamingGraphBinding> scratch_texture_bindings;
        std::vector<ShadowBinding> scratch_shadow_bindings;
        std::vector<FresnelDraw> scratch_fresnel_draws;
        std::vector<DynamicSceneCopyRegion> scratch_dynamic_scene_copy_regions;
        std::vector<SkinDispatch> scratch_skin_dispatches;
        std::shared_ptr<StaticShadowCasterBatch> static_shadow_casters;
        std::uint64_t static_shadow_caster_revision{};
        DirectX::XMFLOAT4 shadow_sway{};
        std::vector<std::uint32_t> swaying_casters, scratch_sway_changes, scratch_geometry_page_slots;
        std::uint64_t shadow_caster_preparation_epoch{};
        std::array<std::uint32_t, kGeometryPageCapacity> previous_geometry_page_versions{};
        std::uint32_t width{}, height{}, render_width{}, render_height{}, last_presented_index{};
        std::uint32_t last_submitted_frame_slot{UINT32_MAX};
        std::uint64_t last_submitted_frame_id{};
        std::uint32_t last_history_frame_slot{UINT32_MAX};
#if defined(HS_DEVELOPMENT_TOOLS)
        // Accepted shadow preparations over this view owner's lifetime.
        std::uint64_t static_membership_builds{}, static_binding_rebinds{};
#endif
        std::uint32_t temporal_read_index{}, hzb_read_index{};
        bool exposure_initialized{}, view_targets_initialized{}, temporal_history_valid{},
            temporal_targets_initialized{}, hzb_history_valid{}, material_sidecars_initialized{},
            visibility_targets_initialized{}, transient_textures_common{};
        std::chrono::steady_clock::time_point exposure_sample_time{}, render_submission_time{};
        DirectX::XMFLOAT4X4 previous_view_projection{}, previous_unjittered_view_projection{};
        DirectX::XMFLOAT4 previous_projection_depth{};
        DirectX::XMFLOAT2 previous_jitter_uv{};
        Float3 temporal_previous_eye{};
        float temporal_previous_fov{};
        bool previous_submission_valid{};
        std::uint64_t frame_number{}, history_generation{1};
        ViewExtent history_output_extent;
        bool ready{};
    };
    [[nodiscard]] Result PrepareDecalSurface(const RendererConfig &, ViewExtent, bool, DecalSurfaceCandidate &) const;
    [[nodiscard]] Result ResetOwnedViewAfterCompletion(OwnedView &);
    [[nodiscard]] Result ResetOwnedViewsAfterCompletion();
    [[nodiscard]] Result PrepareFramePayload(const RenderPackage &, PreparedVfxHeroVolumes &);
#if defined(HS_DEVELOPMENT_TOOLS)
    [[nodiscard]] RendererDiagnosticsMemory DiagnosticsMemory() const;
#endif
    [[nodiscard]] ResidencySegment ResidencySegmentForHeap(D3D12_HEAP_TYPE type) const noexcept;
    [[nodiscard]] bool ResidencySegmentForAllocation(
        const D3D12MA::ALLOCATION_DESC &, ResidencySegment &) const noexcept;
    void SampleAllocatorBudgetStats(bool local_absorbed, bool nonlocal_absorbed) noexcept;
    [[nodiscard]] ResidencyTicket RegisterNativeAllocation(std::uint64_t bytes, bool pinned, ResidencySegment segment = ResidencySegment::Local);
    struct StaticGpuScene
    {
        struct RefTable
        {
            std::shared_ptr<const std::vector<GpuStaticDrawRef>> cpu;
            AllocationResource storage, upload;
            CompletionSet last_completion{}, upload_completion{};
            bool submitted{};
        };
        std::shared_ptr<const StaticRenderScene> source;
        StaticDrawData draws;
        std::shared_ptr<RefTable> refs;
        std::vector<std::shared_ptr<RefTable>> retired_refs;
        bool refs_dirty{};
        AllocationResource instances;
        AllocationResource upload;
        GpuSceneTableLayout layout{};
        GpuLodStateBuffer lod_states;
        CompletionSet last_completion{};
        CompletionSet upload_completion{};
        bool submitted{};
        std::uint32_t instance_generation{};
        bool has_authored_material{}, has_masked_material{};
    };
    struct RetiredStreamingTexture
    {
        AllocationResource texture;
        ResidencyTicket residency;
        CompletionSet completion{};
    };
    struct PreparedGeometryUpload
    {
        render_data::PreparedGeometryPage page;
        const render_data::GeometryDescriptor *descriptor{};
        std::string source_product;
        std::array<std::byte, 32> digest{};
    };
    [[nodiscard]] Result PrepareReadGeometry(const RendererConfig &, std::string_view,
        std::span<const std::byte>, const render_data::GeometryMetadata &, PreparedGeometryUpload &) const;
    struct EnvironmentGeometryStream
    {
        RendererAssetSource source;
        std::shared_ptr<const RendererDevelopmentCatalog> development_catalog;
        std::string logical_id;
        std::string source_id;
        std::string content_generation;
        StreamingRequestId request;
        AssetReadBuffer decoded_storage;
        std::shared_ptr<PreparedGeometryUpload> preparation;
        ResidencyTicket decoded_residency;
        ResidencyTicket decode_reservation;
        std::uint64_t read_bytes{}, last_demand_frame{};
        GeometryPageGpu candidate;
        AllocationResource upload;
        render_data::GeometryMetadata metadata;
        render_data::GeometryHandle compiled_geometry;
        CompletionSet upload_completion{};
        CompletionSet prior_use{};
        CompletionSet retirement{};
        std::array<std::uint64_t, kFrameCount> frame_generation{1, 1, 1};
        ResidencyTicket upload_residency;
        std::uint32_t target_index{};
        std::uint32_t fallback_index{};
        std::uint32_t priority{};
        std::uint64_t generation{1};
        bool upload_pending{};
        bool upload_submitted{};
        bool retiring{};

        void ResetRuntime() noexcept
        {
            source.clear();
            logical_id.clear();
            source_id.clear();
            content_generation.clear();
            request = {};
            decoded_storage.Reset();
            preparation.reset();
            decoded_residency = {};
            candidate.Reset();
            decode_reservation = {};
            read_bytes = last_demand_frame = 0;
            upload.Reset();
            upload_completion = {};
            metadata = {};
            compiled_geometry = {};
            prior_use = {};
            retirement = {};
            frame_generation = {1, 1, 1};
            upload_residency = {};
            target_index = fallback_index = 0;
            priority = 0;
            generation = 1;
            upload_pending = false;
            upload_submitted = false;
            retiring = false;
        }
    };
    [[nodiscard]] Result CreateDevice(RendererConfig &&configuration, OwnedView &view);
    [[nodiscard]] Result CreateRootSignature();
    [[nodiscard]] Result CreateWorldTransportBakeGeometry();
#if defined(HS_OFFLINE_PROBE_BAKER)
    struct SceneProbeBakeTexture
    {
        std::string id;
        AllocationResource resource;
    };
    struct SceneProbeBakeSources
    {
        std::vector<SceneProbeBakeTexture> textures;
        AllocationResource instances;
    };
    [[nodiscard]] Result PrepareSceneProbeBakeSources(SceneProbeBakeSources &sources);
#endif
    [[nodiscard]] Result CreateSwapChainAndTargets(OwnedView &view);
    [[nodiscard]] Result PrepareDepthTexture(AllocationResource &, std::uint32_t width, std::uint32_t height);
    [[nodiscard]] Result CreateViewDepthHeap(OwnedView &);
    void WriteDepthViews(OwnedView &) noexcept;
    [[nodiscard]] Result CreatePostProcessTargets(OwnedView &view);
    [[nodiscard]] std::array<bool, 2> RequiredLightingAuxiliaries(const RendererConfig &) const noexcept;
    [[nodiscard]] Result PrepareLightingAuxiliaries(std::array<AllocationResource *, 2>,
        ViewExtent, std::array<bool, 2>);
    [[nodiscard]] Result PrepareOptionTargets(OptionTargets &targets,
                                              std::uint32_t target_width,
                                              std::uint32_t target_height,
                                              bool bloom, std::uint32_t output_width,
                                              std::uint32_t output_height,
                                              bool native_resolve,
                                              std::array<bool, 2> lighting_auxiliaries);
    [[nodiscard]] Result PrepareOptionPools(
        std::array<TransientResourcePool, kFrameCount> &pools,
        std::uint32_t target_width, std::uint32_t target_height, bool bloom,
        std::uint32_t output_width, std::uint32_t output_height);
    [[nodiscard]] Result PrepareViewTargets(OptionTargets &, std::uint32_t capacity_width,
        std::uint32_t capacity_height, std::uint32_t output_width, std::uint32_t output_height);
    [[nodiscard]] Result PrepareExposureResources(OwnedView &view);
    void WriteViewDescriptors(OwnedView &owner, std::uint32_t frame, std::uint32_t history_read) noexcept;
    void CommitOptionTargets(OwnedView &owner, OptionTargets &targets) noexcept;
    [[nodiscard]] Result PrepareLodStateBuffer(GpuLodStateBuffer &buffer, std::size_t capacity);
    void CommitLodStateBuffer(GpuLodStateBuffer &buffer);
    void SwapOptionPools(OwnedView &owner, std::array<TransientResourcePool, kFrameCount> &pools) noexcept;
    void WriteOptionTargetDescriptors(OwnedView &owner, std::uint32_t frame) noexcept;
    [[nodiscard]] Result CreatePipeline(const RendererConfig &pipeline_config);
    void InitializeCanonicalDescriptors(ID3D12DescriptorHeap *) const noexcept;
    [[nodiscard]] Result CreateSharedDescriptorHeaps();
    void InitializeFrameSamplerDescriptors(std::uint32_t frame) noexcept;
    void PublishFrameDescriptors(std::uint32_t frame_slot, D3D12_CPU_DESCRIPTOR_HANDLE decals = {},
        D3D12_CPU_DESCRIPTOR_HANDLE translucency = {}, D3D12_CPU_DESCRIPTOR_HANDLE volumetrics = {}) const noexcept;
    [[nodiscard]] Result CreateClusterPipelines(const RendererConfig &pipeline_config);
    [[nodiscard]] Result PrepareReconstructionProvider(const RendererReconstructionRequest *,
        bool dynamic_resolution, float minimum_percent, float maximum_percent, ViewExtent output,
        ReconstructionPlan &, ViewExtent &capacity, std::unique_ptr<ReconstructionProvider> &candidate,
        const RendererConfig *candidate_config = nullptr);
    [[nodiscard]] Result InitializeReconstructionSessionsBeforeDevice();
    [[nodiscard]] Result BindReconstructionSessionsToDevice();
    [[nodiscard]] Result CommitReconstructionProvider(OwnedView &owner, std::unique_ptr<ReconstructionProvider> &candidate,
        ReconstructionGuidesCandidate &&guides, ViewExtent capacity);
    [[nodiscard]] Result PrepareReconstructionGuides(const OwnedView &, const RendererConfig &, ViewExtent capacity,
        ViewExtent output, ReconstructionGuidesCandidate &, bool composition = false) const;
    [[nodiscard]] Result PrepareDisplayPipeline(const RendererConfig &, DXGI_FORMAT,
                                                 ComPtr<ID3D12PipelineState> &);
    [[nodiscard]] Result ApplyDisplayOptions(const RendererOptions &);
    [[nodiscard]] Result ResolvePresentation(const RendererConfig &, ViewExtent output, ViewExtent capacity,
        const DisplayState &, std::optional<bool> cadence_suppression = std::nullopt);
    [[nodiscard]] Result CreatePresentationChain(const RendererConfig &, ViewExtent output, DisplayState &);
    [[nodiscard]] Result RecreatePresentation(const RendererConfig &, ViewExtent output, ViewExtent capacity,
        DisplayState &, std::optional<bool> cadence_suppression = std::nullopt);
    [[nodiscard]] Result PreparePresentationGuides(const RendererConfig &, ViewExtent output, ViewExtent capacity,
        const DisplayState &, SdkPresentationOwner, PresentationGuidesCandidate &) const;
    [[nodiscard]] Result SubmitResidentUtilityUpload(ID3D12GraphicsCommandList *, ID3D12CommandAllocator *,
                                                    std::vector<AllocationResource> &);
    void CollectResidentUtilityUploads() noexcept;
    [[nodiscard]] bool HasUnresolvedResidentUtilityUploads() const noexcept;
    [[nodiscard]] Result CreateGpuData();
    [[nodiscard]] Result CreateCharacterTextures();
    [[nodiscard]] Result UploadVfxNoiseVolume(std::vector<AllocationResource> &uploads);
    [[nodiscard]] Result CreateEnvironmentTextures();
    enum class MaterialPreparationScope : std::uint8_t { Resident, StaticEnvironment };
    [[nodiscard]] Result PrepareMaterialParameters(const RendererConfig &candidate,
        MaterialPreparationScope scope = MaterialPreparationScope::Resident);
    void CommitMaterialParameters() noexcept;
    void FillMaterialFrameConstants(renderer_detail::FrameConstants &constants) const;
    [[nodiscard]] Result PrepareDecalMaterialParameters(const RendererConfig &,
        std::vector<render_data::MaterialParameterSlot> &slots);
    [[nodiscard]] Result LoadMaterialSurfaceProfile(const RendererConfig &candidate,
        MaterialPreparationScope scope = MaterialPreparationScope::Resident);
    [[nodiscard]] Result PrepareMaterialSidecars(std::array<AllocationResource, 2> &targets,
                                               std::uint32_t width, std::uint32_t height);
    [[nodiscard]] DXGI_FORMAT MaterialSidecarFormat(std::size_t plane) const noexcept;
    void WriteMaterialSidecarDescriptors(OwnedView &owner, std::uint32_t frame) noexcept;
    [[nodiscard]] Result CreateEnvironmentBrdfLut(const RendererConfig &lut_config,
                                                AllocationResource &lut,
                                                std::vector<AllocationResource> *upload_batch = nullptr);
    void WriteEnvironmentBrdfLutDescriptors();
    enum class EnvironmentMaterialResidency : std::uint8_t { RuntimeFallback, CaptureOnly };
    [[nodiscard]] Result CreateEnvironmentMeshes();
    [[nodiscard]] Result CreateEnvironmentMeshes(std::span<const std::uint32_t> selected_page_indices,
        EnvironmentMaterialResidency residency);
    [[nodiscard]] Result CreateClusterResources(std::uint32_t generation_tag);
    [[nodiscard]] Result CreateClusterViewResources(ClusterViewRuntime &);
    void ResetClusterViewResources(ClusterViewRuntime &) noexcept;
    [[nodiscard]] Result PrepareAmbientOcclusion(const OwnedView &, const RendererConfig &,
        ViewExtent capacity, AmbientOcclusionCandidate &, bool adaptive_compute = false) const;
    [[nodiscard]] Result PrepareAdaptiveShading(const OwnedView &, const RendererConfig &,
        ViewExtent capacity, AdaptiveShadingCandidate &) const;
    [[nodiscard]] Result BuildAdaptiveMaterialPolicies(std::vector<AdaptiveShadingMaterialPolicy> &) const;
    [[nodiscard]] Result PrepareSurfaceLighting(const OwnedView &, const RendererConfig &,
        ViewExtent capacity, SubsurfaceCandidate &, ScreenReflectionsCandidate &) const;
    [[nodiscard]] Result PrepareLayeredTranslucency(const OwnedView &, const RendererConfig &,
        ViewExtent capacity, LayeredTranslucencyCandidate &) const;
    [[nodiscard]] Result PrepareLightingProbe(const RendererConfig &, LightingProbeCandidate &) const;
    [[nodiscard]] Result PrepareHdrPost(const OwnedView &, const RendererConfig &, ViewExtent render_capacity,
        ViewExtent output_extent, HdrPostCandidate &) const;
    [[nodiscard]] Result PrepareScreenOverlay(const RendererConfig &, ViewExtent,
        ScreenOverlayCandidate &) const;
    [[nodiscard]] bool VirtualShadowsEnabled(const RendererConfig &) const;
    [[nodiscard]] std::uint32_t CsmShadowAtlasExtent(const RendererConfig &) const;
    [[nodiscard]] Result PrepareVirtualShadows(const OwnedView &, const RendererConfig &, ViewExtent, VirtualShadowCandidate &) const;
    [[nodiscard]] Result PrepareLocalShadows(const OwnedView &, const RendererConfig &, LocalShadowCandidate &) const;
    [[nodiscard]] Result PrepareLocalProbes(const RendererConfig &, LocalProbeRuntimeCandidate &) const;
    [[nodiscard]] Result AppendHlodPages(ClusterRuntimeState &);
    [[nodiscard]] Result BeginHlodViewPackage(const RenderPackage &, std::span<const RenderViewSample>);
    [[nodiscard]] Result RetireHlodView(ViewId);
    [[nodiscard]] HlodViewRuntime *ActiveHlodView() noexcept;
    [[nodiscard]] const HlodViewRuntime *ActiveHlodView() const noexcept;
    [[nodiscard]] Result PrepareHlodStaticScene(const std::shared_ptr<const StaticRenderScene> &, std::span<const RenderInstance> &);
    [[nodiscard]] Result PrepareHlodFrame(std::uint32_t, std::vector<GpuStaticDrawRef> &, bool &);
    [[nodiscard]] Result PrepareHlodFrameRecordData(const RenderViewSample &, std::uint32_t frame_slot,
        std::uint32_t active_view_mask, ResourceVersion geometry_records,
        ResourceVersion static_scene, ResourceVersion proxy_refs,
        HlodRuntimeFrameRecordData &);
    [[nodiscard]] bool MatchesHlodFrameLayout(const HlodRuntimeFrameRecordData &,
        const HlodRuntimeFrameLayout &) const noexcept;
    [[nodiscard]] Result AddHlodFramePasses(std::uint32_t, std::uint32_t,
        ResourceVersion, ResourceVersion, ResourceVersion, HlodFrameGraph &,
        HlodRuntimeFrameLayout *capture,
        HlodRuntimeFrameRecordData &prepared,
        const HlodRuntimeFrameLayout *retained = nullptr);
    void ReadHlodFrame(PassBuilder &, const HlodFrameGraph &, bool) const;
    [[nodiscard]] Result DrawHlodGeometry(ID3D12GraphicsCommandList *, std::uint32_t, std::uint32_t);
    [[nodiscard]] Result CommitHlodFrameGraph(std::uint32_t, HlodFrameGraph &, const CompletionSet &);
    [[nodiscard]] Result PumpHlodDemand();
    void ResetHlodResources() noexcept;
    struct VolumetricMediaData
    {
        std::vector<VolumetricVolume> volumes;
        // World AABBs of the non-Global volumes, fixed at decode for shadow receivers.
        std::vector<VirtualShadowReceiver> receiver_bounds;
        std::uint64_t revision{};
    };
    struct VolumetricPrepared
    {
        VolumetricCandidate service;
        std::shared_ptr<const VolumetricMediaData> media;
    };
    [[nodiscard]] Result PrepareVolumetrics(const OwnedView &, const RendererConfig &, ViewExtent, VolumetricPrepared &) const;
    [[nodiscard]] Result CommitVolumetrics(OwnedView &owner, VolumetricPrepared &&);
    struct ViewFeatureCandidates
    {
        AdaptiveShadingCandidate adaptive;
        AmbientOcclusionCandidate ambient;
        SubsurfaceCandidate diffusion;
        ScreenReflectionsCandidate reflections;
        LayeredTranslucencyCandidate transparency;
        HdrPostCandidate hdr;
        ScreenOverlayCandidate overlay;
        DecalSurfaceCandidate decals;
        LightListCandidate lights;
        VirtualShadowCandidate shadows;
        VolumetricPrepared volume;
    };
    [[nodiscard]] Result PrepareViewFeatures(const OwnedView &, const RendererConfig &, ViewExtent capacity,
        ViewExtent output_extent, bool decal_work, ViewFeatureCandidates &) const;
    // Additional shadows and volumetrics commit at the caller's publication boundaries.
    [[nodiscard]] Result CommitViewFeaturePrefix(OwnedView &, ViewFeatureCandidates &, const CompletionSet &);
    [[nodiscard]] RendererFeaturePlan ResolveFeatures(const RendererConfig &) const noexcept;
    [[nodiscard]] Result PrepareLightList(const OwnedView &, const RendererConfig &, ViewExtent, LightListCandidate &) const;
    [[nodiscard]] Result PrepareMeshMaterialBindings(ID3D12GraphicsCommandList *,
        std::vector<AllocationResource> &uploads, std::span<const std::vector<std::array<float, 3>>> optical_ratios);
    [[nodiscard]] ClusterFrameRecordData PrepareClusterFrameRecordData(std::uint32_t frame_slot,
        bool visibility) const;
    [[nodiscard]] Result AddClusterFramePasses(std::uint32_t frame_slot,
        ResourceVersion &geometry_records, ResourceVersion *raster_records,
        ResourceVersion static_scene, ClusterFrameGraph &state,
        const ClusterFrameRecordData &, ClusterGraphLayout *capture = nullptr,
        const ClusterGraphLayout *retained = nullptr);
    [[nodiscard]] Result AddClusterOcclusionPass(OwnedView &, std::uint32_t frame_slot,
        ClusterFrameGraph &, ResourceVersion hzb, bool retest,
        ClusterGraphLayout *capture = nullptr, const ClusterGraphLayout *retained = nullptr);
    void ReadClusterFrame(PassBuilder &, const ClusterFrameGraph &, bool draw, bool retest = false) const;
    [[nodiscard]] Result DrawClusterGeometry(ID3D12GraphicsCommandList *,
        std::uint32_t frame_slot, std::uint32_t view, bool retest = false);
    [[nodiscard]] Result CommitClusterFrameGraph(OwnedView &, std::uint32_t frame_slot,
        ClusterFrameGraph &, const CompletionSet &);
    [[nodiscard]] Result PrepareClusterFrame(OwnedView &, std::uint32_t frame_slot,
        const renderer_detail::FrameConstants &frame_constants,
        const std::array<ClusterCutInput, kClusterRuntimeCatalogs> &inputs);
    [[nodiscard]] Result CaptureClusterFrame(std::uint32_t frame_slot);
    [[nodiscard]] Result DemandClusterPage(std::uint32_t logical_slot,
        std::uint32_t generation_tag, std::uint32_t priority);
    [[nodiscard]] Result PumpClusterStreaming(std::uint32_t frame_slot);
    [[nodiscard]] Result PrepareClusterPageUpload(std::uint32_t logical_slot,
        std::uint32_t physical_slot);
    [[nodiscard]] Result SubmitClusterPageUpload(std::uint32_t logical_slot,
        const CompletionSet &completion);
    [[nodiscard]] Result SubmitClusterCutReadback(std::uint32_t frame_slot,
        std::uint32_t ordinal, const CompletionSet &completion);
    void RecordClusterPageUpload(ID3D12GraphicsCommandList *, std::uint32_t logical_slot) const;
    void RecordClusterPageTableUpload(ID3D12GraphicsCommandList *, std::uint32_t frame_slot) const;
    void WriteClusterCutDescriptors(OwnedView &, std::uint32_t frame_slot, std::uint32_t ordinal);
    void MarkClusterFrameUse(std::uint32_t frame_slot, const CompletionSet &) noexcept;
    [[nodiscard]] const GeometryPageGpu *FindClusterGeometryPage(std::uint32_t physical_slot) const noexcept;
    [[nodiscard]] bool ClusterHierarchyReady(std::uint32_t ordinal) const noexcept;
    void ResetClusterResources() noexcept;
    [[nodiscard]] Result CreateGeometryPage(
        GeometryPageGpu &page, const render_data::GeometryMetadata &metadata,
        std::span<const std::byte> package_bytes, AssetId page_asset,
        std::uint32_t page_slot, ID3D12GraphicsCommandList *list,
        std::vector<AllocationResource> &uploads,
        PreparedGeometryUpload *preparation = nullptr);
    [[nodiscard]] Result CreateProceduralGeometry(
        ID3D12GraphicsCommandList *list, std::vector<AllocationResource> &uploads);
    [[nodiscard]] Result PrepareVisibilityTargets(OptionTargets &targets,
        std::uint32_t target_width, std::uint32_t target_height);
    [[nodiscard]] Result WriteVisibilityDescriptors(OwnedView &, std::uint32_t frame_slot,
        ID3D12Resource *static_scene, ID3D12Resource *dynamic_scene,
        ID3D12Resource *static_refs, std::uint64_t static_ref_offset,
        std::uint32_t static_ref_count,
        std::uint64_t dynamic_ref_offset, std::uint32_t dynamic_ref_count);
    [[nodiscard]] Result PrepareGeometryPageUpload(
        GeometryPageGpu &page, const render_data::GeometryMetadata &metadata,
        std::span<const std::byte> package_bytes, AssetId page_asset,
        std::uint32_t page_slot, AllocationResource &upload,
        PreparedGeometryUpload *preparation = nullptr);
    void RecordGeometryPageUpload(ID3D12GraphicsCommandList *list,
        const GeometryPageGpu &page, const AllocationResource &upload) const;
    [[nodiscard]] const GeometryPageGpu *GeometryPageAt(std::uint32_t page_slot) const noexcept;
    [[nodiscard]] const GeometryPageGpu *FindGeometryPage(std::uint32_t page_slot) const noexcept;
    [[nodiscard]] const GeometryPageGpu *FindGeometryPageOrFallback(std::uint32_t page_slot) const noexcept;
    void WriteGeometryPageDescriptors(std::uint32_t frame_slot);
#if defined(HS_DEVELOPMENT_TOOLS)
    [[nodiscard]] FrameContext *SubmittedFrame(const OwnedView &owner) noexcept;
#endif
    [[nodiscard]] Result BeginGeometryDrawRecords(std::uint32_t frame_slot);
    [[nodiscard]] Result AddGeometryDrawRecord(std::uint32_t frame_slot,
        const GeometryPageGpu &page, std::uint32_t visible_base,
        std::uint32_t instance_count, std::uint32_t flags, std::uint32_t view,
        std::uint32_t mesh_id, std::uint32_t &packed_pass, std::uint32_t material_binding_set = 0);
    [[nodiscard]] Result UploadGeometryDrawRecords(ID3D12GraphicsCommandList *list,
        std::uint32_t frame_slot);
    [[nodiscard]] bool GeometryUsesMesh(ID3D12PipelineState *indexed_pipeline,
        const GeometryPageGpu &page, std::uint32_t instance_capacity) const noexcept;
    [[nodiscard]] Result DrawGeometry(ID3D12GraphicsCommandList *list,
        std::uint32_t frame_slot, ID3D12PipelineState *indexed_pipeline,
        const GeometryPageGpu &page, std::uint32_t packed_pass,
        ID3D12Resource *arguments = nullptr, std::uint64_t argument_offset = 0);
    [[nodiscard]] Result CreateUiTexture(OwnedView &view);
    [[nodiscard]] Result PrepareUiResources(UiResources &, std::uint32_t output_width,
                                            std::uint32_t output_height);
    void CommitUiResources(OwnedView &owner, UiResources &) noexcept;
    struct UiTextRenderer;
    [[nodiscard]] Result PrepareUiDraw(OwnedView &owner, std::uint32_t frame_index,
                                       const std::shared_ptr<const UiDrawContent> &content);
    [[nodiscard]] Result CreateAllocation(AllocationResource &output,
                                          const D3D12MA::ALLOCATION_DESC &allocation,
                                          const D3D12_RESOURCE_DESC &resource,
                                          D3D12_RESOURCE_STATES initial_state,
                                          const D3D12_CLEAR_VALUE *clear = nullptr);
    void UpdateResidencyBudget(std::chrono::milliseconds interval = std::chrono::seconds(1));
    [[nodiscard]] Result TryRelieveStreamingPressure(std::uint64_t bytes,
        std::uint32_t priority, bool need_cluster_slot = false);
    [[nodiscard]] Result TryRelieveStreamingPressure(std::uint64_t local_bytes,
        std::uint64_t nonlocal_bytes, std::uint32_t priority, bool need_cluster_slot = false);
    [[nodiscard]] Result PrepareEnvironmentStreaming();
    [[nodiscard]] Result PrepareHardwareTextureStreaming();
    [[nodiscard]] Result PrepareEnvironmentGeometryStreaming();
    [[nodiscard]] Result DemandEnvironmentGeometry(std::uint32_t ordinal,
                                                   std::uint32_t priority);
    [[nodiscard]] Result PumpEnvironmentGeometryStreaming();
    void MarkEnvironmentStreamingUse(std::uint32_t frame_slot,
                                     const CompletionSet &completion) noexcept;
    void ResetEnvironmentStreaming() noexcept;
    void WriteEnvironmentTextureDescriptor(std::uint32_t frame_slot,
                                           std::uint32_t texture_index,
                                           ID3D12Resource *resource,
                                           DXGI_FORMAT format,
                                           std::uint32_t mip_count,
                                           std::uint32_t array_size) const noexcept;
    [[nodiscard]] Result LoadEnvironmentMaterialTexture(
        const render_data::MaterialTextureDefinition &binding, std::uint32_t required_layer,
        std::vector<AllocationResource> &uploads, std::uint32_t &texture_index,
        render_data::TextureHandle compiled_texture = {});
    void WriteEnvironmentMaterialTextureDescriptor(
        std::uint32_t frame_slot, std::uint32_t material, std::uint32_t slot,
        ID3D12Resource *resource) const noexcept;
    void PublishEnvironmentMaterialTextures(std::uint32_t frame_slot) const noexcept;
    [[nodiscard]] Result WaitForFrame(FrameContext &frame);
    [[nodiscard]] Result PrepareFrameTimestamps(FrameContext &frame, std::uint32_t pass_count,
                                                bool include_copy_queue);
#if defined(HS_DEVELOPMENT_TOOLS)
    [[nodiscard]] Result PrepareTextureUploadTimestamps(FrameContext &frame);
#endif
    [[nodiscard]] GpuFrameTiming ReadFrameGpuTimings(const FrameContext &frame) const;
    [[nodiscard]] Result WaitForGpu();
    [[nodiscard]] Result CheckDevice(HRESULT result, std::string_view operation);
    void TransitionTexture(ID3D12Resource *resource, D3D12_RESOURCE_STATES before,
                           D3D12_RESOURCE_STATES after, D3D12_BARRIER_LAYOUT before_layout,
                           D3D12_BARRIER_LAYOUT after_layout);
    void TransitionBuffer(ID3D12Resource *resource, D3D12_RESOURCE_STATES before,
                          D3D12_RESOURCE_STATES after, D3D12_BARRIER_SYNC before_sync,
                          D3D12_BARRIER_SYNC after_sync, D3D12_BARRIER_ACCESS before_access,
                          D3D12_BARRIER_ACCESS after_access);
    [[nodiscard]] Result CountValidationErrors();
    void WriteDred(HRESULT reason) const;
    [[nodiscard]] Result WritePng(const std::filesystem::path &path, const std::byte *pixels,
                                  std::uint32_t row_pitch, ViewExtent extent) const;

    RendererConfig config;
    RendererFeatureCapabilities feature_capabilities;
    std::string resource_generation_id;
    std::shared_ptr<const void> resident_generation_lease;
    std::shared_ptr<const RendererDevelopmentCatalog> resident_development_catalog;
    ComPtr<IDXGIFactory7> factory;
    ComPtr<IDXGIAdapter4> adapter;
    ComPtr<ID3D12Device> device;
    mutable RendererPipelineCache pipeline_cache;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDXGISwapChain4> swap_chain;
    UINT swap_chain_flags{};
    ComPtr<ID3D12DescriptorHeap> rtv_heap;
    ComPtr<ID3D12DescriptorHeap> srv_heap;
    // Original/copy-source descriptors live here. srv_heap is GPU destination
    // only; publish a complete waited frame bank once before graph recording.
    ComPtr<ID3D12DescriptorHeap> srv_cpu_heap;
    ComPtr<ID3D12DescriptorHeap> sampler_heap;
    std::uint32_t sampler_stride{};
#if defined(HS_DEVELOPMENT_TOOLS)
    ComPtr<ID3D12DescriptorHeap> imgui_heap;
#endif
    ComPtr<ID3D12GraphicsCommandList> command_list;
    ComPtr<ID3D12GraphicsCommandList7> enhanced_command_list;
    ComPtr<ID3D12Fence> fence;
    HANDLE fence_event{};
    std::uint64_t next_fence{1};
    D3D12MA::Allocator *allocator{};
    std::vector<ResidentUtilitySubmission> resident_utility_submissions;
    std::array<FrameContext, kFrameCount> frames;
    std::array<VisibilityFrameBuffers, kFrameCount> visibility_frames;
    ResidencyManager residency;
    EssentialBootstrapAdmission essential_bootstrap_admission;
    bool essential_bootstrap_active{};
    std::chrono::steady_clock::time_point last_budget_poll{};
    bool adapter_unified_memory{};
    bool adapter_architecture_observed{};
    StreamingManager streaming;
    RendererAssetIo asset_io;
    RendererTextureStreaming texture_streaming;
    RendererTextureFeedback texture_feedback;
    std::vector<AdaptiveShadingMaterialPolicy> adaptive_material_policies;
    TextureStreamingCapabilities texture_streaming_capabilities;
    std::array<TextureStreamId, kEnvironmentTextureCount> environment_texture_stream_ids;
    std::vector<ShadowOpacityTexture> shadow_opacity_textures;
    std::array<TextureStreamId, kTextureFeedbackBindingCount> material_texture_stream_ids;
    // Material membership is accumulated for the current immutable arena;
    // the referenced stream IDs are rebuilt only when membership changes.
    PreferredTextureSet preferred_textures;
    ResidencyTicket environment_fallback_residency;
    std::array<EnvironmentGeometryStream, kEnvironmentMaterialNames.size()>
        environment_geometry_streams;
    std::vector<RetiredStreamingTexture> retired_streaming_textures;
    std::shared_ptr<StaticGpuScene> static_gpu_scene;
    std::uint32_t next_static_instance_generation{1};
    std::vector<std::shared_ptr<StaticGpuScene>> retired_static_gpu_scenes;
    bool static_scene_fence_unreliable{};
    std::array<float, kEnvironmentMaterialNames.size()> environment_variant_radii{};
    PersistentGpuSceneSlots dynamic_scene_slots;
    std::array<ComPtr<ID3D12Resource>, kFrameCount> back_buffers;
    // DXGI owns these swapchain surfaces independently of application placed heaps.
    // Identities are borrowed from the matching back_buffers entry and rebuilt on acquisition.
    std::array<NativeResourceContract, kFrameCount> back_buffer_contracts{};
    std::array<std::uint64_t, kFrameCount> back_buffer_contract_generations{};
    std::array<ID3D12Device *, kFrameCount> back_buffer_contract_devices{};
    std::array<CompletionSet, kFrameCount> back_buffer_completion{};
    GeometryPageGpu archer_geometry;
    GeometryPageGpu gel_projectile_geometry;
    GeometryPageGpu procedural_geometry;
    std::array<MonsterAsset, 6> monster_assets;
    std::array<std::array<GeometryPageGpu, 2>, 6> monster_reduced_geometry;
    AllocationResource monster_skin_matrices;
    AllocationResource archer_diffuse;
    AllocationResource archer_normal;
    AllocationResource monster_basecolor;
    AllocationResource monster_emissive;
    AllocationResource monster_ram;
    AllocationResource family_diffuse;
    AllocationResource family_normal;
    AllocationResource vfx_masks;
    std::uint32_t vfx_sprite_count{};
    AllocationResource vfx_mesh_atlas;
    std::array<std::uint32_t, 7> vfx_mesh_vertex_counts{};
    std::array<float, 7> vfx_mesh_transverse_radii{};
    std::array<DirectX::XMFLOAT3, 7> vfx_mesh_longitudinal_bounds{}; // min, widest ring, max Z.
    AllocationResource vfx_gradient;
    std::uint32_t vfx_gradient_rows{};
    AllocationResource ribbon_history;
    AllocationResource ribbon_previous;
    AllocationResource ribbon_detail;
    AllocationResource vfx_authored_mask;
    AllocationResource vfx_noise_basis;
    AllocationResource vfx_noise_volume;
    AllocationResource vfx_smoke_pos, vfx_smoke_neg, vfx_smoke_motion;
    AllocationResource vfx_flow_curl, vfx_stbn_scalar;
    AllocationResource vfx_fracture_decals, vfx_organic_decals;
    AllocationResource vfx_curve_lut;
    Float3 previous_ribbon_eye{};
    VfxRibbonState ribbon_state;
    std::vector<GpuParticleSpawnCommand> ground_ring_scratch;
    // Word counts of contact_map.hlsli. The tail is rebuilt every frame from the player's skinned body.
    static constexpr std::uint32_t kContactMapWords = 5'309'440, kContactBodyFirstWord = 5'242'880;
    AllocationResource contact_map;
    std::optional<std::chrono::nanoseconds> contact_time; // Empty until the map holds marks of this session.
    Float2 contact_position{};
    AllocationResource particles;
    std::array<AllocationResource, 2> particle_alive;
    AllocationResource particle_dead;
    AllocationResource particle_counters;
    AllocationResource indirect_arguments;
    std::array<render_data::MaterialSurfaceLayout, kResidentMaterialCount> material_surface_layouts;
    render_data::MaterialSidecarLayout material_sidecar_layout;
    std::array<AllocationResource, kEnvironmentTextureCount> environment_textures;
    AllocationResource environment_brdf_lut;
    AllocationResource material_parameters;
    AllocationResource material_parameter_candidate;
    AllocationResource material_parameter_upload;
    ComPtr<ID3D12Device5> material_parameter_upload_device;
    bool material_parameter_upload_pending{};
    std::uint32_t material_parameter_slot_count{};
    std::array<std::uint32_t, kResidentMaterialCount> material_parameter_bases{};
    std::array<std::uint32_t, kResidentMaterialCount> material_parameter_counts{};
    std::array<render_data::DecalMaterialPackageData, 2> decal_material_programs{};
    std::array<render_data::DecalReceiverPolicy, 2> decal_material_policies{};
    std::array<std::uint32_t, 2> decal_parameter_bases{}, decal_parameter_counts{};
    AllocationResource mesh_material_bindings_gpu;
    std::array<GeometryMaterialDomains, kGpuVisibilityBucketCount> geometry_material_domains{};
    GeometryMaterialDomains procedural_water_material;
#if defined(HS_DEVELOPMENT_TOOLS)
    std::vector<DirectX::XMUINT2> mesh_material_bindings_cpu;
#endif
    ComPtr<ID3D12PipelineState> hero_scene_pipeline, hero_visibility_pipeline, hero_shadow_pipeline;
    ComPtr<ID3D12PipelineState> character_resolve_pipeline, hero_translucent_pipeline;
    AllocationResource environment_brdf_init_upload;
    ComPtr<ID3D12Device5> environment_brdf_init_device;
    bool environment_brdf_init_pending{};
    std::array<std::string, kEnvironmentTextureCount> environment_texture_ids;
    std::array<render_data::TextureDescription, kEnvironmentTextureCount>
        environment_texture_descriptions;
    struct EnvironmentMaterialTextureGpu
    {
        std::string product_id;
        render_data::TextureDescription description;
        AllocationResource texture;
    };
    std::vector<EnvironmentMaterialTextureGpu> environment_material_textures;
    using TerrainSection = render_data::TerrainSurfaceSection;
    static_assert(sizeof(TerrainSection)==32);
#if defined(HS_OFFLINE_PROBE_BAKER)
    [[nodiscard]] Result PrepareWorldTransportInstances(
        const std::shared_ptr<const StaticRenderScene> &scene, AllocationResource &instances,
        std::uint32_t &generation, std::vector<GpuTerrainSection> *terrain_rows = nullptr);
#endif
    struct GpuTerrainPlaneMip
    {
#define HS_TERRAIN_U1(name) UINT name{};
        HS_TERRAIN_GPU_PLANE_MIP_FIELDS(HS_TERRAIN_U1)
#undef HS_TERRAIN_U1
        bool operator==(const GpuTerrainPlaneMip &) const = default;
    };
    static_assert(sizeof(GpuTerrainPlaneMip)==12);
    static std::optional<TerrainSection> TerrainSectionFrom(const RenderInstance &);
    [[nodiscard]] Result TerrainPageSourceIdentity(std::array<std::byte,32> &) const;
    UINT StaticTerrainSectionIndex(std::size_t source_ordinal, const RenderInstance &) const;
    struct TerrainPagePreparation;
    std::shared_ptr<TerrainPagePreparation> pending_terrain_pages;
#if defined(HS_OFFLINE_PROBE_BAKER)
    [[nodiscard]] Result BakeTerrainPages(const RenderInstance &terrain,
        std::shared_ptr<TerrainPagePreparation> &);
#endif
    std::vector<TerrainSection> static_terrain_sections;
    std::vector<TextureStreamId> terrain_plane_stream_ids;
    std::bitset<kTerrainPagePlaneCapacity> terrain_plane_needed;
    struct ResidentTerrainTile
    {
        TerrainSection section;
        DirectX::BoundingBox bounds;
    };
    std::vector<ResidentTerrainTile> terrain_tiles;
    std::array<AllocationResource, kFrameCount> terrain_frame_mips;
    struct TerrainDescriptorBank
    {
        struct Entry
        {
            ComPtr<ID3D12Resource> resource;
            GpuTerrainPlaneMip metadata{};
        };
        ComPtr<ID3D12Resource> section_resource;
        UINT section_count{};
        UINT published_count{};
        bool descriptors_initialized{};
        std::vector<Entry> entries;
    };
    mutable std::array<TerrainDescriptorBank,kFrameCount> terrain_descriptor_banks;
    std::vector<std::array<UINT,2>> terrain_tile_counts;
    std::shared_ptr<const StaticRenderScene> terrain_scene;
    std::array<AllocationResource, kFrameCount> terrain_frame_sections;
    std::array<bool, kFrameCount> terrain_slot_static_sections_valid{};
    std::array<UINT, kFrameCount> terrain_frame_section_counts{};
    std::array<bool, kFrameCount> terrain_frame_has_meadow{};
    std::array<float, kFrameCount> terrain_frame_meadow_upper{};
    std::vector<UINT> static_terrain_source_indices;
    bool terrain_static_pages_current{};
    UINT64 terrain_retry_budget_bytes{};
    [[nodiscard]] Result AppendDynamicTerrainSection(std::size_t source_index, const RenderInstance &);
    [[nodiscard]] Result PrepareTerrainPages(const std::shared_ptr<const StaticRenderScene> &, UINT frame_slot);
    void DemandTerrainPages(std::span<const RenderViewSample>, std::uint64_t frame_number);
    [[nodiscard]] Result PublishTerrainStreaming(UINT frame_slot);
    struct EnvironmentMaterialBindingsGpu
    {
        std::uint32_t opacity_texture_mask{};
        std::array<std::string, render_data::kMaterialTextureSlots> product_ids;
        std::array<std::uint32_t, render_data::kMaterialTextureSlots> texture_indices{
            UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};
    };
    std::array<EnvironmentMaterialBindingsGpu, kAuthoredMaterialNames.size()>
        environment_material_bindings;
    struct EnvironmentDescriptorBank
    {
        struct Entry
        {
            ComPtr<ID3D12Resource> resource;
            bool written{};
        };
        std::array<Entry, kAuthoredMaterialNames.size() * render_data::kMaterialTextureSlots> entries;
    };
    mutable std::array<EnvironmentDescriptorBank, kFrameCount> environment_descriptor_banks;
    std::array<render_data::EnvironmentMaterialVariant, kAuthoredMaterialNames.size()> environment_material_variants;
    std::array<EnvironmentMeshGpu, kEnvironmentMaterialNames.size() * render_data::kEnvironmentGeometryLodCount> environment_meshes;
    std::array<EnvironmentClusterCatalog, kEnvironmentMaterialNames.size()> environment_cluster_catalogs;
    std::unique_ptr<ClusterRuntimeState> cluster_runtime;
    LightingProbeSystem lighting_probe;
    LocalProbeRuntime local_probes;
    std::unique_ptr<HlodRuntime> hlod_runtime;
    std::shared_ptr<const VolumetricMediaData> volumetric_media;
    std::unique_ptr<StreamlineSession> streamline_session;
    NativeGraphicsCapabilitySnapshot native_graphics_capabilities;
    std::unique_ptr<FsrSession> fsr_session;
    SdkPresentation sdk_presentation;
    PresentationGuides presentation_guides;
    ComPtr<ID3D12Device> streamline_device_proxy;
    ComPtr<ID3D12CommandQueue> streamline_queue_proxy;
    ComPtr<IDXGIFactory2> streamline_factory_proxy;
    NativeInputPhase native_input_phase{NativeInputPhase::Idle};
    std::map<std::uint32_t, std::unique_ptr<OwnedView>> owned_views;
    ViewId active_view_id{kMainRenderViewId};
    bool auto_fg_cadence_suppressed{};
    bool auto_fg_cadence_tracking{};
    std::uint64_t auto_fg_cadence_sample_id{};
    struct AutoFgCadenceSample
    {
        std::uint64_t sequence{}, frame_id{}, submit_qpc{}, qpc_frequency{};
        bool validation{}, gpu_validation{};
    };
    std::array<AutoFgCadenceSample, kRendererDiagnosticsFrameCapacity> auto_fg_cadence_samples{};
    std::uint64_t auto_fg_cadence_sequence{}, auto_fg_cadence_completed_sequence{};
    std::uint64_t view_configuration_revision{1}, rendered_submission_count{}, render_package_id{}, active_render_package_id{};
    RenderSceneSample render_scene_sample;
    struct PreparedScenePackage
    {
        std::vector<RenderInstance> instances;
        std::vector<DynamicTerrainSection> dynamic_terrain;
        std::size_t additive_flash_count{};
        std::vector<RenderInstance> ordered_instances;
        // Bound to owned ordered_instances, refreshed after packet ordering.
        RenderInstanceLookup instance_lookup;
        std::vector<std::uint64_t> skin_attachment_ids;
        std::vector<std::uint32_t> ordered_source_indices, order_scratch;
        std::vector<std::uint16_t> selected_lods, ordered_lods;
        std::vector<MonsterProjection> monster_projections;
        std::vector<VfxLightCandidate> light_candidates;
        std::vector<VfxDistortionCandidate> distortion_candidates;
        std::vector<LightView> view_lights;
        std::vector<std::uint64_t> transient_light_ids;
        std::optional<MonsterLodInstanceOrder> order;
        std::vector<const AnimationPoseRef *> poses_by_source;
        std::vector<std::uint32_t> original_source_ordinals;
        EntitySurfaceFrame entity_surfaces;
        std::vector<std::pair<std::uint64_t,std::uint8_t>> vfx_replacements;
        std::vector<MonsterLodPreparedLocalLight> local_shadow_consumers;
        std::vector<MonsterLodShadowWindow> vsm_windows, csm_windows;
        bool monster_lod_consumers_valid{}, vsm_skin_consumer{};

        void ReleaseBorrowed() noexcept
        {
            poses_by_source.clear();
            original_source_ordinals.clear();
            monster_projections.clear();
            light_candidates.clear();
            distortion_candidates.clear();
            view_lights.clear();
            transient_light_ids.clear();
            local_shadow_consumers.clear();
            vsm_windows.clear();
            csm_windows.clear();
            order.reset();
            monster_lod_consumers_valid = false;
            vsm_skin_consumer = false;
        }
    } prepared_scene_package;
    std::vector<PreparedArcherPalette> prepared_archer_palettes;
    std::shared_ptr<CanonicalSkinFrame> canonical_skin_current;
    std::shared_ptr<SubmittedInstanceFrame> canonical_instance_current;
    std::vector<std::shared_ptr<SubmittedInstanceFrame>> instance_history_frames;
    std::vector<std::shared_ptr<CanonicalSkinFrame>> canonical_skin_frames;
    GraphicsSettings applied_graphics;
    std::shared_ptr<const render_data::QualityProfiles> quality_profiles;
    [[nodiscard]] Result LoadQualityProfiles(const RendererConfig &);
    [[nodiscard]] const render_data::QualityProfile &QualityProfileFor(GraphicsQuality quality) const
    { return quality_profiles->profiles.at(static_cast<std::size_t>(quality)); }
    bool applied_graphics_available{};
    // Canonical request that last completed the native transaction.  The
    // detailed actual snapshot is derived on status query so allocation there
    // cannot turn a committed transaction into a rejection.
    GraphicsSettings last_applied_graphics_request;
    bool last_applied_graphics_request_available{};
    std::uint64_t graphics_settings_generation_high_watermark{};
    SettingsApplyResult graphics_settings_status;
#if defined(HS_DEVELOPMENT_TOOLS)
    RendererDiagnosticsRecorder diagnostics;
#endif
    struct SourceTimingHistory
    {
        SourceTimingEndpoint latest;
        DynamicResolutionSample qualified;
    };
    mutable std::unordered_map<std::uint32_t, SourceTimingHistory> timing_previous_source_endpoints;
#if defined(HS_DEVELOPMENT_TOOLS)
    // Capture-only pending completion snapshots. Both frame count and pass count are bounded.
    mutable std::vector<GpuPassTimings> pending_gpu_timings;
    mutable std::size_t pending_gpu_timing_passes{};
    mutable bool gpu_timing_stream_overflowed{};
    std::vector<RendererTranslucencyDiagnosticsSample> translucency_diagnostics_pending;
    RendererTranslucencyDiagnosticsStatus translucency_diagnostics_retired;
#endif
    [[nodiscard]] Result RetireLayeredTranslucency(TranslucencySystem &);
    ComPtr<ID3D12RootSignature> ui_draw_root;
    ComPtr<ID3D12PipelineState> ui_draw_pipeline;
    ComPtr<IDWriteFactory5> ui_dwrite_factory;
    ComPtr<IDWriteInMemoryFontFileLoader> ui_font_loader;
    ComPtr<IDWriteFontCollection1> ui_font_collection;
    std::wstring ui_font_family;
    ComPtr<ID3D12RootSignature> root_signature;
    ComPtr<ID3D12RootSignature> cluster_root_signature;
    ComPtr<ID3D12PipelineState> cluster_count_pipeline, cluster_prefix_pipeline, cluster_emit_pipeline;
    ComPtr<ID3D12PipelineState> cluster_occlusion_pipeline, cluster_retest_pipeline;
    std::array<ComPtr<ID3D12PipelineState>, kAuthoredMaterialNames.size()> cluster_scene_pipelines,
        cluster_shadow_pipelines, cluster_visibility_pipelines;
    ComPtr<ID3D12PipelineState> scene_pipeline;
    ComPtr<ID3D12PipelineState> shadow_pipeline;
    ComPtr<ID3D12PipelineState> environment_opaque_shadow_pipeline;
    std::array<ComPtr<ID3D12PipelineState>, kAuthoredMaterialNames.size()>
        environment_material_scene_pipelines;
    std::array<ComPtr<ID3D12PipelineState>, kAuthoredMaterialNames.size()>
        environment_material_shadow_pipelines;
    ComPtr<ID3D12PipelineState> particle_pipeline;
    ComPtr<ID3D12PipelineState> particle_mesh_pipeline;
    ComPtr<ID3D12PipelineState> ground_ring_pipeline;
    ComPtr<ID3D12PipelineState> ground_add_pipeline;
    ComPtr<ID3D12PipelineState> owner_mesh_pipeline;
    ComPtr<ID3D12PipelineState> vfx_flash_pipeline;
    ComPtr<ID3D12PipelineState> vfx_distortion_pipeline;
    ComPtr<ID3D12PipelineState> vfx_sprite_oit_pipeline;
    ComPtr<ID3D12PipelineState> slime_pipeline;
    ComPtr<ID3D12PipelineState> fresnel_shell_pipeline;
    ComPtr<ID3D12PipelineState> particle_compute_pipeline;
    ComPtr<ID3D12PipelineState> static_visibility_pipeline;
    ComPtr<ID3D12PipelineState> static_visibility_write_pipeline;
    ComPtr<ID3D12PipelineState> visibility_retest_pipeline;
    ComPtr<ID3D12PipelineState> depth_pyramid_reduce_pipeline;
    ComPtr<ID3D12PipelineState> skin_cache_pipeline;
    ComPtr<ID3D12PipelineState> skin_bounds_pipeline;
    ComPtr<ID3D12PipelineState> contact_clear_pipeline, contact_project_pipeline;
    ComPtr<ID3D12PipelineState> contact_soil_pipeline, contact_grass_pipeline;
    ComPtr<ID3D12PipelineState> ribbon_update_pipeline;
    ComPtr<ID3D12PipelineState> ribbon_args_pipeline;
    ComPtr<ID3D12PipelineState> ribbon_add_pipeline;
    ComPtr<ID3D12PipelineState> ribbon_oit_pipeline;
    // Auxiliary bits: SSS=1, environment specular=2, indirect diffuse=4; valid masks 0,1,2,3,7.
    std::array<ComPtr<ID3D12PipelineState>, 4> deferred_pipeline;
    ComPtr<ID3D12PipelineState> composite_pipeline;
    ComPtr<ID3D12PipelineState> temporal_pipeline;
    ComPtr<ID3D12PipelineState> bloom_extract_pipeline;
    ComPtr<ID3D12PipelineState> bloom_downsample_pipeline;
    ComPtr<ID3D12PipelineState> bloom_upsample_pipeline;
    ComPtr<ID3D12PipelineState> bloom_pipeline;
    ComPtr<ID3D12PipelineState> tone_map_pipeline;
    ComPtr<ID3D12PipelineState> fxaa_pipeline;
    ComPtr<ID3D12PipelineState> ui_pipeline;
    ComPtr<ID3D12CommandSignature> indexed_geometry_signature;
    std::unordered_map<ID3D12PipelineState *, ComPtr<ID3D12PipelineState>> virtual_shadow_indexed_pipelines;
    std::unordered_map<ID3D12PipelineState *, ComPtr<ID3D12PipelineState>> virtual_shadow_mesh_pipelines;
    std::unordered_map<ID3D12PipelineState *, ComPtr<ID3D12PipelineState>> virtual_shadow_level_indexed_pipelines;
    std::unordered_map<ID3D12PipelineState *, ComPtr<ID3D12PipelineState>> virtual_shadow_level_mesh_pipelines;
    ComPtr<ID3D12CommandSignature> cluster_draw_signature, cluster_mesh_signature;
    ComPtr<ID3D12CommandSignature> mesh_geometry_signature;
    struct MeshPipelinePair
    {
        ID3D12PipelineState *indexed{}; // Owned by the corresponding existing PSO field.
        ComPtr<ID3D12PipelineState> mesh;
    };
    std::vector<MeshPipelinePair> mesh_pipeline_pairs;
    ComPtr<ID3D12CommandSignature> ribbon_draw_signature;
    ComPtr<ID3D12PipelineState> visibility_pipeline, surface_resolve_pipeline;
    ComPtr<ID3D12PipelineState> opaque_visibility_pipeline, cluster_opaque_visibility_pipeline,
        opaque_two_sided_visibility_pipeline, cluster_opaque_two_sided_visibility_pipeline,
        cutout_visibility_pipeline, cluster_cutout_visibility_pipeline;
    [[nodiscard]] ID3D12PipelineState *EnvironmentVisibilityPipeline(std::size_t geometry, bool cluster) const
    {
        if (EnvironmentGeometryCutout(geometry))
            return cluster ? cluster_cutout_visibility_pipeline.Get() : cutout_visibility_pipeline.Get();
        const auto material = render_data::EnvironmentGeometryMaterialOrdinal(geometry);
        return cluster ? cluster_visibility_pipelines[material].Get()
                       : environment_material_visibility_pipelines[material].Get();
    }
    std::array<ComPtr<ID3D12PipelineState>, kAuthoredMaterialNames.size()> environment_material_visibility_pipelines;
    std::array<ComPtr<ID3D12PipelineState>, kAuthoredMaterialNames.size()> environment_material_resolve_pipelines;
    ComPtr<ID3D12PipelineState> raster_records_pipeline, visibility_clear_pipeline;
    ComPtr<ID3D12PipelineState> visibility_count_pipeline, visibility_prefix_pipeline;
    ComPtr<ID3D12PipelineState> visibility_scatter_pipeline;
    ComPtr<ID3D12CommandSignature> dispatch_signature;
    render_data::CharacterMetadataPackageData archer_owned_character;
    std::span<const CharacterClipHeader> archer_clips;
    render_data::CharacterAnimationExtensionData archer_named_animations;
    const render_data::AnimationDescriptor *archer_compiled_animation{};
    std::vector<render_data::PackedCharacterTransform> archer_packed_transforms, archer_named_packed_transforms;
    std::span<const std::uint16_t> archer_parents;
    std::span<const std::array<float, 16>> archer_inverse_bind_matrices;
    std::span<const CharacterLocalTransform> archer_transforms;
    std::span<const float> archer_upper_body_weights;
    std::vector<SkinnedVertex> archer_support_vertices;
    std::uint32_t archer_bone_count{};
    std::uint32_t archer_material_count{};
    std::span<const render_data::CharacterMaterialBinding> archer_material_bindings;
    float archer_ground_offset{};
    RenderGraphBuilder graph;
    RenderGraphBuilder texture_upload_graph;
#if defined(HS_DEVELOPMENT_TOOLS)
    GraphExecutionStats last_frame_graph_stats{};
#endif
    std::array<FrameGraphLayout, RenderGraphBuilder::RetainedPlanCapacity> graph_layouts{};
    std::vector<FrameGraphLayout::ResourceShape> graph_direct_shapes_scratch;
    std::vector<render_graph::ResourceAlias> graph_alias_scratch;
    std::uint64_t graph_layout_use_serial{};
    RenderGraphQueueExecutor graph_queue_executor;
    bool copy_queue_timestamp_queries_supported{};
    UINT rtv_stride{};
    UINT dsv_stride{};
    UINT srv_stride{};
    bool frame_submission_faulted{};
    std::array<GeometryPageDescriptorBank, kFrameCount> geometry_page_descriptor_banks{};
    struct FrameSamplerWrite
    {
        Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap;
        UINT anisotropy{};
    };
    std::array<FrameSamplerWrite, kFrameCount> frame_sampler_written{};
    std::uint64_t validation_errors{};
    RendererValidationStatus validation_status{};
#if defined(HS_DEVELOPMENT_TOOLS)
    ComPtr<ID3D12InfoQueue> validation_info_queue;
#endif
    std::uint32_t last_particle_count{};
    bool enhanced{};
    bool mesh_shader_supported{};
    bool mesh_shader_enabled{};
    bool particles_initialized{};
    bool particle_input_is_a{true};
    bool initialized{};
    bool com_initialized{};
#if defined(HS_DEVELOPMENT_TOOLS)
    bool imgui_initialized{};
#endif
    Tick last_particle_tick{};
    std::uint64_t render_session_id{};
};

} // namespace hs
