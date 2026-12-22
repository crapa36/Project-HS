#pragma once

#include "renderer_virtual_shadow.hpp"
#include "../../../Content/Shaders/local_shadow_abi.hlsli"

#include <string>

namespace hs
{
inline constexpr std::uint32_t kLocalShadowPassBit = 0x40000000u;
inline constexpr std::uint32_t kLocalShadowDescriptorCount = HS_LOCAL_SHADOW_DESCRIPTOR_COUNT;
enum LocalShadowSrvSlot : std::uint32_t {
#define HS_LOCAL_SHADOW_SLOT(name,slot,type,shader) LocalShadowSrv##name = slot,
    HS_LOCAL_SHADOW_SRVS(HS_LOCAL_SHADOW_SLOT)
#undef HS_LOCAL_SHADOW_SLOT
};
static_assert(LocalShadowSrvDrawRecords + 1 == kLocalShadowDescriptorCount);
inline constexpr std::uint32_t kLocalShadowGuard = 2;
inline constexpr std::uint32_t kLocalShadowMaximumFaces = 6;

inline bool LocalShadowCasterChanged(const VirtualShadowCaster &c, bool current_static, bool previous_static) noexcept
{
    const auto &a=c.current_bounds;const auto &b=c.previous_bounds;
    return c.present!=c.previous_present||c.instance_generation!=c.previous_generation||
        c.current_revisions!=c.previous_revisions||c.current_cut_revision!=c.previous_cut_revision||
        a.x!=b.x||a.y!=b.y||a.z!=b.z||a.w!=b.w||current_static!=previous_static;
}
inline bool LocalShadowDynamicCasterChanged(const VirtualShadowCaster &c, bool current_static, bool previous_static) noexcept
{
    const bool current=c.present&&!current_static, previous=c.previous_present&&!previous_static;
    if(!current&&!previous)return false;
    return (current&&(c.skin||c.wind))||
        LocalShadowCasterChanged(c,current_static,previous_static)||c.skin!=c.previous_skin;
}

struct LocalShadowProfile
{
    std::uint64_t byte_budget{};
    std::uint32_t maximum_lights{}, face_resolution{}, max_casters{}, max_draw_groups{};
    std::uint32_t filter_samples{};
    std::uint32_t command_capacity{}, frame_slots{3};
    float normal_bias_m{0.002f}, depth_bias{0.0001f};
};
struct alignas(16) LocalShadowMetadata
{
    DirectX::XMUINT4 counts{};
    DirectX::XMFLOAT4 bank{};
    DirectX::XMFLOAT4 options{};
    DirectX::XMUINT4 frame{};
};
struct alignas(16) GpuLocalShadowRecord
{
    DirectX::XMUINT4 identity{};
    DirectX::XMUINT4 revision{};
    DirectX::XMFLOAT4 position_range{}, direction_cos_outer{}, parameters{};
    std::array<DirectX::XMFLOAT4X4,kLocalShadowMaximumFaces> world_to_clip{};
    std::array<DirectX::XMFLOAT4,kLocalShadowMaximumFaces> atlas_tiles{};
    DirectX::XMUINT4 state{};
};
static_assert(sizeof(LocalShadowMetadata)==HS_LOCAL_SHADOW_METADATA_BYTES);
static_assert(offsetof(LocalShadowMetadata,counts)==HS_LOCAL_SHADOW_METADATA_COUNTS);
static_assert(offsetof(LocalShadowMetadata,bank)==HS_LOCAL_SHADOW_METADATA_BANK);
static_assert(sizeof(GpuLocalShadowRecord)==HS_LOCAL_SHADOW_RECORD_BYTES);
static_assert(offsetof(GpuLocalShadowRecord,identity)==HS_LOCAL_SHADOW_RECORD_IDENTITY);
static_assert(offsetof(GpuLocalShadowRecord,revision)==HS_LOCAL_SHADOW_RECORD_REVISION);
static_assert(offsetof(GpuLocalShadowRecord,position_range)==HS_LOCAL_SHADOW_RECORD_POSITION_RANGE);
static_assert(offsetof(GpuLocalShadowRecord,direction_cos_outer)==HS_LOCAL_SHADOW_RECORD_DIRECTION);
static_assert(offsetof(GpuLocalShadowRecord,parameters)==HS_LOCAL_SHADOW_RECORD_PARAMETERS);
static_assert(offsetof(GpuLocalShadowRecord,world_to_clip)==HS_LOCAL_SHADOW_RECORD_MATRICES);
static_assert(offsetof(GpuLocalShadowRecord,atlas_tiles)==HS_LOCAL_SHADOW_RECORD_TILES);
static_assert(offsetof(GpuLocalShadowRecord,state)==HS_LOCAL_SHADOW_RECORD_STATE);
static_assert(sizeof(DirectX::XMFLOAT4X4)==HS_LOCAL_SHADOW_MATRIX_BYTES);
static_assert(sizeof(DirectX::XMFLOAT4)==HS_LOCAL_SHADOW_VECTOR_BYTES);
static_assert(sizeof(GpuShadowDrawRecord)==HS_LOCAL_SHADOW_DRAW_BYTES);

struct LocalShadowStatus
{
    bool enabled{};
    std::uint32_t requested_lights{}, selected_lights{}, unsupported_lights{}, budget_lights{}, overflow_lights{};
    std::uint64_t allocated_bytes{};
    std::string reason;
};
struct LocalShadowLightReference
{
    std::uint64_t stable_id{}, revision{};
    std::uint32_t generation{}, record_index{};
    LightType type{};
};
struct LocalShadowOutputs
{
    ResourceVersion metadata, records, static_bank, dynamic_bank, draw_records;
    ResourceVersion indexed_commands, mesh_commands;
    std::array<ID3D12Resource *,kLocalShadowDescriptorCount> resources{};
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE,kLocalShadowDescriptorCount> srvs{};
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE,2> depth_views{};
    ID3D12Resource *indexed_arguments{}, *mesh_arguments{};
    std::span<const LocalShadowLightReference> light_records;
};
struct LocalShadowOpacityBinding
{
    ID3D12Resource *resource{};
    std::uint64_t revision{};
    std::uint32_t texture_id{}, first_mip{}, resident_mip{};
    bool operator==(const LocalShadowOpacityBinding &) const = default;
};
// The owner keeps the stable span alive; without one, or without a revision, nothing may be reused.
struct StableCasterSnapshot
{
    std::shared_ptr<const void> owner;
    StableCasterRevision revision{};
    [[nodiscard]] bool Reusable() const noexcept { return owner && revision != StableCasterRevision::NotReusable; }
    bool operator==(const StableCasterSnapshot &) const = default;
};
struct LocalShadowInputs
{
    std::span<const LightView> lights;
    DirectX::XMFLOAT3 camera_position{};
    std::uint64_t rendered_frame_id{};
    std::shared_ptr<const void> opacity_owner;
    std::vector<LocalShadowOpacityBinding> opacity_bindings;
    std::uint32_t frame_slot{};
    CompletionSet completed;
    bool reset_cache{};
    ShadowCasterRange casters;
    StableCasterSnapshot stable_caster_snapshot;
    std::uint32_t stable_draw_group_count{};
    std::span<const VirtualShadowDrawGroup> draw_groups;
    std::vector<std::uint8_t> temporal_opacity_groups;
};
struct LocalShadowGraphInputs
{
    std::span<const VirtualShadowNativeRead> native_reads;
    std::vector<std::shared_ptr<const void>> owners;
    std::function<Result(RenderPassContext &,const LocalShadowOutputs &,
        std::span<const VirtualShadowDrawBatch>)> draw;
    std::function<void(PassBuilder &)> declare_material_sampling;
};
struct LocalShadowLayout
{
    std::uint64_t storage_generation{};
    std::array<ResourceHandle,8> imports{};
    std::array<ResourceVersion,7> outputs{};
    std::uint32_t first_pass{};
    std::vector<VirtualShadowNativeRead> native_reads;
    bool initialized{}, material_sampling{};
    std::array<bool,2> sampled_layers{};
};
struct LocalShadowFramePlanData;
struct LocalShadowFramePlan
{
    std::array<bool,2> has_batches{};
  private:
    std::shared_ptr<LocalShadowFramePlanData> data;
    friend class LocalShadowSystem;
};
struct LocalShadowStorage;
class LocalShadowCandidate
{
  public:
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
  private:
    std::shared_ptr<LocalShadowStorage> storage_;
    friend class LocalShadowSystem;
};
class LocalShadowSystem
{
  public:
    LocalShadowSystem();
    ~LocalShadowSystem();
    LocalShadowSystem(const LocalShadowSystem &)=delete;
    LocalShadowSystem &operator=(const LocalShadowSystem &)=delete;
    [[nodiscard]] Result Prepare(ID3D12Device *,D3D12MA::Allocator *,const LocalShadowProfile &,
        LocalShadowCandidate &) const;
    [[nodiscard]] Result Commit(LocalShadowCandidate &&,const CompletionSet &completed);
    [[nodiscard]] Result PrepareFrameRecordData(LocalShadowInputs &&,LocalShadowFramePlan &);
    [[nodiscard]] Result Register(RenderGraphBuilder &,const LocalShadowGraphInputs &,
        LocalShadowFramePlan &,LocalShadowOutputs &,LocalShadowLayout *layout=nullptr);
    [[nodiscard]] Result BindRetained(RenderGraphBuilder &,const LocalShadowGraphInputs &,
        LocalShadowFramePlan &,const LocalShadowLayout &,LocalShadowOutputs &);
    [[nodiscard]] bool MatchesShape(const LocalShadowFramePlan &,bool material_sampling,
        const LocalShadowLayout &) const noexcept;
    [[nodiscard]] Result CompleteSubmission(const RenderGraphBuilder &,const CompletionSet &,bool success);
    [[nodiscard]] Result ResetAfterCompletion(const CompletionSet &);
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
    [[nodiscard]] LocalShadowStatus Status() const;
  private:
    [[nodiscard]] bool MatchesLayout(const LocalShadowGraphInputs &,
        const LocalShadowFramePlan &,const LocalShadowLayout &) const noexcept;
    [[nodiscard]] Result RegisterImpl(RenderGraphBuilder &,const LocalShadowGraphInputs &,
        LocalShadowFramePlan &,LocalShadowOutputs &,LocalShadowLayout *,
        const LocalShadowLayout *);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
