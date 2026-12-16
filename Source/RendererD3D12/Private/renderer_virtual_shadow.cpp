#include "renderer_virtual_shadow.hpp"
#include "d3d12_resources.hpp"
#include "renderer_diagnostics.hpp"
#include "renderer_pipeline_cache.hpp"
#include "renderer_content.hpp"
#include <hs/renderer/renderer.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <string>
#include <utility>
#include <wrl/client.h>

namespace hs
{
using Microsoft::WRL::ComPtr;
namespace
{
constexpr std::uint32_t kComputeSrvs = VirtualShadowComputeSrvCount;
constexpr std::uint32_t kResidentPageStride = 4 * sizeof(std::uint32_t);
constexpr std::uint32_t kComputeUavs = VirtualShadowComputeUavCount, kComputeDescriptors = kComputeSrvs+kComputeUavs;
constexpr std::uint32_t kIndexedStride = 24, kMeshStride = 16, kClearStride = 20;
constexpr std::uint32_t kGpuSegmentStride=32;
constexpr std::uint32_t kSegmentMetadataOffset=512;
struct alignas(16) GpuCaster
{
    DirectX::XMFLOAT4 current_bounds, previous_bounds;
    DirectX::XMUINT4 draw, properties;
};
struct alignas(16) GpuCommandSegment
{
    std::uint32_t first{}, capacity{}, index_count{}, first_index{};
    std::int32_t base_vertex{};
    std::uint32_t meshlet_count{}, frontend{}, reserved{};
};
static_assert(sizeof(GpuCaster) == 64);
static_assert(sizeof(GpuCommandSegment)==kGpuSegmentStride);
static_assert(sizeof(VirtualShadowReceiver) == 32);
Result Invalid(std::string_view message)
{
    return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12", std::string(message));
}
D3D12_RESOURCE_DESC Buffer(std::uint64_t bytes, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE)
{
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; d.Width = std::max<std::uint64_t>(bytes, 4);
    d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1;
    d.SampleDesc = {1, 0}; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; d.Flags = flags;
    return d;
}
D3D12_RESOURCE_DESC BankDescription(ViewExtent extent,
    D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)
{
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = extent.width;
    d.Height = extent.height; d.DepthOrArraySize = 1; d.MipLevels = 1;
    d.Format = DXGI_FORMAT_R32_TYPELESS; d.SampleDesc = {1, 0};
    d.Flags = flags;
    return d;
}
void TextureUav(ID3D12Device *device, ID3D12Resource *resource, D3D12_CPU_DESCRIPTOR_HANDLE handle)
{
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{}; d.Format = DXGI_FORMAT_R32_UINT;
    d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    device->CreateUnorderedAccessView(resource, nullptr, &d, handle);
}
bool Add(std::uint64_t &total, std::uint64_t amount)
{
    if (amount > UINT64_MAX - total) return false;
    total += amount; return true;
}
bool Finite(DirectX::XMFLOAT4 value)
{
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) && std::isfinite(value.w);
}
bool Same(DirectX::XMFLOAT4 a, DirectX::XMFLOAT4 b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w;
}
float Dot(DirectX::XMFLOAT3 a, DirectX::XMFLOAT4 b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
D3D12_CPU_DESCRIPTOR_HANDLE Cpu(ID3D12DescriptorHeap *heap, std::uint32_t index, std::uint32_t stride)
{
    auto handle = heap->GetCPUDescriptorHandleForHeapStart(); handle.ptr += SIZE_T(index)*stride; return handle;
}
D3D12_GPU_DESCRIPTOR_HANDLE Gpu(ID3D12DescriptorHeap *heap, std::uint32_t index, std::uint32_t stride)
{
    auto handle = heap->GetGPUDescriptorHandleForHeapStart(); handle.ptr += UINT64(index)*stride; return handle;
}
void RawSrv(ID3D12Device *device, ID3D12Resource *resource, D3D12_CPU_DESCRIPTOR_HANDLE handle)
{
    D3D12_SHADER_RESOURCE_VIEW_DESC d{}; d.Format = DXGI_FORMAT_R32_TYPELESS;
    d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER; d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Buffer.NumElements = static_cast<UINT>(resource->GetDesc().Width / 4); d.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    device->CreateShaderResourceView(resource, &d, handle);
}
void StructuredSrv(ID3D12Device *device, ID3D12Resource *resource, std::uint32_t stride, D3D12_CPU_DESCRIPTOR_HANDLE handle)
{
    D3D12_SHADER_RESOURCE_VIEW_DESC d{}; d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Buffer.StructureByteStride = stride; d.Buffer.NumElements = static_cast<UINT>(resource->GetDesc().Width / stride);
    device->CreateShaderResourceView(resource, &d, handle);
}
void TextureSrv(ID3D12Device *device, ID3D12Resource *resource, DXGI_FORMAT format, D3D12_CPU_DESCRIPTOR_HANDLE handle)
{
    D3D12_SHADER_RESOURCE_VIEW_DESC d{}; d.Format = format; d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; d.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(resource, &d, handle);
}
void Uav(ID3D12Device *device, ID3D12Resource *resource, std::uint32_t stride, D3D12_CPU_DESCRIPTOR_HANDLE handle)
{
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{}; d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    d.Buffer.NumElements = static_cast<UINT>(resource->GetDesc().Width / (stride ? stride : 4));
    d.Buffer.StructureByteStride = stride;
    if (!stride) { d.Format = DXGI_FORMAT_R32_TYPELESS; d.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW; }
    device->CreateUnorderedAccessView(resource, nullptr, &d, handle);
}
ShadowDemandFacts DemandFacts(const VirtualShadowInputs &in,const VirtualShadowConstants &c)
{
    ShadowDemandFacts facts;
    facts.right={c.light_right.x,c.light_right.y,c.light_right.z,c.light_right.w};
    facts.up={c.light_up.x,c.light_up.y,c.light_up.z,c.light_up.w};
    for(std::size_t i=0;i<kVirtualShadowLevels;++i)
        facts.live_windows[i]={c.windows[i].x,c.windows[i].y,c.windows[i].z,c.clipmaps[i].x,2.0*c.clipmaps[i].y};
    facts.draw_group_count=static_cast<std::uint32_t>(in.draw_groups.size());
    return facts;
}
} // namespace

struct VirtualShadowTargets
{
    struct FrameSlot
    {
        AllocationResource upload, metadata, casters, receivers, pages, requests, draws;
        AllocationResource indexed, mesh, counts, clear, page_draw_counts;
        std::byte *mapped{};
        CompletionSet completion;
        std::uint64_t stable_revision{}, pending_stable_revision{};
        std::vector<VirtualShadowDrawBatch> batches;
        std::array<std::size_t,2> batch_begins{},batch_counts{};
    };
    VirtualShadowProfile profile;
    ViewExtent extent;
    std::uint32_t columns{}, entries{}, words{}, descriptor_stride{}, dsv_stride{};
    std::uint64_t allocated{}, upload_bytes{}, caster_offset{512}, receiver_offset{},segment_offset{};
    std::uint64_t generation{};
    ComPtr<ID3D12Device> device;
    ComPtr<D3D12MA::Allocator> allocator;
    VirtualShadowSystem::ShaderReader reader;
    RendererPipelineCache *cache{};
    AllocationResource residents, static_bank, dynamic_bank;
    std::vector<FrameSlot> frames;
    ComPtr<ID3D12DescriptorHeap> compute_heap, srv_heap, dsv_heap;
    ComPtr<ID3D12RootSignature> root;
    std::array<ComPtr<ID3D12PipelineState>, 6> compute;
    ComPtr<ID3D12PipelineState> clear_pso, dynamic_seed_pso;
    ComPtr<ID3D12CommandSignature> clear_signature;
    CompletionSet lease;
    bool banks_initialized{};
    ~VirtualShadowTargets()
    {
        for (auto &f : frames)
            if (f.mapped && f.upload.resource) f.upload.resource->Unmap(0, nullptr);
    }
};

namespace
{
Result Allocate(VirtualShadowTargets &t, AllocationResource &r, const D3D12_RESOURCE_DESC &description, bool upload = false)
{
    D3D12MA::ALLOCATION_DESC allocation{};
    allocation.HeapType = upload ? D3D12_HEAP_TYPE_UPLOAD : D3D12_HEAP_TYPE_DEFAULT;
    D3D12_CLEAR_VALUE clear{}; clear.Format = DXGI_FORMAT_D32_FLOAT; clear.DepthStencil.Depth = 0.0f;
    const auto hr = t.allocator->CreateResource(&allocation, &description,
        upload ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COMMON,
        (description.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) ? &clear : nullptr,
        &r.allocation, IID_PPV_ARGS(r.resource.ReleaseAndGetAddressOf()));
    if (FAILED(hr)) return HResultFailure("Create virtual shadow allocation", hr);
    r.graph_access = Access::Common;
    if (!Add(t.allocated, r.allocation->GetSize())) return Invalid("Virtual shadow allocation accounting overflow.");
    if (t.allocated > t.profile.gpu_budget_bytes) return Invalid("Virtual shadow native allocations exceed the service GPU budget.");
    return Result::Success();
}
Result Heap(VirtualShadowTargets &t, D3D12_DESCRIPTOR_HEAP_TYPE type, std::uint32_t count, bool visible, ComPtr<ID3D12DescriptorHeap> &heap)
{
    D3D12_DESCRIPTOR_HEAP_DESC d{}; d.Type = type; d.NumDescriptors = count;
    d.Flags = visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    const auto hr = t.device->CreateDescriptorHeap(&d, IID_PPV_ARGS(heap.ReleaseAndGetAddressOf()));
    if (FAILED(hr)) return HResultFailure("Create virtual shadow descriptor heap", hr);
    // Native descriptor storage has no D3D12 allocation-size query. Account its
    // device descriptor stride as well as every D3D12MA allocation above.
    if (!Add(t.allocated, UINT64(count) * t.device->GetDescriptorHandleIncrementSize(type)) ||
        t.allocated > t.profile.gpu_budget_bytes) return Invalid("Virtual shadow descriptors exceed the service GPU budget.");
    return Result::Success();
}
Result Pipelines(VirtualShadowTargets &t)
{
    D3D12_DESCRIPTOR_RANGE ranges[2]{};
    ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kComputeSrvs, 0, kVirtualShadowRegisterSpace, 0};
    ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, kComputeUavs, 0, kVirtualShadowRegisterSpace, 0};
    std::array<D3D12_ROOT_PARAMETER, 5> parameters{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; parameters[0].Descriptor = {0, kVirtualShadowRegisterSpace};
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[1].DescriptorTable = {1, &ranges[0]};
    parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[2].DescriptorTable = {1, &ranges[1]};
    parameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[3].Constants = {kVirtualShadowClearCbvRegister, kVirtualShadowRegisterSpace, 1};
    parameters[4].ParameterType=D3D12_ROOT_PARAMETER_TYPE_SRV; parameters[4].Descriptor={VirtualShadowRootSrvCommandSegments,kVirtualShadowRegisterSpace};
    D3D12_ROOT_SIGNATURE_DESC description{};
    description.NumParameters = static_cast<UINT>(parameters.size()); description.pParameters = parameters.data();
    ComPtr<ID3DBlob> serialized, errors;
    auto hr = D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1,
        serialized.ReleaseAndGetAddressOf(), errors.ReleaseAndGetAddressOf());
    if (FAILED(hr)) return HResultFailure("Serialize virtual shadow root", hr);
    hr = t.device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(t.root.ReleaseAndGetAddressOf()));
    if (FAILED(hr)) return HResultFailure("Create virtual shadow root", hr);
    if (t.cache)
        if (auto result = t.cache->RegisterRootSignature(t.root.Get(),
            {static_cast<const std::byte *>(serialized->GetBufferPointer()), serialized->GetBufferSize()}); !result) return result;
    constexpr std::array<std::string_view, 6> ids{
        "render/shader/virtual_shadow_init_cs.dxil", "render/shader/virtual_shadow_feedback_cs.dxil",
        "render/shader/virtual_shadow_resident_cs.dxil", "render/shader/virtual_shadow_cull_cs.dxil",
        "render/shader/virtual_shadow_publish_cs.dxil", "render/shader/virtual_shadow_admit_cs.dxil"};
    for (std::size_t i = 0; i < ids.size(); ++i)
    {
        std::vector<std::byte> code;
        if (auto result = t.reader(ids[i], code); !result) return result;
        if (code.empty()) return Invalid("Virtual shadow compute product is empty.");
        D3D12_COMPUTE_PIPELINE_STATE_DESC d{}; d.pRootSignature = t.root.Get(); d.CS = {code.data(), code.size()};
        hr = t.cache ? t.cache->CreateCompute(&d, IID_PPV_ARGS(t.compute[i].ReleaseAndGetAddressOf()))
                     : t.device->CreateComputePipelineState(&d, IID_PPV_ARGS(t.compute[i].ReleaseAndGetAddressOf()));
        if (FAILED(hr)) return HResultFailure("Create virtual shadow compute PSO", hr);
    }
    std::vector<std::byte> vs, ps;
    if (auto result = t.reader("render/shader/virtual_shadow_clear_vs.dxil", vs); !result) return result;
    if (auto result = t.reader("render/shader/virtual_shadow_clear_ps.dxil", ps); !result) return result;
    if (vs.empty() || ps.empty()) return Invalid("Virtual shadow clear product is empty.");
    D3D12_GRAPHICS_PIPELINE_STATE_DESC graphics{};
    graphics.pRootSignature = t.root.Get(); graphics.VS = {vs.data(), vs.size()}; graphics.PS = {ps.data(), ps.size()};
    for (auto &target : graphics.BlendState.RenderTarget)
    {
        target.SrcBlend = D3D12_BLEND_ONE; target.DestBlend = D3D12_BLEND_ZERO;
        target.BlendOp = D3D12_BLEND_OP_ADD; target.SrcBlendAlpha = D3D12_BLEND_ONE;
        target.DestBlendAlpha = D3D12_BLEND_ZERO; target.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        target.LogicOp = D3D12_LOGIC_OP_NOOP; target.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    }
    graphics.SampleMask = UINT_MAX;
    graphics.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; graphics.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    graphics.RasterizerState.DepthClipEnable = TRUE;
    graphics.DepthStencilState.DepthEnable = TRUE; graphics.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    graphics.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    graphics.DepthStencilState.StencilReadMask = D3D12_DEFAULT_STENCIL_READ_MASK;
    graphics.DepthStencilState.StencilWriteMask = D3D12_DEFAULT_STENCIL_WRITE_MASK;
    graphics.DepthStencilState.FrontFace = {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS};
    graphics.DepthStencilState.BackFace = graphics.DepthStencilState.FrontFace;
    graphics.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    graphics.DSVFormat = DXGI_FORMAT_D32_FLOAT; graphics.SampleDesc = {1, 0};
    hr = t.cache ? t.cache->CreateGraphics(&graphics, IID_PPV_ARGS(t.clear_pso.ReleaseAndGetAddressOf()))
                 : t.device->CreateGraphicsPipelineState(&graphics, IID_PPV_ARGS(t.clear_pso.ReleaseAndGetAddressOf()));
    if (FAILED(hr)) return HResultFailure("Create virtual shadow tile clear PSO", hr);
    if (auto result=t.reader("render/shader/virtual_shadow_dynamic_seed_ps.dxil",ps); !result) return result;
    if (ps.empty()) return Invalid("Virtual shadow dynamic seed product is empty.");
    graphics.PS={ps.data(),ps.size()};
    graphics.DepthStencilState.DepthEnable = FALSE; graphics.DSVFormat = DXGI_FORMAT_UNKNOWN;
    hr=t.cache ? t.cache->CreateGraphics(&graphics,IID_PPV_ARGS(t.dynamic_seed_pso.ReleaseAndGetAddressOf()))
        : t.device->CreateGraphicsPipelineState(&graphics,IID_PPV_ARGS(t.dynamic_seed_pso.ReleaseAndGetAddressOf()));
    if(FAILED(hr)) return HResultFailure("Create virtual shadow dynamic seed PSO",hr);
    D3D12_INDIRECT_ARGUMENT_DESC arguments[2]{};
    arguments[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
    arguments[0].Constant = {3, 0, 1}; arguments[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
    D3D12_COMMAND_SIGNATURE_DESC signature{};
    signature.ByteStride = kClearStride; signature.NumArgumentDescs = 2; signature.pArgumentDescs = arguments;
    hr = t.device->CreateCommandSignature(&signature, t.root.Get(), IID_PPV_ARGS(t.clear_signature.ReleaseAndGetAddressOf()));
    return FAILED(hr) ? HResultFailure("Create virtual shadow tile clear signature", hr) : Result::Success();
}
void BindCompute(ID3D12GraphicsCommandList *list, const VirtualShadowTargets &t, const VirtualShadowTargets::FrameSlot &f,
    std::uint32_t slot, std::uint32_t pipeline, std::uint32_t phase = 0)
{
    ID3D12DescriptorHeap *heaps[]{t.compute_heap.Get()}; list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(t.root.Get()); list->SetPipelineState(t.compute[pipeline].Get());
    list->SetComputeRootConstantBufferView(0, f.upload.resource->GetGPUVirtualAddress());
    list->SetComputeRootDescriptorTable(1, Gpu(t.compute_heap.Get(), slot*kComputeDescriptors, t.descriptor_stride));
    list->SetComputeRootDescriptorTable(2, Gpu(t.compute_heap.Get(), slot*kComputeDescriptors+kComputeSrvs, t.descriptor_stride));
    list->SetComputeRoot32BitConstant(3, phase, 0);
    list->SetComputeRootShaderResourceView(4,f.metadata.resource->GetGPUVirtualAddress()+kSegmentMetadataOffset);
}
ResourceVersion Import(RenderGraphBuilder &graph, AllocationResource &r,
    std::string_view name,bool texture,ResourceHandle saved,bool retained,bool &valid)
{
    ResourceHandle handle{};
    if(retained)
    {
        handle=saved;
        valid&=texture?graph.BindTexture(handle,{r.resource.Get(),r.graph_completion,r.graph_queue,{},r.NativeContract()},r.graph_access):
            graph.BindBuffer(handle,{r.resource.Get(),r.graph_completion,r.graph_queue,{},r.NativeContract()},r.graph_access);
    }
    else handle=texture?
        graph.ImportTexture({r.resource.Get(),r.graph_completion,r.graph_queue,{},r.NativeContract()},r.graph_access,name):
        graph.ImportBuffer({r.resource.Get(),r.graph_completion,r.graph_queue,{},r.NativeContract()},r.graph_access,name);
    return graph.Version(handle);
}
class ShadowPlanPass
{
  public:
    ShadowPlanPass(PassBuilder pass,bool retained):pass_(std::move(pass)),retained_(retained){}
    void Read(ResourceVersion version,Access access)
    {if(!retained_)pass_.Read(version,access);}
    ResourceVersion Write(ResourceVersion version,Access access)
    {return retained_?ResourceVersion{version.resource,version.ordinal+1}:pass_.Write(version,access);}
    ResourceVersion ReadWrite(ResourceVersion version,Access access)
    {return retained_?ResourceVersion{version.resource,version.ordinal+1}:pass_.ReadWrite(version,access);}
    void SetExecute(std::move_only_function<void(RenderPassContext &)> callback)
    {pass_.SetExecute(std::move(callback));}
    void SetExecuteChecked(std::move_only_function<Result(RenderPassContext &)> callback)
    {pass_.SetExecuteChecked(std::move(callback));}
    PassBuilder &Native() noexcept{return pass_;}
  private:
    PassBuilder pass_;
    bool retained_{};
};
}

