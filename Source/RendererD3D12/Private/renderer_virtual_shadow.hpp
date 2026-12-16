#pragma once

#include "render_graph.hpp"
#include "view_state.hpp"
#include "renderer_shadow_demand.hpp"
#include <hs/render_data/render_snapshot_values.hpp>
#include <DirectXMath.h>
#include <d3d12.h>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace hs
{
class RendererPipelineCache;
struct RendererConfig;
struct AllocationResource;
inline constexpr std::uint32_t kVirtualShadowInner = 128;
inline constexpr std::uint32_t kVirtualShadowTile = 132;
struct VirtualShadowViewFacts
{
    DirectX::XMFLOAT4 right{}, up{}, forward{};
    std::array<DirectX::XMFLOAT4, kVirtualShadowLevels> clipmaps{};
    std::array<DirectX::XMINT4, kVirtualShadowLevels> windows{};
    DirectX::XMFLOAT4 selection{};
};
struct CascadedShadowViewFacts
{
    DirectX::XMFLOAT4X4 light_view{};
    std::array<DirectX::XMFLOAT4X4,3> projections{};
    std::array<DirectX::XMFLOAT4,3> bounds{}; // Light-view XY minimum and maximum.
    std::array<float,3> texels{};
};
inline constexpr std::array<float, 3> kShadowCascadeExtentRatios{32.0f / 160.0f, 64.0f / 160.0f, 1.0f};
[[nodiscard]] inline bool PrepareCascadedShadowViewFacts(DirectX::XMFLOAT3 direction,
    DirectX::XMFLOAT3 target,float distance,std::uint32_t resolution,CascadedShadowViewFacts &facts) noexcept
{
    const std::array extents{distance * kShadowCascadeExtentRatios[0],
        distance * kShadowCascadeExtentRatios[1], distance * kShadowCascadeExtentRatios[2]};
    const auto light_direction=DirectX::XMVector3Normalize(DirectX::XMVectorSet(direction.x,direction.y,direction.z,0));
    const auto light_up=std::abs(DirectX::XMVectorGetY(light_direction))>0.99f
        ? DirectX::XMVectorSet(0,0,1,0) : DirectX::XMVectorSet(0,1,0,0);
    const auto light_view=DirectX::XMMatrixLookAtLH(DirectX::XMVectorScale(light_direction,-distance),
        DirectX::XMVectorZero(),light_up);
    DirectX::XMStoreFloat4x4(&facts.light_view,light_view);
    const auto center=DirectX::XMVector3TransformCoord(DirectX::XMLoadFloat3(&target),light_view);
    bool valid=std::isfinite(distance) && distance>0 && resolution!=0;
    for (std::size_t cascade=0;cascade<3;++cascade)
    {
        const float extent=extents[cascade],texel=extent/float(resolution);
        const float cx=std::round(DirectX::XMVectorGetX(center)/texel)*texel;
        const float cy=std::round(DirectX::XMVectorGetY(center)/texel)*texel;
        const float cz=DirectX::XMVectorGetZ(center),half=extent*0.5f;
        facts.bounds[cascade]={cx-half,cy-half,cx+half,cy+half}; facts.texels[cascade]=texel;
        const auto projection=DirectX::XMMatrixOrthographicOffCenterLH(cx-half,cx+half,cy-half,cy+half,
            cz+distance,cz-distance);
        DirectX::XMStoreFloat4x4(&facts.projections[cascade],DirectX::XMMatrixTranspose(light_view*projection));
        valid=valid && std::isfinite(cx) && std::isfinite(cy) && std::isfinite(cz) &&
            std::isfinite(texel) && texel>0;
    }
    return valid;
}
[[nodiscard]] inline bool PrepareVirtualShadowViewFacts(DirectX::XMFLOAT3 direction,
    DirectX::XMFLOAT3 center, const std::array<float,kVirtualShadowLevels> &extents,
    std::uint32_t side, VirtualShadowViewFacts &facts) noexcept
{
    const auto vector = DirectX::XMVectorSet(direction.x,direction.y,direction.z,0);
    const float length = DirectX::XMVectorGetX(DirectX::XMVector3Length(vector));
    if (!std::isfinite(length) || length <= 0.0f || side <= 2) return false;
    const auto forward = DirectX::XMVector3Normalize(vector);
    const auto seed = std::abs(DirectX::XMVectorGetY(forward)) > 0.95f
        ? DirectX::XMVectorSet(0,0,1,0) : DirectX::XMVectorSet(0,1,0,0);
    const auto right = DirectX::XMVector3Normalize(DirectX::XMVector3Cross(seed,forward));
    DirectX::XMStoreFloat4(&facts.right,right);
    DirectX::XMStoreFloat4(&facts.up,DirectX::XMVector3Cross(forward,right));
    DirectX::XMStoreFloat4(&facts.forward,forward);
    std::uint32_t table_base{};
    for (std::uint32_t level=0;level<kVirtualShadowLevels;++level)
    {
        const float extent=extents[level];
        if (!std::isfinite(extent) || extent<=0 || (level && extent<=extents[level-1])) return false;
        const float page=extent*2.0f/float(side);
        if (!std::isfinite(page) || page<=0 || page/float(kVirtualShadowInner)<=0) return false;
        const double x=std::floor(double(center.x*facts.right.x+center.y*facts.right.y+center.z*facts.right.z)/page);
        const double y=std::floor(double(center.x*facts.up.x+center.y*facts.up.y+center.z*facts.up.z)/page);
        if (!std::isfinite(x) || !std::isfinite(y) || x<double(INT32_MIN)+side || y<double(INT32_MIN)+side ||
            x>double(INT32_MAX)-side || y>double(INT32_MAX)-side) return false;
        facts.clipmaps[level]={page,page/float(kVirtualShadowInner),extent,0};
        facts.windows[level]={std::int32_t(x)-std::int32_t(side/2),std::int32_t(y)-std::int32_t(side/2),
            std::int32_t(side),std::int32_t(table_base)};
        table_base+=side*side;
    }
    facts.selection={center.x*facts.right.x+center.y*facts.right.y+center.z*facts.right.z,
        center.x*facts.up.x+center.y*facts.up.y+center.z*facts.up.z,
        1.0f/(float(side/2-1)*facts.clipmaps[0].x),0};
    return true;
}
inline constexpr std::uint32_t kVirtualShadowPassBit = 0x80000000u;

struct VirtualShadowCacheStatus
{
    std::uint64_t requested_bytes{}, admitted_bytes{};
    std::uint32_t physical_pages{};
    bool cpu_plan_prepared{};
};
enum class VirtualShadowFrontend : std::uint32_t { Indexed, Mesh };
struct VirtualShadowProfile
{
    bool enabled{};
    std::uint64_t cache_budget_bytes{}; // Authored capacity for both native guarded depth banks.
    std::uint64_t gpu_budget_bytes{}; // Entire service, including all frame buffers.
    std::uint32_t physical_pages{}, max_casters{}, max_receivers{};
    std::uint32_t filter_samples{};
    std::uint32_t command_capacity{}, frame_slots{3};
    std::uint32_t virtual_side{};
    ViewExtent render_capacity;
};
// Each group has exactly one native geometry/material/scene binding and frontend.
// Caller chooses its PSO and native IA/skin/material bindings using binding_key.
struct VirtualShadowDrawGroup
{
    std::uint64_t binding_key{};
    VirtualShadowFrontend frontend{VirtualShadowFrontend::Indexed};
    std::uint32_t index_count{}, first_index{};
    std::int32_t base_vertex{};
    std::uint32_t meshlet_count{};
};
struct VirtualShadowCaster
{
    DirectX::XMFLOAT4 current_bounds{}, previous_bounds{}; // Conservative world spheres.
    RenderInstance::Revisions current_revisions{}, previous_revisions{};
    std::uint64_t current_cut_revision{}, previous_cut_revision{};
    std::uint32_t instance_index{}, instance_generation{}, previous_generation{};
    std::uint32_t source_ref{}, geometry_record{}, draw_group{};
    bool present{true}, previous_present{};
    bool immutable_source{}, previous_immutable_source{};
    bool skin{}, wind{}, grass{};
    bool previous_skin{};
    std::uint32_t packed_half_extents{}; // Three UNORM10 world half extents relative to the current radius.
};
// The immutable source prefix is retained between frames; only the dynamic suffix
// is rebuilt. Iteration preserves one logical caster sequence without copying it.
struct ShadowCasterRange
{
    std::span<const VirtualShadowCaster> stable, dynamic;
    ShadowCasterRange()=default;
    ShadowCasterRange(std::span<const VirtualShadowCaster> a,std::span<const VirtualShadowCaster> b):stable(a),dynamic(b) {}
    ShadowCasterRange &operator=(std::span<const VirtualShadowCaster> value) { stable={}; dynamic=value; return *this; }
    [[nodiscard]] std::size_t size() const noexcept { return stable.size()+dynamic.size(); }
    [[nodiscard]] const VirtualShadowCaster &operator[](std::size_t i) const noexcept
    { return i<stable.size() ? stable[i] : dynamic[i-stable.size()]; }
    struct Iterator
    {
        const ShadowCasterRange *range{}; std::size_t index{};
        const VirtualShadowCaster &operator*() const noexcept { return (*range)[index]; }
        Iterator &operator++() noexcept { ++index; return *this; }
        bool operator!=(const Iterator &other) const noexcept { return index!=other.index; }
    };
    [[nodiscard]] Iterator begin() const noexcept { return {this,0}; }
    [[nodiscard]] Iterator end() const noexcept { return {this,size()}; }
};
struct VirtualShadowReceiver
{
    // World AABB. minimum.w is reserved and must be 0.
    // maximum.w: 0 world-query enclosure; 1 camera-only GPU feedback envelope
    // whose CPU coverage proof is the independent actual-draw surface range.
    // Only maximum.w 1 pages take dynamic casters. Keep the 32-byte GPU payload.
    DirectX::XMFLOAT4 minimum{}, maximum{};
};
struct alignas(16) GpuShadowPageEntry
{
    std::int32_t x{}, y{};
    std::uint32_t level{}, physical{UINT32_MAX};
    std::uint32_t epoch{}, flags{}, publication{}, reserved{};
};
struct alignas(16) GpuShadowDrawRecord
{
    std::uint32_t geometry_record{}, source_ref{}, instance_index{}, instance_generation{};
    std::uint32_t page_entry{}, layer{}, draw_group{}, view{};
};
static_assert(sizeof(GpuShadowPageEntry)==32);
static_assert(sizeof(GpuShadowDrawRecord)==32);
#define HS_VSM_NATIVE
#include "../../../Content/Shaders/virtual_shadow_abi.hlsli"
#undef HS_VSM_NATIVE
static_assert(kVirtualShadowLevels==HS_VSM_LEVELS);
inline constexpr std::uint32_t kVirtualShadowDynamicUavSlot = VirtualShadowGraphicsSrvCount;
inline constexpr std::uint32_t kVirtualShadowDescriptorCount = VirtualShadowGraphicsSrvCount + 1;

struct VirtualShadowNativeRead { ResourceVersion version; Access access{Access::ShaderRead}; };
struct VirtualShadowDrawBatch
{
    VirtualShadowDrawGroup group;
    std::uint32_t group_index{}, maximum_commands{};
    std::uint64_t argument_offset{}, count_offset{};
    bool level_draw{};
};
struct VirtualShadowOutputs
{
    ResourceVersion metadata, page_table, static_bank, dynamic_bank, draw_records;
    std::array<ID3D12Resource *,5> resources{};
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE,kVirtualShadowDescriptorCount> srvs{};
    D3D12_CPU_DESCRIPTOR_HANDLE static_depth_view{};
    ID3D12Resource *indexed_arguments{}, *mesh_arguments{}, *counts_resource{};
};
struct VirtualShadowInputs
{
    ShadowSurfaceReceiverRange surface_receivers;
    ViewId view_id;
    LightView light; // Currently selected requested Directional; lookup checks its stable identity.
    DirectX::XMFLOAT3 view_origin{};
    DirectX::XMFLOAT4X4 inverse_view_projection{}; // Camera-relative, row-major.
    std::array<float,kVirtualShadowLevels> coverage_extents{};
    float depth_span{}; // Stable epoch span covering off-camera casters; not camera near/far.
    ViewExtent render_active;
    std::uint32_t frame_slot{};
    std::uint64_t rendered_frame_id{};
    CompletionSet completed;
    ResourceVersion depth;
    ShadowCasterRange casters; // All world candidates; complete resident LOD/proxy.
    std::uint64_t stable_caster_revision{}; // Nonzero, monotonically changed after submission settles.
    std::uint32_t stable_draw_group_count{}; // Stable casters reference only this draw_groups prefix.
    DirectX::XMFLOAT4 sway{};
    std::span<const std::uint32_t> swaying, sway_changed;
    std::span<const VirtualShadowReceiver> receivers; // Visible transparent bounds + volume ranges.
    std::span<const VirtualShadowDrawGroup> draw_groups;
    std::span<const VirtualShadowNativeRead> native_reads; // Canonical geometry/instances/SkinCache/material.
    // Called once per bank after GPU indirect tile clear. Rebind the main root,
    // table32 suffix and native resources; preserve the supplied full-bank DSV,
    // viewport/scissor. Execute each batch using main-root signatures:
    // root6 DWORD0 + DRAW_INDEXED (24B) / DISPATCH_MESH (16B). Only virtual mesh batches read a GPU command count.
    std::function<Result(RenderPassContext &, const VirtualShadowOutputs &,
        std::span<const VirtualShadowDrawBatch>)> draw;
    std::function<void(PassBuilder &)> declare_material_sampling;
};
struct VirtualShadowTargets;
struct VirtualShadowFramePlan
{
    VirtualShadowConstants constants;
  private:
    std::shared_ptr<VirtualShadowTargets> targets;
    ShadowCasterRange casters;
    std::span<const std::uint32_t> sway_changed;
    std::span<const VirtualShadowReceiver> receivers;
    std::span<const VirtualShadowDrawGroup> groups;
    LightView light;
    ViewId view_id;
    std::array<float,kVirtualShadowLevels> coverage_extents{};
    float depth_span{};
    std::uint64_t rendered_frame_id{}, stable_caster_revision{};
    std::uint32_t frame_slot{};
    ShadowSurfaceReceiverRange surface_receivers;
    std::vector<ShadowCommandSegment> command_segments;
    bool prepared{};
    friend class VirtualShadowSystem;
};
struct VirtualShadowLayout
{
    struct Pass { std::uint32_t declaration_index{}, id{}; };
    std::uint64_t target_generation{};
    std::array<ResourceHandle,14> imports{};
    std::array<Pass,11> passes{};
    std::uint32_t pass_count{};
    ResourceVersion depth{};
    std::vector<VirtualShadowNativeRead> native_reads;
    bool reset{}, material_sampling{};
};
class VirtualShadowCandidate
{
  public:
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept; // GPU allocations only.
  private:
    std::shared_ptr<VirtualShadowTargets> targets_;
    friend class VirtualShadowSystem;
};
// A partial submission faults the cache. Only a successful submission commits the epoch.
class VirtualShadowSystem
{
  public:
    using ShaderReader=std::function<Result(std::string_view,std::vector<std::byte> &)>;
    VirtualShadowSystem();
    ~VirtualShadowSystem();
    VirtualShadowSystem(const VirtualShadowSystem &)=delete;
    VirtualShadowSystem &operator=(const VirtualShadowSystem &)=delete;
    [[nodiscard]] Result Prepare(ID3D12Device *,D3D12MA::Allocator *,const VirtualShadowProfile &,
        const ShaderReader &,VirtualShadowCandidate &,RendererPipelineCache *cache=nullptr) const;
    [[nodiscard]] Result Commit(VirtualShadowCandidate &&,const CompletionSet &completed);
    // Per-frame CPU diagnostics only; committed native cache state is untouched.
    void BeginFramePolicy() noexcept;
    // CPU views stay unchanged until Register; only graph/native resource versions
    // may be supplied later. Register consumes this exact view/frame/slot plan.
    [[nodiscard]] Result PrepareFrame(const VirtualShadowInputs &, VirtualShadowFramePlan &);
    [[nodiscard]] Result Register(RenderGraphBuilder &,const VirtualShadowInputs &,
        const VirtualShadowFramePlan &,VirtualShadowOutputs &,VirtualShadowLayout *layout=nullptr);
    [[nodiscard]] Result BindRetained(RenderGraphBuilder &,const VirtualShadowInputs &,
        const VirtualShadowFramePlan &,const VirtualShadowLayout &,VirtualShadowOutputs &);
    [[nodiscard]] bool MatchesShape(const VirtualShadowFramePlan &,bool material_sampling,
        const VirtualShadowLayout &) const noexcept;
    [[nodiscard]] Result CompleteSubmission(const RenderGraphBuilder &,const CompletionSet &,bool success);
    [[nodiscard]] Result ResetAfterCompletion(const CompletionSet &);
    [[nodiscard]] VirtualShadowCacheStatus CacheStatus() const noexcept;
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
    [[nodiscard]] std::uint32_t ActiveVirtualSide() const noexcept;
    [[nodiscard]] std::array<const AllocationResource *, 7> DiagnosticResources() const noexcept;
    // Called only after all old submissions have reliably completed.
  private:
    [[nodiscard]] bool MatchesLayout(const VirtualShadowInputs &,
        const VirtualShadowFramePlan &,const VirtualShadowLayout &) const noexcept;
    [[nodiscard]] Result RegisterImpl(RenderGraphBuilder &,const VirtualShadowInputs &,
        const VirtualShadowFramePlan &,VirtualShadowOutputs &,VirtualShadowLayout *,
        const VirtualShadowLayout *);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace hs
