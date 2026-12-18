#pragma once

#include "renderer_local_shadow.hpp"
#include "d3d12_resources.hpp"

#include <D3D12MemAlloc.h>
#include <wrl/client.h>
#include <utility>

namespace hs
{
namespace local_shadow_detail
{
inline Result Failure(ErrorCode code,std::string message)
{return Result::Failure(code,"hs_renderer_local_shadow",std::move(message));}
struct IndexedCommand{std::uint32_t pass;D3D12_DRAW_INDEXED_ARGUMENTS draw;};
struct MeshCommand{std::uint32_t pass;D3D12_DISPATCH_MESH_ARGUMENTS draw;};
static_assert(sizeof(IndexedCommand)==24);static_assert(sizeof(MeshCommand)==16);
struct ChangedCaster{const VirtualShadowCaster *source{};bool current_static{},previous_static{};};
struct RankedLight{const LightView *light{};double priority{};};
struct SelectedLight
{
    const LightView *light{};GpuLocalShadowRecord record;UINT old_slot{},slot{};
    std::array<UINT,2> dirty{};std::size_t draw_end{};
};
}

struct LocalShadowStorage
{
    struct CachedLight
    {
        LightView light;std::uint32_t valid_faces{},face_count{};bool occupied{},selected{};
        std::array<UINT,kLocalShadowMaximumFaces> face_tiles{};
    };
    struct Frame
    {
        AllocationResource upload,metadata,records,draws,indexed,mesh;
        std::byte *mapped{};CompletionSet completion;
        std::uint64_t record_generation{};
        std::array<std::vector<VirtualShadowDrawBatch>,2> batches;
        std::array<std::vector<D3D12_RECT>,2> clears;
        std::vector<std::shared_ptr<const void>> owners;
        ~Frame(){if(mapped&&upload.resource)upload.resource->Unmap(0,nullptr);}
        Frame()=default;Frame(const Frame &)=delete;Frame &operator=(const Frame &)=delete;
        Frame(Frame &&other)noexcept:upload(std::move(other.upload)),metadata(std::move(other.metadata)),records(std::move(other.records)),
            draws(std::move(other.draws)),indexed(std::move(other.indexed)),mesh(std::move(other.mesh)),
            mapped(std::exchange(other.mapped,nullptr)),completion(other.completion),
            record_generation(other.record_generation),
            batches(std::move(other.batches)),
            clears(std::move(other.clears)),owners(std::move(other.owners)){}
    };
    Microsoft::WRL::ComPtr<ID3D12Device> device;Microsoft::WRL::ComPtr<D3D12MA::Allocator> allocator;
    LocalShadowProfile profile;ViewExtent extent;UINT columns{},stride{},dsv_stride{};
    std::uint64_t allocated{},record_offset{64},draw_offset{},indexed_offset{},mesh_offset{};
    AllocationResource static_bank,dynamic_bank;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> srvs,dsvs;
    std::vector<Frame> frames;std::vector<CachedLight> cache;
    std::shared_ptr<const void> opacity_owner;
    std::vector<LocalShadowOpacityBinding> opacity_bindings;
    CompletionSet completion;std::uint64_t generation{};bool initialized{},usable{true};
    D3D12_CPU_DESCRIPTOR_HANDLE Srv(UINT frame,UINT offset)const
    {auto h=srvs->GetCPUDescriptorHandleForHeapStart();h.ptr+=SIZE_T(frame*kLocalShadowDescriptorCount+offset)*stride;return h;}
    D3D12_CPU_DESCRIPTOR_HANDLE Dsv(UINT index)const
    {auto h=dsvs->GetCPUDescriptorHandleForHeapStart();h.ptr+=SIZE_T(index)*dsv_stride;return h;}
};

struct LocalShadowSystem::Impl
{
    struct Import{AllocationResource *resource;ResourceHandle handle;};
    std::shared_ptr<LocalShadowStorage> storage;
    std::uint64_t next_generation{};
    struct Pending{const RenderGraphBuilder *graph{};UINT slot{};std::vector<Import> imports;
        std::vector<LocalShadowStorage::CachedLight> cache;LocalShadowStatus status;
        std::shared_ptr<const void> opacity_owner;std::vector<LocalShadowOpacityBinding> opacity_bindings;
        std::vector<LocalShadowLightReference> light_records;}pending;
    LocalShadowStatus status;
    struct StableClassification
    {
        std::shared_ptr<const void> owner;
        std::uint64_t revision{};
        std::size_t count{}, groups{};
        std::vector<std::vector<std::size_t>> buckets;
        std::vector<std::size_t> changed, dynamic_changed;
        std::vector<std::uint8_t> temporal_opacity_groups;
    } stable;
    // Persistent per-frame scratch buffers reused across PrepareFrameRecordData calls.
    std::vector<local_shadow_detail::RankedLight> scratch_ranked;
    std::vector<local_shadow_detail::ChangedCaster> scratch_changed_static, scratch_changed_dynamic;
    std::vector<std::size_t> scratch_bucket_counts, scratch_bucket_offsets, scratch_bucket_cursors;
    std::vector<const VirtualShadowCaster *> scratch_ordered_casters;
    std::vector<local_shadow_detail::SelectedLight> scratch_selected;
    std::vector<GpuShadowDrawRecord> scratch_draws;
    std::vector<std::uint8_t> scratch_used_tiles;
    std::vector<GpuLocalShadowRecord> scratch_records;
};
} // namespace hs