struct VirtualShadowSystem::Impl
{
    struct Tracked { AllocationResource *resource; ResourceHandle handle; };
    std::shared_ptr<VirtualShadowTargets> active;
    std::uint64_t next_generation{};
    std::vector<Tracked> tracked;
    const RenderGraphBuilder *pending_graph{};
    std::uint32_t pending_slot{};
    std::uint32_t last_successful_slot{};
    VirtualShadowConstants successful{}, pending{};
    bool cpu_plan_prepared{};
    bool has_success{}, faulted{};
    std::uint64_t stable_revision{}, stable_bounds_revision{};
    std::size_t stable_bounds_size{}, stable_bounds_groups{};
    std::vector<GpuCaster> stable_words;
    std::uint64_t stable_demand_revision{};
    std::size_t stable_demand_size{};
    Float4 stable_demand_right{}, stable_demand_up{};
    std::uint32_t stable_demand_groups{};
    std::array<ShadowDemandBlocks,kVirtualShadowLevels> stable_blocks;
    ShadowDemandWindow swaying_window{};
    ShadowCommandDemand swaying_demand;
    std::uint32_t stable_head{UINT32_MAX};
    DirectX::XMFLOAT4 stable_forward{};
    double stable_minimum{}, stable_maximum{};
    ShadowCommandDemand PrepareCommandDemand(const VirtualShadowInputs &in,const ShadowDemandFacts &facts)
    {
        const auto same_axis=[](Float4 a,Float4 b) { return a.x==b.x&&a.y==b.y&&a.z==b.z; };
        if(!in.stable_caster_revision || stable_demand_revision!=in.stable_caster_revision ||
            stable_demand_size!=in.casters.stable.size() || stable_demand_groups!=in.stable_draw_group_count ||
            !same_axis(stable_demand_right,facts.right) || !same_axis(stable_demand_up,facts.up))
        {
            stable_blocks={}; swaying_window={};
            stable_demand_revision=in.stable_caster_revision; stable_demand_size=in.casters.stable.size();
            stable_demand_groups=in.stable_draw_group_count;
            stable_demand_right=facts.right; stable_demand_up=facts.up;
        }
        const auto is_static=[](const VirtualShadowCaster &caster) { return caster.immutable_source&&!caster.skin; };
        // Stable demand is cached against the stable group prefix; its non-static
        // weights move to the live non-static segment base when combined.
        auto stable_facts=facts;
        stable_facts.draw_group_count=in.stable_draw_group_count;
        BuildShadowDemandBlocks(stable_facts,in.casters.stable,is_static,stable_blocks);
        ShadowCommandDemand result;
        for(std::size_t level=0;level<kVirtualShadowLevels;++level)
        {
            const auto &live=facts.live_windows[level];
            AddShadowDemandBlocks(stable_blocks[level],AlignShadowDemandWindow(live),facts.draw_group_count,result);
            for(const auto &caster:in.casters.dynamic)
                AddShadowCommandDemand(facts,live,caster,is_static(caster),result);
        }
        if(const auto window=AlignShadowDemandWindow(facts.live_windows[0]);window!=swaying_window || !in.sway_changed.empty())
        {
            swaying_window=window;
            swaying_demand={};
            for(const auto index:in.swaying)
                AddShadowCommandDemand(stable_facts,facts.live_windows[0],in.casters.stable[index],false,swaying_demand);
        }
        for(std::size_t group=0;group<in.stable_draw_group_count;++group)
        {
            result.weights[group]+=swaying_demand.weights[group];
            result.weights[facts.draw_group_count+group]+=swaying_demand.weights[in.stable_draw_group_count+group];
        }
        return result;
    }
};
VirtualShadowSystem::VirtualShadowSystem() : impl_(std::make_unique<Impl>()) {}
VirtualShadowSystem::~VirtualShadowSystem() = default;
std::uint64_t VirtualShadowCandidate::AllocatedBytes() const noexcept { return targets_ ? targets_->allocated : 0; }
Result VirtualShadowSystem::Prepare(ID3D12Device *device, D3D12MA::Allocator *allocator, const VirtualShadowProfile &profile,
    const ShaderReader &reader, VirtualShadowCandidate &candidate, RendererPipelineCache *cache) const
{
    candidate.targets_.reset();
    if (!profile.enabled) return Result::Success();
    if (!device || !allocator || !reader || !profile.gpu_budget_bytes || !profile.physical_pages || !profile.filter_samples || profile.filter_samples > 16 ||
        !profile.max_casters || !profile.max_receivers || !profile.frame_slots ||
        profile.frame_slots > 16 ||
        profile.command_capacity < UINT64(kVirtualShadowMaxDrawGroups)*2 || profile.command_capacity >= kVirtualShadowPassBit ||
        !profile.render_capacity.width || !profile.render_capacity.height)
        return Invalid("Virtual shadow profile has an invalid native capacity.");
    auto t = std::make_shared<VirtualShadowTargets>();
    t->profile = profile; t->device = device; t->allocator = allocator; t->reader = reader; t->cache = cache;
    if (!profile.virtual_side || profile.virtual_side > 32 || profile.virtual_side % 8 != 0)
        return Invalid("Virtual shadow clipmap side must be a multiple of 8 up to 32 pages.");
    t->entries = kVirtualShadowLevels*profile.virtual_side*profile.virtual_side;
    if (profile.max_casters > 65535u*64u || UINT64(profile.max_casters)*t->entries > UINT32_MAX ||
        UINT64(profile.max_casters)*sizeof(GpuCaster) > UINT32_MAX ||
        UINT64(profile.max_receivers)*sizeof(VirtualShadowReceiver) > UINT32_MAX ||
        UINT64(profile.command_capacity)*sizeof(GpuShadowDrawRecord) > UINT32_MAX)
        return Invalid("Virtual shadow raw-buffer/dispatch capacity exceeds the shader ABI.");
    t->columns = static_cast<std::uint32_t>(std::ceil(std::sqrt(double(profile.physical_pages))));
    const auto rows = (profile.physical_pages+t->columns-1)/t->columns;
    if (UINT64(t->columns)*kVirtualShadowTile > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        UINT64(rows)*kVirtualShadowTile > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)
        return Invalid("Virtual shadow physical bank exceeds the native texture extent.");
    t->extent = {t->columns*kVirtualShadowTile, rows*kVirtualShadowTile};
    t->words = (t->entries+31)/32;
    t->receiver_offset = t->caster_offset+UINT64(profile.max_casters)*sizeof(GpuCaster);
    t->segment_offset=t->receiver_offset+UINT64(profile.max_receivers)*sizeof(VirtualShadowReceiver);
    const auto segment_bytes=UINT64(kVirtualShadowMaxDrawGroups)*2*kGpuSegmentStride;
    t->upload_bytes=t->segment_offset+segment_bytes;
    if(t->upload_bytes>UINT32_MAX) return Invalid("Virtual shadow upload exceeds the shader address range.");
    t->descriptor_stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    t->dsv_stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    t->frames.resize(profile.frame_slots);
    if (auto result = Allocate(*t, t->residents, Buffer(UINT64(profile.physical_pages)*kResidentPageStride, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)); !result) return result;
    if (auto result = Allocate(*t, t->static_bank, BankDescription(t->extent)); !result) return result;
    if (auto result = Allocate(*t, t->dynamic_bank,
            BankDescription(t->extent, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)); !result) return result;
    HS_RENDERER_SET_DEBUG_NAME(t->static_bank.resource.Get(), L"VirtualShadow.StaticDepth");
    HS_RENDERER_SET_DEBUG_NAME(t->dynamic_bank.resource.Get(), L"VirtualShadow.DynamicDepth");
    if (t->static_bank.allocation->GetSize() > profile.cache_budget_bytes / 2 ||
        t->dynamic_bank.allocation->GetSize() > profile.cache_budget_bytes - t->static_bank.allocation->GetSize())
        return Invalid("Actual native shadow depth banks exceed the authored cache capacity.");
    for (auto &f : t->frames)
    {
        if (auto result = Allocate(*t, f.upload, Buffer(t->upload_bytes), true); !result) return result;
        void *mapped{};
        const D3D12_RANGE no_read{};
        if (const auto hr = f.upload.resource->Map(0, &no_read, &mapped); FAILED(hr))
            return HResultFailure("Map virtual shadow frame upload buffer", hr);
        f.mapped = static_cast<std::byte *>(mapped);
        if (auto result = Allocate(*t, f.metadata, Buffer(kSegmentMetadataOffset+segment_bytes)); !result) return result;
        if (auto result = Allocate(*t, f.casters, Buffer(UINT64(profile.max_casters)*sizeof(GpuCaster))); !result) return result;
        if (auto result = Allocate(*t, f.receivers, Buffer(UINT64(profile.max_receivers)*sizeof(VirtualShadowReceiver))); !result) return result;
        const std::array<std::pair<AllocationResource *, std::uint64_t>, 8> buffers{{
            {&f.pages, UINT64(t->entries)*32}, {&f.requests, UINT64(t->words)*8},
            {&f.draws, UINT64(profile.command_capacity)*32},
            {&f.indexed, UINT64(profile.command_capacity)*kIndexedStride},
            {&f.mesh, UINT64(profile.command_capacity)*kMeshStride},
            {&f.counts, (UINT64(kVirtualShadowMaxDrawGroups)*2+2)*4},
            {&f.clear, UINT64(profile.physical_pages)*2*kClearStride},
            {&f.page_draw_counts, UINT64(t->entries)*kVirtualShadowMaxDrawGroups*2*sizeof(std::uint32_t)}}};
        for (auto [resource, bytes] : buffers)
            if (auto result = Allocate(*t, *resource, Buffer(bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)); !result) return result;
        f.batches.reserve(kVirtualShadowMaxDrawGroups*2);
    }
    if (auto result = Heap(*t, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, profile.frame_slots*kComputeDescriptors, true, t->compute_heap); !result) return result;
    if (auto result = Heap(*t, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
            profile.frame_slots*kVirtualShadowDescriptorCount, false, t->srv_heap); !result) return result;
    if (auto result = Heap(*t, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1u, false, t->dsv_heap); !result) return result;
    D3D12_DEPTH_STENCIL_VIEW_DESC dsv{}; dsv.Format = DXGI_FORMAT_D32_FLOAT; dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    device->CreateDepthStencilView(t->static_bank.resource.Get(), &dsv, Cpu(t->dsv_heap.Get(), 0, t->dsv_stride));
    for (std::uint32_t slot = 0; slot < profile.frame_slots; ++slot)
    {
        auto &f = t->frames[slot]; const auto compute_base = slot*kComputeDescriptors, main_base = slot*kVirtualShadowDescriptorCount;
        StructuredSrv(device, f.casters.resource.Get(), sizeof(GpuCaster), Cpu(t->compute_heap.Get(), compute_base+VirtualShadowComputeSrvCasters, t->descriptor_stride));
        StructuredSrv(device, f.receivers.resource.Get(), sizeof(VirtualShadowReceiver), Cpu(t->compute_heap.Get(), compute_base+VirtualShadowComputeSrvReceivers, t->descriptor_stride));
        StructuredSrv(device, f.pages.resource.Get(), sizeof(GpuShadowPageEntry), Cpu(t->compute_heap.Get(), compute_base+VirtualShadowComputeSrvClearPageTable, t->descriptor_stride));
        TextureSrv(device, t->static_bank.resource.Get(), DXGI_FORMAT_R32_FLOAT, Cpu(t->compute_heap.Get(), compute_base+VirtualShadowComputeSrvCachedStaticDepth, t->descriptor_stride));
        const std::array<AllocationResource *, VirtualShadowComputeUavDynamicBank> uavs{&f.pages, &t->residents, &f.requests, &f.draws, &f.indexed, &f.mesh, &f.counts, &f.clear, &f.page_draw_counts};
        constexpr std::array<std::uint32_t, VirtualShadowComputeUavDynamicBank> strides{sizeof(GpuShadowPageEntry),kResidentPageStride,0,32,0,0,0,0,0};
        for (std::uint32_t i = 0; i < uavs.size(); ++i) Uav(device, uavs[i]->resource.Get(), strides[i], Cpu(t->compute_heap.Get(), compute_base+kComputeSrvs+i, t->descriptor_stride));
        TextureUav(device, t->dynamic_bank.resource.Get(), Cpu(t->compute_heap.Get(), compute_base+kComputeSrvs+VirtualShadowComputeUavDynamicBank, t->descriptor_stride));
        TextureUav(device, t->dynamic_bank.resource.Get(), Cpu(t->srv_heap.Get(), main_base+kVirtualShadowDynamicUavSlot, t->descriptor_stride));
        RawSrv(device, f.metadata.resource.Get(), Cpu(t->srv_heap.Get(), main_base+VirtualShadowGraphicsSrvMetadata, t->descriptor_stride));
        StructuredSrv(device, f.pages.resource.Get(), 32, Cpu(t->srv_heap.Get(), main_base+VirtualShadowGraphicsSrvPageTable, t->descriptor_stride));
        TextureSrv(device, t->static_bank.resource.Get(), DXGI_FORMAT_R32_FLOAT, Cpu(t->srv_heap.Get(), main_base+VirtualShadowGraphicsSrvStaticBank, t->descriptor_stride));
        TextureSrv(device, t->dynamic_bank.resource.Get(), DXGI_FORMAT_R32_FLOAT, Cpu(t->srv_heap.Get(), main_base+VirtualShadowGraphicsSrvDynamicBank, t->descriptor_stride));
        StructuredSrv(device, f.draws.resource.Get(), 32, Cpu(t->srv_heap.Get(), main_base+VirtualShadowGraphicsSrvDrawRecords, t->descriptor_stride));
    }
    if (auto result = Pipelines(*t); !result) return result;
    candidate.targets_ = std::move(t); return Result::Success();
}
Result VirtualShadowSystem::Commit(VirtualShadowCandidate &&candidate, const CompletionSet &completed)
{
    if (impl_->pending_graph || (impl_->active && !impl_->active->lease.IsSatisfiedBy(completed)))
        return Invalid("Virtual shadow replacement requires all submitted readers to complete.");
    if(candidate.targets_)
    {
        if(impl_->next_generation==UINT64_MAX)return Invalid("Virtual shadow target generation is exhausted.");
        candidate.targets_->generation=++impl_->next_generation;
    }
    impl_->active = std::move(candidate.targets_);
    impl_->stable_blocks={}; impl_->swaying_window={};
    impl_->stable_revision=0; impl_->stable_bounds_revision=0;
    impl_->stable_bounds_size=0; impl_->stable_bounds_groups=0;
    BeginFramePolicy();
    impl_->has_success = false; impl_->faulted = false;
    impl_->successful = {}; impl_->pending = {}; return Result::Success();
}

