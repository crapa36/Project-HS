#pragma once
#include <hs/render_data/quality_profiles.hpp>

#include "renderer_light_list.hpp"
#include "renderer_virtual_shadow.hpp"
#include "renderer_local_shadow.hpp"
#include <hs/core/graphics_settings.hpp>
#include <hs/render_data/vfx_volume_input.hpp>
#include <cstddef>
#include <cstring>
#include <functional>
#include <string_view>
#include <vector>

namespace hs
{
#define HS_VM_NATIVE
#include "../../../Content/Shaders/volumetrics_abi.hlsli"
#undef HS_VM_NATIVE
using VolumetricShaderBinder = std::function<Result(ID3D12GraphicsCommandList *)>;
using VolumetricShaderReader = std::function<Result(std::string_view, std::vector<std::byte> &)>;
inline constexpr std::uint32_t kVolumetricDescriptorCount=VmExternalGradient;
inline constexpr std::uint32_t kVolumetricFrameDescriptorCount=VmExternalLocalShadow+VmExternalCountLocalShadow;
inline constexpr std::uint32_t kVolumetricGradientOffset=VmExternalGradient;
inline constexpr std::uint32_t kVolumetricLightOffset=VmExternalLight;
inline constexpr std::uint32_t kVolumetricShadowOffset=VmExternalShadow;
inline constexpr std::uint32_t kVolumetricLocalShadowOffset=VmExternalLocalShadow;
enum class VolumetricShape : std::uint32_t { Global, Box, Sphere };
struct alignas(16) VolumetricVolume
{
    DirectX::XMFLOAT4X4 world_to_local{};
    DirectX::XMFLOAT4 density_extinction{1.0f,0.01f,0.0f,0.0f};
    DirectX::XMFLOAT4 scattering{0.009f,0.009f,0.009f,0.0f};
    DirectX::XMUINT4 identity{};
};
static_assert(sizeof(VolumetricVolume)==112);
static_assert(offsetof(VolumetricVolume,density_extinction)==64);
struct alignas(16) VolumetricHeroVolume
{
    DirectX::XMFLOAT4X4 world_to_local{};
    DirectX::XMFLOAT4 optical{};
    DirectX::XMFLOAT4 albedo{},emission{};
    DirectX::XMUINT4 sampling{};
    DirectX::XMUINT4 effect_source{};
    DirectX::XMUINT4 owner_event{};
    DirectX::XMUINT4 episode_output{};
};
static_assert(sizeof(VolumetricHeroVolume)==176);
struct VolumetricHeroState
{
    VfxVolumeIdentity identity;
    VolumetricHeroVolume gpu;
    std::array<float,16> local_to_world;
    std::array<float,6> bounds;
    bool operator==(const VolumetricHeroState &other) const
    {
        return identity==other.identity && std::memcmp(&gpu,&other.gpu,sizeof(gpu))==0 &&
            local_to_world==other.local_to_world && bounds==other.bounds;
    }
};
using PreparedVfxHeroVolumes = std::vector<VolumetricHeroState>;
struct VolumetricCamera
{
    DirectX::XMFLOAT4X4 inverse_view_projection{},view_projection{},world_to_view{};
    DirectX::XMFLOAT3 origin{};
    float near_plane{},far_plane{};
};
struct VolumetricRevisions
{
    std::uint64_t scene{},light{},volume{},dynamic_scene{},probe_material{},probe_environment{};
    bool operator==(const VolumetricRevisions &) const = default;
};
struct VolumetricGuide
{
    ResourceVersion version{};
    ID3D12Resource *resource{};
};
struct VolumetricCompactShadow
{
    VolumetricGuide atlas;
    std::array<DirectX::XMFLOAT4X4,3> view_projection{};
    std::array<DirectX::XMFLOAT4,3> atlas_scale_offset{};
    DirectX::XMUINT4 identity{};
    float receiver_bias{};
};
struct VolumetricInputs
{
    VolumetricGuide depth,hdr;
    const LightListOutputs &lights;
    const VirtualShadowOutputs &shadows;
    const LocalShadowOutputs &local_shadows;
    VolumetricGuide probe_sh, probe_records;
    bool probe_ready{};
    DirectX::XMFLOAT3 sky_ambient{0.10f, 0.14f, 0.20f};
    DirectX::XMFLOAT3 primary_sun_toward{0.35f, 0.80f, 0.45f};
    bool has_primary_sun{};
    float aerial_start_m{18.0f};
    VolumetricCompactShadow compact_shadow;
    std::span<const VolumetricVolume> volumes;
    std::span<const VolumetricHeroState> hero_volumes;
    VolumetricGuide hero_blue_noise;
    VolumetricGuide hero_gradient;
    VolumetricGuide hero_noise_volume;
    VolumetricCamera camera,previous_camera;
    ViewExtent render_active;
    std::uint32_t frame_slot{};
    std::uint64_t frame_index{};
    CompletionSet completed;
    VolumetricRevisions revisions;
    bool reset_history{};
    VolumetricShaderBinder bind_shaders;
};
struct VolumetricTexture
{
    ResourceVersion version{};
    ID3D12Resource *resource{};
    D3D12_CPU_DESCRIPTOR_HANDLE srv{};
};
struct VolumetricOutputs
{
    VolumetricTexture cumulative_transport,resolved,filtered_scattering,column_depth;
    ResourceVersion constants;
    ID3D12Resource *constant_resource{};
    D3D12_CPU_DESCRIPTOR_HANDLE descriptor_suffix{};
    ViewExtent froxel_active,froxel_capacity;
    std::uint32_t slices{};
};
inline constexpr std::uint32_t kVolumetricImportConstants = 0;
inline constexpr std::uint32_t kVolumetricImportVolumes = 1;
inline constexpr std::uint32_t kVolumetricImportHeroes = 2;
inline constexpr std::uint32_t kVolumetricImportMedium = 3;
inline constexpr std::uint32_t kVolumetricImportPhase = 4;
inline constexpr std::uint32_t kVolumetricImportRaw = 5;
inline constexpr std::uint32_t kVolumetricImportCurrent = 6;
inline constexpr std::uint32_t kVolumetricImportCurrentDepth = 7;
inline constexpr std::uint32_t kVolumetricImportFiltered = 8;
inline constexpr std::uint32_t kVolumetricImportCumulativeTransport = 9;
inline constexpr std::uint32_t kVolumetricImportResolved = 10;
inline constexpr std::uint32_t kVolumetricImportPrevious = 11;
inline constexpr std::uint32_t kVolumetricImportPreviousDepth = 12;
inline constexpr std::uint32_t kVolumetricImportCount = 13;
struct VolumetricLayout
{
    std::uint64_t storage_generation{};
    std::array<ResourceVersion, 17> input_versions{};
    std::array<ResourceHandle, kVolumetricImportCount> imports{};
    std::array<ResourceVersion, 5> output_versions{};
    std::uint32_t first_pass{};
    bool history{}, hero{}, shadows{}, local_shadows{}, compact_shadow{};
    bool probe_ready{};
};
struct VolumetricShapeInput
{
    std::uint32_t frame_slot{};
    std::size_t volume_count{};
    std::span<const VolumetricHeroState> hero_volumes;
    bool reset_history{};
    std::uint64_t frame_index{};
    VolumetricRevisions revisions{};
    const VolumetricCamera *previous_camera{};
    ID3D12Resource *hero_blue_noise{}, *hero_gradient{}, *hero_noise_volume{};
    bool shadows{}, local_shadows{}, compact_shadow{};
};
struct VolumetricStorage;
class RendererPipelineCache;
class VolumetricCandidate
{
  public:
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
  private:
    std::shared_ptr<VolumetricStorage> storage_;
    friend class VolumetricSystem;
};
class VolumetricSystem
{
  public:
    VolumetricSystem();
    ~VolumetricSystem();
    VolumetricSystem(const VolumetricSystem &)=delete;
    VolumetricSystem &operator=(const VolumetricSystem &)=delete;
    [[nodiscard]] Result Prepare(ID3D12Device *,D3D12MA::Allocator *,
        GraphicsOptionalQuality,const render_data::QualityProfile &,ViewExtent capacity,std::uint32_t frame_slots,std::uint32_t max_volumes,
        const VolumetricShaderReader &,VolumetricCandidate &,RendererPipelineCache *cache=nullptr,
        bool hero_enabled=false) const;
    [[nodiscard]] Result Commit(VolumetricCandidate &&,const CompletionSet &completed);
    [[nodiscard]] Result Register(RenderGraphBuilder &,const VolumetricInputs &,VolumetricOutputs &,
        VolumetricLayout *layout=nullptr);
    [[nodiscard]] Result BindRetained(RenderGraphBuilder &,const VolumetricInputs &,
        const VolumetricLayout &,VolumetricOutputs &);
    [[nodiscard]] bool MatchesShape(const VolumetricShapeInput &,
        const VolumetricLayout &,bool probe_ready) const noexcept;
    [[nodiscard]] Result CompleteSubmission(const RenderGraphBuilder &,const CompletionSet &,bool success);
    void ResetHistory() noexcept;
    [[nodiscard]] Result ResetAfterCompletion(const CompletionSet &);
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
  private:
    [[nodiscard]] Result RegisterImpl(RenderGraphBuilder &,const VolumetricInputs &,
        VolumetricOutputs &,VolumetricLayout *,const VolumetricLayout *);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