void VirtualShadowSystem::BeginFramePolicy() noexcept
{
    impl_->cpu_plan_prepared = false;
}
Result VirtualShadowSystem::PrepareFrame(const VirtualShadowInputs &in, VirtualShadowFramePlan &plan)
{
    plan = {};
    BeginFramePolicy();
    if (!impl_->active) return Result::Success();
    if (impl_->pending_graph || impl_->faulted)
        return Invalid("Virtual shadows require completion/reset of the preceding graph before registration.");
    const auto t = impl_->active;
    if (in.receivers.size() > t->profile.max_receivers)
        return Invalid(std::format("Virtual shadow receiver capacity exceeded: {} > {}.",
            in.receivers.size(), t->profile.max_receivers));
    if (in.frame_slot >= t->frames.size() || !in.render_active.width || !in.render_active.height ||
        in.render_active.width > t->profile.render_capacity.width || in.render_active.height > t->profile.render_capacity.height ||
        in.casters.size()+in.sway_changed.size() > t->profile.max_casters ||
        in.draw_groups.size() > kVirtualShadowMaxDrawGroups || in.stable_draw_group_count > in.draw_groups.size() || !std::isfinite(in.depth_span) || in.depth_span <= 0)
        return Invalid("Virtual shadow frame exceeds its capacity or lacks required native bindings.");
    for(const auto &group:in.draw_groups)
    {
        if((group.frontend==VirtualShadowFrontend::Indexed && !group.index_count) ||
            (group.frontend==VirtualShadowFrontend::Mesh && (!group.meshlet_count || group.meshlet_count>65535u)) ||
            (group.frontend!=VirtualShadowFrontend::Indexed && group.frontend!=VirtualShadowFrontend::Mesh))
            return Invalid("Virtual shadow draw group lacks a complete native geometry/material template.");
    }
    auto &f = t->frames[in.frame_slot];
    if (!f.completion.IsSatisfiedBy(in.completed)) return Invalid("Virtual shadow frame slot still has GPU readers.");
    const auto rounded_width = UINT64((in.render_active.width+7u)&~7u);
    const auto feedback_rows = std::max<UINT64>(in.render_active.height, (in.receivers.size()+rounded_width-1)/rounded_width);
    if ((in.render_active.width+7u)/8u > 65535u || (feedback_rows+7u)/8u > 65535u)
        return Invalid("Virtual shadow receiver dispatch exceeds native dimensions.");
    VirtualShadowConstants constants{};
    constants.inverse_view_projection = in.inverse_view_projection;
    constants.view_origin = {in.view_origin.x, in.view_origin.y, in.view_origin.z, 0};
    constants.bank = {float(t->extent.width), float(t->extent.height), float(t->columns), float(kVirtualShadowTile)};
    const bool requested = in.light.type == LightType::Directional && in.light.stable_id && in.light.generation &&
        (in.light.shadow_flags & kLightShadowRequested) != 0;
    VirtualShadowViewFacts facts;
    const DirectX::XMFLOAT3 direction = requested
        ? DirectX::XMFLOAT3{in.light.direction.x,in.light.direction.y,in.light.direction.z}
        : DirectX::XMFLOAT3{0,-1,0};
    if (!PrepareVirtualShadowViewFacts(direction,in.view_origin,in.coverage_extents,t->profile.virtual_side,facts))
        return Invalid("Virtual shadow clipmap projection is invalid.");
    constants.light_right=facts.right; constants.light_up=facts.up; constants.light_forward=facts.forward;
    constants.selection=facts.selection; constants.sway=in.sway;
    bool reset = !impl_->has_success ||
        impl_->successful.identity.x != std::uint32_t(in.light.stable_id) ||
        impl_->successful.identity.y != std::uint32_t(in.light.stable_id >> 32u) ||
        impl_->successful.identity.z != in.light.generation ||
        !Same(impl_->successful.light_right, constants.light_right) ||
        !Same(impl_->successful.light_up, constants.light_up) ||
        !Same(impl_->successful.light_forward, constants.light_forward);
    for (std::uint32_t level = 0; level < kVirtualShadowLevels; ++level)
    {
        constants.clipmaps[level]=facts.clipmaps[level]; constants.windows[level]=facts.windows[level];
        reset |= impl_->has_success && impl_->successful.clipmaps[level].x != facts.clipmaps[level].x;
    }
    // Z never follows camera near/far or jitter. Retain an epoch while all full
    // world caster/receiver bounds fit; grow a quantized interval when necessary.
    const double center_z = Dot(in.view_origin, constants.light_forward);
    double minimum = center_z-in.depth_span*0.25, maximum = center_z+in.depth_span*0.25;
    const auto qualify = [&](std::span<const VirtualShadowCaster> casters,std::size_t group_limit,double &minimum,double &maximum) -> Result {
    for (const auto &caster : casters)
    {
        if ((caster.present && (!Finite(caster.current_bounds) || caster.current_bounds.w < 0)) ||
            (caster.previous_present && (!Finite(caster.previous_bounds) || caster.previous_bounds.w < 0)))
            return Invalid("Virtual shadow snapshot has nonconservative/nonfinite caster bounds.");
        for (const auto bounds : {std::pair{caster.present, caster.current_bounds}, std::pair{caster.previous_present, caster.previous_bounds}})
            if (bounds.first)
            {
                const auto sphere = bounds.second;
                const double z = Dot({sphere.x, sphere.y, sphere.z}, constants.light_forward);
                minimum = std::min(minimum, z-sphere.w); maximum = std::max(maximum, z+sphere.w);
            }
        if (caster.present)
        {
            if (caster.draw_group >= group_limit)
                return Invalid("Virtual shadow caster references a missing native geometry/material draw group.");
        }
    }
    return Result::Success();
    };
    if(!in.stable_caster_revision || impl_->stable_bounds_revision!=in.stable_caster_revision ||
        impl_->stable_bounds_size!=in.casters.stable.size() ||
        impl_->stable_bounds_groups!=in.stable_draw_group_count ||
        !Same(impl_->stable_forward,constants.light_forward))
    {
        double low=std::numeric_limits<double>::infinity(),high=-low;
        if(auto result=qualify(in.casters.stable,in.stable_draw_group_count,low,high);!result) return result;
        impl_->stable_minimum=low; impl_->stable_maximum=high;
        impl_->stable_forward=constants.light_forward;
        impl_->stable_bounds_revision=in.stable_caster_revision;
        impl_->stable_bounds_size=in.casters.stable.size();
        impl_->stable_bounds_groups=in.stable_draw_group_count;
    }
    minimum=std::min(minimum,impl_->stable_minimum); maximum=std::max(maximum,impl_->stable_maximum);
    if(auto result=qualify(in.casters.dynamic,in.draw_groups.size(),minimum,maximum);!result) return result;
    const auto include_receiver_depth = [&](const auto &lo, const auto &hi) {
        const auto axis = constants.light_forward;
        const double nearest = Dot({axis.x < 0 ? hi.x : lo.x, axis.y < 0 ? hi.y : lo.y,
                                    axis.z < 0 ? hi.z : lo.z}, axis);
        const double farthest = Dot({axis.x < 0 ? lo.x : hi.x, axis.y < 0 ? lo.y : hi.y,
                                     axis.z < 0 ? lo.z : hi.z}, axis);
        minimum = std::min(minimum, nearest);
        maximum = std::max(maximum, farthest);
    };
    for (const auto &receiver : in.receivers)
    {
        if (!Finite(receiver.minimum) || !Finite(receiver.maximum) ||
            receiver.minimum.w != 0.0f || receiver.minimum.x > receiver.maximum.x ||
            receiver.minimum.y > receiver.maximum.y || receiver.minimum.z > receiver.maximum.z)
            return Invalid("Virtual shadow receiver has invalid world bounds.");
        include_receiver_depth(receiver.minimum, receiver.maximum);
    }
    const auto surface_depth=[&](std::span<const ShadowSurfaceReceiver> bounds) -> Result {
        for(const auto &r:bounds)
        {
            if(!std::isfinite(r.minimum.x)||!std::isfinite(r.minimum.y)||!std::isfinite(r.minimum.z)||
               !std::isfinite(r.maximum.x)||!std::isfinite(r.maximum.y)||!std::isfinite(r.maximum.z)||
               r.minimum.x>r.maximum.x||r.minimum.y>r.maximum.y||r.minimum.z>r.maximum.z)
                return Invalid("Camera shadow surface has invalid conservative bounds.");
            include_receiver_depth(r.minimum,r.maximum);
        }
        return Result::Success();
    };
    if(auto r=surface_depth(in.surface_receivers.stable_aggregate.empty()?in.surface_receivers.stable:in.surface_receivers.stable_aggregate);!r)return r;
    if(auto r=surface_depth(in.surface_receivers.dynamic);!r)return r;
    minimum -= 1.0; maximum += 1.0;
    if (!reset && minimum >= impl_->successful.depth.x && maximum <=
        double(impl_->successful.depth.x)+impl_->successful.depth.w)
        constants.depth = impl_->successful.depth;
    else
    {
        reset = true;
        double span = std::exp2(std::ceil(std::log2(std::max<double>(in.depth_span, 2.0*(maximum-minimum)))));
        const double midpoint = (minimum+maximum)*0.5;
        double start = std::round(midpoint/(span*0.25))*(span*0.25)-span*0.5;
        if (!std::isfinite(span) || !std::isfinite(start) || span > std::numeric_limits<float>::max()/2)
            return Invalid("Virtual shadow stable depth interval exceeds finite shader precision.");
        constants.depth = {float(start), float(1.0/span), 0, float(span)};
        // Expand for final float rounding rather than accepting clipped casters.
        if (minimum < constants.depth.x || maximum > double(constants.depth.x)+constants.depth.w)
        {
            span *= 2; start = std::round(midpoint/(span*0.25))*(span*0.25)-span*0.5;
            constants.depth = {float(start), float(1.0/span), 0, float(span)};
        }
    }
    constants.depth.z = std::max(2.0e-7f, constants.clipmaps[0].y*0.35f*constants.depth.y);
    const auto previous_epoch = impl_->has_success ? impl_->successful.identity.w : 0u;
    if (reset && previous_epoch == UINT32_MAX) return Invalid("Virtual shadow depth epoch is exhausted.");
    constants.identity = {std::uint32_t(in.light.stable_id), std::uint32_t(in.light.stable_id>>32u), in.light.generation,
        reset ? previous_epoch+1u : previous_epoch};
    constants.counts = {std::uint32_t(in.casters.size()+in.sway_changed.size()), std::uint32_t(in.receivers.size()), t->entries, t->profile.physical_pages};
    constants.limits = {UINT32_MAX, 0, in.render_active.width, in.render_active.height};
    const auto group_count = static_cast<std::uint32_t>(in.draw_groups.size());
    const auto segment_count = group_count*2;
    plan.command_segments.resize(segment_count);
    constants.frame = {std::uint32_t(in.rendered_frame_id), std::uint32_t(in.rendered_frame_id>>32u), t->words, segment_count};
    constants.options = {reset ? 1u : 0u, requested ? 1u : 0u, t->profile.command_capacity, t->profile.filter_samples};
    PlanShadowCommandSegments(t->profile.command_capacity,
        impl_->PrepareCommandDemand(in,DemandFacts(in,constants)),plan.command_segments);
    plan.constants = constants;
    plan.targets = t;
    plan.casters = in.casters;
    plan.sway_changed = in.sway_changed;
    plan.receivers = in.receivers;
    plan.groups = in.draw_groups;
    plan.light = in.light;
    plan.view_id = in.view_id;
    plan.rendered_frame_id = in.rendered_frame_id;
    plan.frame_slot = in.frame_slot;
    plan.stable_caster_revision = in.stable_caster_revision;
    plan.surface_receivers=in.surface_receivers;
    plan.coverage_extents = in.coverage_extents;
    plan.depth_span = in.depth_span;
    plan.prepared = true;
    impl_->cpu_plan_prepared = true;
    return Result::Success();
}
bool VirtualShadowSystem::MatchesShape(const VirtualShadowFramePlan &plan,bool material_sampling,
    const VirtualShadowLayout &layout) const noexcept
{
    const auto &t=impl_->active;
    if(!t||!plan.prepared||plan.targets!=t||impl_->faulted||
        !layout.target_generation||layout.target_generation!=t->generation||
        layout.reset!=bool(plan.constants.options.x)||
        layout.material_sampling!=(!plan.groups.empty()&&material_sampling))return false;
    return true;
}
bool VirtualShadowSystem::MatchesLayout(const VirtualShadowInputs &in,
    const VirtualShadowFramePlan &plan,const VirtualShadowLayout &layout) const noexcept
{
    if(!MatchesShape(plan,bool(in.declare_material_sampling),layout)||
        layout.depth!=in.depth||
        layout.native_reads.size()!=in.native_reads.size())return false;
    for(std::size_t index=0;index<in.native_reads.size();++index)
        if(layout.native_reads[index].version!=in.native_reads[index].version||
            layout.native_reads[index].access!=in.native_reads[index].access)return false;
    return true;
}
Result VirtualShadowSystem::Register(RenderGraphBuilder &graph,const VirtualShadowInputs &in,
    const VirtualShadowFramePlan &plan,VirtualShadowOutputs &out,VirtualShadowLayout *layout)
{return RegisterImpl(graph,in,plan,out,layout,nullptr);}
Result VirtualShadowSystem::BindRetained(RenderGraphBuilder &graph,const VirtualShadowInputs &in,
    const VirtualShadowFramePlan &plan,const VirtualShadowLayout &layout,VirtualShadowOutputs &out)
{return RegisterImpl(graph,in,plan,out,nullptr,&layout);}
Result VirtualShadowSystem::RegisterImpl(RenderGraphBuilder &graph, const VirtualShadowInputs &in,
    const VirtualShadowFramePlan &plan, VirtualShadowOutputs &out,
    VirtualShadowLayout *layout,const VirtualShadowLayout *retained)
{
    out = {};
    if (!impl_->active && !plan.targets) return Result::Success();
    const auto same_span = [](auto left, auto right) {
        return left.data() == right.data() && left.size() == right.size();
    };
    if (!plan.prepared || plan.targets != impl_->active || impl_->pending_graph || impl_->faulted ||
        plan.view_id != in.view_id || plan.frame_slot != in.frame_slot ||
        plan.rendered_frame_id != in.rendered_frame_id || plan.stable_caster_revision != in.stable_caster_revision ||
        !same_span(plan.surface_receivers.stable,in.surface_receivers.stable)||
        !same_span(plan.surface_receivers.dynamic,in.surface_receivers.dynamic)||
        !same_span(plan.surface_receivers.stable_aggregate,in.surface_receivers.stable_aggregate)||
        plan.light.stable_id != in.light.stable_id || plan.light.generation != in.light.generation ||
        plan.light.type != in.light.type || plan.light.shadow_flags != in.light.shadow_flags ||
        std::memcmp(&plan.light.direction, &in.light.direction, sizeof(in.light.direction)) != 0 ||
        plan.coverage_extents != in.coverage_extents || plan.depth_span != in.depth_span ||
        std::memcmp(&plan.constants.inverse_view_projection, &in.inverse_view_projection, sizeof(in.inverse_view_projection)) != 0 ||
        std::memcmp(&plan.constants.view_origin, &in.view_origin, sizeof(in.view_origin)) != 0 ||
        plan.constants.limits.z != in.render_active.width || plan.constants.limits.w != in.render_active.height ||
        !same_span(plan.casters.stable, in.casters.stable) || !same_span(plan.casters.dynamic, in.casters.dynamic) ||
        !same_span(plan.sway_changed, in.sway_changed) || !same_span(plan.receivers, in.receivers) || !same_span(plan.groups, in.draw_groups))
        return Invalid("Virtual shadow registration does not match its prepared view/frame/slot snapshot.");
    auto *depth = static_cast<ID3D12Resource *>(graph.Resolve(in.depth.resource));
    if (!depth || !in.draw)
        return Invalid("Virtual shadow registration lacks current graph/native bindings.");
    const auto t = plan.targets;
    if(retained)
    {
        if(!MatchesLayout(in,plan,*retained))return Invalid("Virtual shadow retained topology changed.");
        constexpr std::array<std::uint32_t,11> expected{147,148,149,150,224,225,151,152,153,154,155};
        if(expected.size()!=retained->pass_count)return Invalid("Virtual shadow retained pass count changed.");
        for(UINT index=0;index<expected.size();++index)
            if(retained->passes[index].id!=expected[index])
                return Invalid("Virtual shadow retained pass order changed.");
    }
    if(layout)
    {
        *layout={};layout->target_generation=t->generation;
        layout->depth=in.depth;
        layout->native_reads.assign(in.native_reads.begin(),in.native_reads.end());
        layout->reset=bool(plan.constants.options.x);
        layout->material_sampling=bool(in.draw)&&!in.draw_groups.empty()&&
            bool(in.declare_material_sampling);
    }
    auto &f = t->frames[in.frame_slot];
    if (!f.completion.IsSatisfiedBy(in.completed)) return Invalid("Virtual shadow frame slot still has GPU readers.");
    auto constants = plan.constants;
    const auto group_count = static_cast<std::uint32_t>(in.draw_groups.size());
    const auto segment_count = group_count*2;
    // PrepareFrame owns this private partition. Its bounded planner (or equal
    // fallback partition) already establishes the layout; the snapshot checks
    // above keep the same target capacity and group span through registration.
    const bool reset = constants.options.x != 0;
    const auto rounded_width = UINT64((in.render_active.width+7u)&~7u);
    const auto feedback_rows = std::max<UINT64>(in.render_active.height, (in.receivers.size()+rounded_width-1)/rounded_width);
    auto *bytes = f.mapped;
    const auto pack = [](const VirtualShadowCaster &c,std::size_t i,std::uint32_t &head) {
        const bool is_static = c.immutable_source && !c.skin;
        const bool was_static = c.previous_immutable_source && !c.previous_skin;
        const std::uint32_t flags = (c.present ? HS_VSM_CASTER_PRESENT : 0u) |
            (c.previous_present ? HS_VSM_CASTER_PREVIOUS_PRESENT : 0u) | (is_static ? HS_VSM_CASTER_STATIC : 0u) |
            (c.wind ? HS_VSM_CASTER_WIND : 0u) | (c.grass ? HS_VSM_CASTER_GRASS : 0u);
        GpuCaster gpu{c.current_bounds, c.previous_bounds,
            {c.instance_index, c.instance_generation, c.source_ref, c.geometry_record},
            {flags, c.draw_group, c.packed_half_extents, head}};
        if ((is_static || was_static) && (c.present != c.previous_present ||
            is_static != was_static || c.instance_generation != c.previous_generation ||
            c.current_revisions != c.previous_revisions || c.current_cut_revision != c.previous_cut_revision ||
            !Same(c.current_bounds, c.previous_bounds)))
            head = static_cast<std::uint32_t>(i);
        return gpu;
    };
    if(!in.stable_caster_revision || impl_->stable_revision!=in.stable_caster_revision)
    {
        impl_->stable_words.resize(in.casters.stable.size());
        impl_->stable_head=UINT32_MAX;
        for(std::size_t i=0;i<in.casters.stable.size();++i)
            impl_->stable_words[i]=pack(in.casters.stable[i],i,impl_->stable_head);
        impl_->stable_revision=in.stable_caster_revision;
    }
    const bool upload_stable=!in.stable_caster_revision || f.stable_revision!=in.stable_caster_revision;
    const auto stable_bytes=in.casters.stable.size()*sizeof(GpuCaster);
    if(upload_stable && stable_bytes) std::memcpy(bytes+t->caster_offset,impl_->stable_words.data(),stable_bytes);
    constants.limits.x=impl_->stable_head;
    for(std::size_t i=0;i<in.casters.dynamic.size();++i)
    {
        const auto index=in.casters.stable.size()+i;
        const auto gpu=pack(in.casters.dynamic[i],index,constants.limits.x);
        std::memcpy(bytes+t->caster_offset+index*sizeof(GpuCaster),&gpu,sizeof(gpu));
    }
    for(std::size_t i=0;i<in.sway_changed.size();++i)
    {
        const auto index=in.casters.size()+i;
        const auto &bounds=in.casters.stable[in.sway_changed[i]].current_bounds;
        const GpuCaster gpu{bounds,bounds,{},{HS_VSM_CASTER_PREVIOUS_PRESENT|HS_VSM_CASTER_FINEST_LEVEL_ONLY,0u,0u,constants.limits.x}};
        std::memcpy(bytes+t->caster_offset+index*sizeof(GpuCaster),&gpu,sizeof(gpu));
        constants.limits.x=static_cast<std::uint32_t>(index);
    }
    f.pending_stable_revision=in.stable_caster_revision;
    const auto caster_copy_offset=upload_stable ? 0 : stable_bytes;
    std::memcpy(bytes, &constants, sizeof(constants));
    if (!in.receivers.empty()) std::memcpy(bytes+t->receiver_offset, in.receivers.data(), in.receivers.size_bytes());
    auto *gpu_segments=reinterpret_cast<GpuCommandSegment *>(bytes+t->segment_offset);
    const auto group_segment=[&](std::uint32_t first,std::uint32_t capacity,const VirtualShadowDrawGroup &group) {
        return GpuCommandSegment{first,capacity,group.index_count,group.first_index,
            group.base_vertex,group.meshlet_count,std::uint32_t(group.frontend),0u};
    };
    for(std::uint32_t segment=0;segment<segment_count;++segment)
    {
        const auto group=segment%group_count;
        const auto layout=plan.command_segments[segment];
        gpu_segments[segment]=group_segment(layout.first,layout.capacity,in.draw_groups[group]);
    }
    f.batches.clear();
    for (std::uint32_t layer = 0; layer < 2; ++layer)
    {
        f.batch_begins[layer]=f.batches.size();
        for (std::uint32_t group = 0; group < in.draw_groups.size(); ++group)
        {
            const auto segment = layer*group_count+group;
            const auto layout=plan.command_segments[segment];
            if(!layout.capacity)continue;
            const bool indexed_instanced=in.draw_groups[group].frontend==VirtualShadowFrontend::Indexed;
            const auto stride = indexed_instanced ? kIndexedStride : kMeshStride;
            f.batches.push_back({in.draw_groups[group], group, indexed_instanced?1u:layout.capacity,
                UINT64(layout.first)*stride, UINT64(segment)*4, layer==1u});
        }
        f.batch_counts[layer]=f.batches.size()-f.batch_begins[layer];
    }
    TextureSrv(t->device.Get(), depth, DXGI_FORMAT_R32_FLOAT,
        Cpu(t->compute_heap.Get(), in.frame_slot*kComputeDescriptors+VirtualShadowComputeSrvReceiverDepth, t->descriptor_stride));
    for(auto *resource:{&f.metadata,&f.casters,&f.receivers,&f.pages,&f.requests,
            &t->residents,&f.draws,&f.indexed,&f.mesh,&f.counts,&f.clear,
            &f.page_draw_counts,&t->static_bank,&t->dynamic_bank})
        if(resource->resource)
            if(auto certified=resource->EnsureNativeContract(t->device.Get());!certified)return certified;
    impl_->tracked.clear();bool imports_valid=true;
    const auto import = [&](AllocationResource &resource, std::string_view name,
            UINT index,bool texture = false)
    {
        const auto version=Import(graph,resource,name,texture,
            retained?retained->imports[index]:ResourceHandle{},retained!=nullptr,imports_valid);
        if(layout)layout->imports[index]=version.resource;
        impl_->tracked.push_back({&resource, version.resource}); return version;
    };
    auto metadata = import(f.metadata, "VirtualShadow.Metadata",0);
    auto casters = import(f.casters, "VirtualShadow.CasterSnapshot",1);
    auto receivers = import(f.receivers, "VirtualShadow.ReceiverBounds",2);
    auto pages = import(f.pages, "VirtualShadow.FramePageTable",3);
    auto requests = import(f.requests, "VirtualShadow.RequestBitset",4);
    auto residents = import(t->residents, "VirtualShadow.PersistentResidents",5);
    auto draws = import(f.draws, "VirtualShadow.DrawRecords",6);
    auto indexed = import(f.indexed, "VirtualShadow.IndexedCommands",7);
    auto mesh = import(f.mesh, "VirtualShadow.MeshCommands",8);
    auto counts = import(f.counts, "VirtualShadow.CommandCounts",9);
    auto clear = import(f.clear, "VirtualShadow.ClearCommands",10);
    auto page_draw_counts = import(f.page_draw_counts, "VirtualShadow.PageDrawCounts",11);
    UINT pass_cursor{};
    const auto make_pass=[&](std::uint32_t id,std::string_view name,QueueHint queue) -> ShadowPlanPass
    {
        const UINT index=pass_cursor++;
        if(layout)layout->passes[index]={graph.PassCount(),id};
        return {retained?*graph.BindPass(retained->passes[index].declaration_index,id):
            graph.AddPass(id,name,queue),retained!=nullptr};
    };
    auto static_bank = import(t->static_bank, "VirtualShadow.StaticDepth",12,true);
    auto dynamic_bank = import(t->dynamic_bank, "VirtualShadow.DynamicDepth",13,true);
    if(!imports_valid)return Invalid("Virtual shadow retained resource binding changed.");
    {
        auto pass = make_pass(147, "VirtualShadow.SnapshotUpload", QueueHint::Direct);
        metadata = pass.Write(metadata, Access::CopyDest);
        casters = pass.Write(casters, Access::CopyDest);
        receivers = pass.Write(receivers, Access::CopyDest);
        pass.SetExecute([t, slot=in.frame_slot, caster_bytes=constants.counts.x*sizeof(GpuCaster)-caster_copy_offset, caster_copy_offset,
            receiver_bytes=in.receivers.size_bytes(),segment_bytes=UINT64(segment_count)*kGpuSegmentStride](RenderPassContext &ctx)
        {
            auto *list = static_cast<ID3D12GraphicsCommandList *>(ctx.NativeCommandList()); auto &frame=t->frames[slot];
            list->CopyBufferRegion(frame.metadata.resource.Get(), 0, frame.upload.resource.Get(), 0, sizeof(VirtualShadowConstants));
            if (caster_bytes) list->CopyBufferRegion(frame.casters.resource.Get(), caster_copy_offset, frame.upload.resource.Get(), t->caster_offset+caster_copy_offset, caster_bytes);
            if (receiver_bytes) list->CopyBufferRegion(frame.receivers.resource.Get(), 0, frame.upload.resource.Get(), t->receiver_offset, receiver_bytes);
            if(segment_bytes)list->CopyBufferRegion(frame.metadata.resource.Get(),kSegmentMetadataOffset,
                frame.upload.resource.Get(),t->segment_offset,segment_bytes);
        });
    }
    {
        auto pass = make_pass(148, "VirtualShadow.InitializeFeedback", QueueHint::Compute);
        pass.Read(metadata,Access::ComputeRead);
        pages = pass.Write(pages, Access::UnorderedWrite); requests = pass.Write(requests, Access::UnorderedWrite);
        counts = pass.Write(counts, Access::UnorderedWrite);
        indexed = pass.Write(indexed,Access::UnorderedWrite);
        page_draw_counts = pass.Write(page_draw_counts, Access::UnorderedWrite);
        residents = reset ? pass.Write(residents, Access::UnorderedWrite) : pass.ReadWrite(residents, Access::UnorderedWrite);
        pass.SetExecute([t, slot=in.frame_slot](RenderPassContext &ctx)
        {
            auto *list=static_cast<ID3D12GraphicsCommandList *>(ctx.NativeCommandList());
            BindCompute(list, *t, t->frames[slot], slot, 0);
            const auto work = std::max({t->entries, t->profile.physical_pages, t->words*2, kVirtualShadowMaxDrawGroups*2+2});
            list->Dispatch((work+63)/64, 1, 1);
        });
    }
    {
        auto pass = make_pass(149, "VirtualShadow.ReceiverFeedback", QueueHint::Compute);
        pass.Read(in.depth, Access::ComputeRead); pass.Read(receivers, Access::ComputeRead);
        requests = pass.ReadWrite(requests, Access::UnorderedWrite);
        pass.SetExecute([t, slot=in.frame_slot, width=in.render_active.width, rows=std::uint32_t(feedback_rows)](RenderPassContext &ctx)
        {
            auto *list=static_cast<ID3D12GraphicsCommandList *>(ctx.NativeCommandList());
            BindCompute(list, *t, t->frames[slot], slot, 1); list->Dispatch((width+7)/8, (rows+7)/8, 1);
        });
    }
    {
        auto pass = make_pass(150, "VirtualShadow.ResidentAndDirty", QueueHint::Compute);
        pass.Read(casters, Access::ComputeRead); pass.Read(requests, Access::UnorderedRead);
        residents = pass.ReadWrite(residents, Access::UnorderedWrite); pages = pass.ReadWrite(pages, Access::UnorderedWrite);
        pass.SetExecute([t, slot=in.frame_slot, resident_handle=residents.resource, page_handle=pages.resource](RenderPassContext &ctx)
        {
            auto *list=static_cast<ID3D12GraphicsCommandList *>(ctx.NativeCommandList());
            BindCompute(list, *t, t->frames[slot], slot, 2, HS_VSM_RESIDENT_RECONNECT); list->Dispatch((t->profile.physical_pages+63)/64, 1, 1);
            ctx.UavBarriers({resident_handle, page_handle});
            list->SetComputeRoot32BitConstant(3, HS_VSM_RESIDENT_ALLOCATE, 0); list->Dispatch(1, 1, 1);
        });
    }
    {
        auto pass = make_pass(224, "VirtualShadow.CountPageDraws", QueueHint::Compute);
        pass.Read(metadata,Access::ComputeRead);
        pass.Read(requests, Access::UnorderedRead);
        pass.Read(casters, Access::ComputeRead); pass.Read(pages, Access::UnorderedRead);
        page_draw_counts = pass.ReadWrite(page_draw_counts, Access::UnorderedWrite);
        pass.SetExecute([t, slot=in.frame_slot, caster_count=std::uint32_t(in.casters.size())](RenderPassContext &ctx)
        {
            auto *list=static_cast<ID3D12GraphicsCommandList *>(ctx.NativeCommandList());
            BindCompute(list, *t, t->frames[slot], slot, 3, HS_VSM_CULL_COUNT);
            if (caster_count) list->Dispatch((caster_count+63)/64, 1, 1);
        });
    }
    {
        auto pass = make_pass(225, "VirtualShadow.AdmitCompletePages", QueueHint::Compute);
        pass.Read(metadata,Access::ComputeRead);
        pass.Read(requests, Access::UnorderedRead);
        pass.Read(page_draw_counts, Access::UnorderedRead);
        pages = pass.ReadWrite(pages, Access::UnorderedWrite);
        pass.SetExecute([t, slot=in.frame_slot, segment_count](RenderPassContext &ctx)
        {
            auto *list=static_cast<ID3D12GraphicsCommandList *>(ctx.NativeCommandList());
            BindCompute(list, *t, t->frames[slot], slot, 5);
            if (segment_count) list->Dispatch(1, 1, 1);
        });
    }
    {
        auto pass = make_pass(151, "VirtualShadow.CullAndCommands", QueueHint::Compute);
        pass.Read(metadata,Access::ComputeRead);
        pass.Read(requests, Access::UnorderedRead);
        pass.Read(casters, Access::ComputeRead); pages = pass.ReadWrite(pages, Access::UnorderedWrite);
        pass.Read(page_draw_counts, Access::UnorderedRead);
        residents = pass.ReadWrite(residents, Access::UnorderedWrite);
        counts = pass.ReadWrite(counts, Access::UnorderedWrite); clear = pass.Write(clear, Access::UnorderedWrite);
        draws = pass.Write(draws, Access::UnorderedWrite);
        indexed = pass.ReadWrite(indexed, Access::UnorderedWrite); mesh = pass.Write(mesh, Access::UnorderedWrite);
        pass.SetExecute([t, slot=in.frame_slot, caster_count=std::uint32_t(in.casters.size()),
            entry_count=t->entries](RenderPassContext &ctx)
        {
            auto *list=static_cast<ID3D12GraphicsCommandList *>(ctx.NativeCommandList());
            BindCompute(list, *t, t->frames[slot], slot, 3, HS_VSM_CULL_EMIT);
            const auto work = std::max(caster_count, entry_count);
            if (work) list->Dispatch((work+63)/64, 1, 1);
        });
    }
    out.metadata = metadata; out.page_table = pages; out.draw_records = draws;
    out.resources = {f.metadata.resource.Get(), f.pages.resource.Get(), t->static_bank.resource.Get(),
        t->dynamic_bank.resource.Get(), f.draws.resource.Get()};
    for (std::uint32_t i=0; i<kVirtualShadowDescriptorCount; ++i)
        out.srvs[i] = Cpu(t->srv_heap.Get(), in.frame_slot*kVirtualShadowDescriptorCount+i, t->descriptor_stride);
    out.static_depth_view = Cpu(t->dsv_heap.Get(), 0, t->dsv_stride);
    out.indexed_arguments = f.indexed.resource.Get(); out.mesh_arguments = f.mesh.resource.Get(); out.counts_resource = f.counts.resource.Get();
    for (std::uint32_t layer=0; layer<2; ++layer)
    {
        auto pass = make_pass(152+layer, layer ? "VirtualShadow.DynamicBank" : "VirtualShadow.StaticBank", QueueHint::Direct);
        pass.Read(metadata, Access::ShaderRead); pass.Read(pages, Access::ShaderRead); pass.Read(draws, Access::ShaderRead);
        pass.Read(indexed, Access::IndirectArgs); pass.Read(mesh, Access::IndirectArgs);
        pass.Read(counts, Access::IndirectArgs); pass.Read(clear, Access::IndirectArgs);
        for (const auto &read : in.native_reads) if (read.version.resource) pass.Read(read.version, read.access);
        if (in.draw && !in.draw_groups.empty() && in.declare_material_sampling)
            if(!retained)in.declare_material_sampling(pass.Native());
        if (layer)
        {
            pass.Read(static_bank, Access::ShaderRead);
            dynamic_bank = pass.Write(dynamic_bank, Access::UnorderedWrite);
        }
        else static_bank = pass.ReadWrite(static_bank, Access::DepthWrite);
        pass.SetExecuteChecked([t, slot=in.frame_slot, layer, callback=in.draw, outputs=out,
            group_count=std::uint32_t(in.draw_groups.size()), initialize=!t->banks_initialized,
            dynamic_handle=dynamic_bank.resource](RenderPassContext &ctx) -> Result
        {
            auto *list=static_cast<ID3D12GraphicsCommandList *>(ctx.NativeCommandList()); auto &frame=t->frames[slot];
            ID3D12DescriptorHeap *heaps[]{t->compute_heap.Get()}; list->SetDescriptorHeaps(1, heaps);
            if (layer)
            {
                if (initialize)
                {
                    constexpr UINT zero[4]{};
                    list->ClearUnorderedAccessViewUint(
                        Gpu(t->compute_heap.Get(), slot*kComputeDescriptors+kComputeSrvs+VirtualShadowComputeUavDynamicBank, t->descriptor_stride),
                        Cpu(t->srv_heap.Get(), slot*kVirtualShadowDescriptorCount+kVirtualShadowDynamicUavSlot, t->descriptor_stride),
                        t->dynamic_bank.resource.Get(), zero, 0, nullptr);
                    ctx.UavBarriers({dynamic_handle});
                }
                list->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
            }
            else
            {
                const auto dsv = outputs.static_depth_view;
                // Sparse shader clears do not initialize placed depth metadata.
                // Initialize the complete new bank before its first indirect draw.
                if (initialize) list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);
                list->OMSetRenderTargets(0, nullptr, FALSE, &dsv);
            }
            const D3D12_VIEWPORT viewport{0,0,float(t->extent.width),float(t->extent.height),0,1};
            const D3D12_RECT scissor{0,0,LONG(t->extent.width),LONG(t->extent.height)};
            list->RSSetViewports(1, &viewport); list->RSSetScissorRects(1, &scissor);
            list->SetGraphicsRootSignature(t->root.Get()); list->SetPipelineState(layer ? t->dynamic_seed_pso.Get() : t->clear_pso.Get());
            list->SetGraphicsRootConstantBufferView(0, frame.upload.resource->GetGPUVirtualAddress());
            list->SetGraphicsRootShaderResourceView(4,frame.metadata.resource->GetGPUVirtualAddress()+kSegmentMetadataOffset);
            list->SetGraphicsRootDescriptorTable(1, Gpu(t->compute_heap.Get(), slot*kComputeDescriptors, t->descriptor_stride));
            list->SetGraphicsRootDescriptorTable(2, Gpu(t->compute_heap.Get(), slot*kComputeDescriptors+kComputeSrvs, t->descriptor_stride));
            list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            list->ExecuteIndirect(t->clear_signature.Get(), t->profile.physical_pages, frame.clear.resource.Get(),
                UINT64(layer)*t->profile.physical_pages*kClearStride, frame.counts.resource.Get(),
                UINT64(group_count*2+layer)*4);
            if (layer)
            {
                ctx.UavBarriers({dynamic_handle});
                const D3D12_VIEWPORT level{0,0,float(HS_VSM_LEVEL_VIEWPORT),float(HS_VSM_LEVEL_VIEWPORT),0,1};
                const D3D12_RECT level_scissor{0,0,HS_VSM_LEVEL_VIEWPORT,HS_VSM_LEVEL_VIEWPORT};
                list->RSSetViewports(1, &level); list->RSSetScissorRects(1, &level_scissor);
            }
            return callback(ctx,outputs,std::span<const VirtualShadowDrawBatch>{frame.batches}.subspan(frame.batch_begins[layer],frame.batch_counts[layer]));
        });
    }
    {
        auto pass = make_pass(154, "VirtualShadow.Publish", QueueHint::Direct);
        if(!retained)
        {
            graph.AddOrderingDependency(152, 154); graph.AddOrderingDependency(153, 154);
        }
        pages = pass.ReadWrite(pages, Access::UnorderedWrite); residents = pass.ReadWrite(residents, Access::UnorderedWrite);
        pass.SetExecute([t, slot=in.frame_slot](RenderPassContext &ctx)
        {
            auto *list=static_cast<ID3D12GraphicsCommandList *>(ctx.NativeCommandList());
            BindCompute(list, *t, t->frames[slot], slot, 4); list->Dispatch((t->entries+63)/64,1,1);
        });
    }
    {
        auto pass = make_pass(155, "VirtualShadow.ShadowDataReady", QueueHint::Direct);
        for (const auto version : {metadata, pages, static_bank, dynamic_bank, draws}) pass.Read(version, Access::ShaderRead);
        pass.SetExecute([](RenderPassContext &) {});
    }
    out.metadata=metadata; out.page_table=pages; out.static_bank=static_bank;
    out.dynamic_bank=dynamic_bank; out.draw_records=draws;
    if(layout) layout->pass_count=pass_cursor;
    impl_->pending_graph = &graph; impl_->pending_slot = in.frame_slot; impl_->pending = constants;
    return Result::Success();
}
Result VirtualShadowSystem::CompleteSubmission(const RenderGraphBuilder &graph, const CompletionSet &completion, bool success)
{
    if (impl_->pending_graph != &graph || !impl_->active) return Invalid("Virtual shadow submission does not match its registered graph.");
    for (auto &tracked : impl_->tracked)
    {
        tracked.resource->graph_access = graph.FinalAccess(tracked.handle);
        tracked.resource->graph_queue = graph.FinalQueue(tracked.handle);
        tracked.resource->graph_completion = graph.ResourceCompletion(tracked.handle);
        // On partial submission, retain every possible use through the executor's
        // completion set. Resource states are discarded during fault recovery.
        tracked.resource->graph_completion.Merge(completion);
    }
    impl_->active->lease.Merge(completion);
    impl_->active->frames[impl_->pending_slot].completion = completion;
    // Register always retains both bank passes, even with no requested pages.
    // Whole-graph success therefore includes both first-use API clears.
    if (success)
    {
        impl_->active->frames[impl_->pending_slot].stable_revision=impl_->active->frames[impl_->pending_slot].pending_stable_revision;
        impl_->successful = impl_->pending;
        impl_->last_successful_slot = impl_->pending_slot;
        impl_->has_success = true;
        impl_->active->banks_initialized = true;
    }
    else impl_->faulted = true;
    impl_->pending_graph = nullptr; impl_->tracked.clear(); return Result::Success();
}
Result VirtualShadowSystem::ResetAfterCompletion(const CompletionSet &completed)
{
    if (impl_->pending_graph) return Invalid("Virtual shadow reset requires submission accounting first.");
    BeginFramePolicy();
    if (!impl_->active) { impl_->faulted=false; impl_->has_success=false; return Result::Success(); }
    if (!impl_->active->lease.IsSatisfiedBy(completed)) return Invalid("Virtual shadow reset requires all bank/page-table readers to complete.");
    if (impl_->faulted)
    {
        // A failed multi-queue submission can leave arbitrary intermediate
        // states. Recreate resources after their lease rather than guessing a
        // barrier state or treating the proposed depth epoch as successful.
        const auto old = impl_->active;
        VirtualShadowCandidate replacement;
        if (auto result=Prepare(old->device.Get(), old->allocator.Get(), old->profile, old->reader, replacement, old->cache); !result) return result;
        return Commit(std::move(replacement), completed);
    }
    impl_->has_success=false; impl_->successful={}; impl_->pending={}; return Result::Success();
}
VirtualShadowCacheStatus VirtualShadowSystem::CacheStatus() const noexcept
{
    const auto &t = impl_->active;
    if (!t) return {};
    return {t->profile.cache_budget_bytes,
        (t->static_bank.allocation ? t->static_bank.allocation->GetSize() : 0) +
        (t->dynamic_bank.allocation ? t->dynamic_bank.allocation->GetSize() : 0), t->profile.physical_pages,
        impl_->cpu_plan_prepared};
}
std::uint64_t VirtualShadowSystem::AllocatedBytes() const noexcept
{
    return impl_->active ? impl_->active->allocated : 0;
}
std::uint32_t VirtualShadowSystem::ActiveVirtualSide() const noexcept
{
    return impl_->active ? impl_->active->profile.virtual_side : 0;
}
std::array<const AllocationResource *, 7> VirtualShadowSystem::DiagnosticResources() const noexcept
{
    if (!impl_->active || !impl_->has_success || impl_->last_successful_slot >= impl_->active->frames.size()) return {};
    const auto &storage = *impl_->active;
    const auto &frame = storage.frames[impl_->last_successful_slot];
    return {&frame.metadata, &frame.pages, &storage.static_bank, &storage.dynamic_bank, &frame.counts,
        &frame.draws, &frame.indexed};
}
} // namespace hs
