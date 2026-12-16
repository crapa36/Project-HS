#pragma once

#include "renderer_transparency.hpp"
#include "d3d12_resources.hpp"
#if defined(HS_DEVELOPMENT_TOOLS)
#include "renderer_translucency_diagnostics.hpp"
#endif

#include <D3D12MemAlloc.h>
#include <wrl/client.h>

namespace hs
{
namespace translucency_detail
{
inline constexpr std::uint32_t kExportPhase = 0, kWaterPhase = 1, kMlabRasterPhase = 2, kMlabResolvePhase = 3;
inline constexpr DXGI_FORMAT kColor = DXGI_FORMAT_R16G16B16A16_FLOAT;
inline constexpr DXGI_FORMAT kMlabNodesFormat = DXGI_FORMAT_R32G32_UINT;
inline constexpr DXGI_FORMAT kMlabCountFormat = DXGI_FORMAT_R8_UINT;

Result Failure(ErrorCode code, std::string message);
bool ValidExtent(ViewExtent extent);
void WriteTextureSrv(ID3D12Device *device, ID3D12Resource *resource, DXGI_FORMAT format, D3D12_CPU_DESCRIPTOR_HANDLE handle);
void WriteTextureArraySrv(ID3D12Device *device, ID3D12Resource *resource, DXGI_FORMAT format, std::uint32_t slices, D3D12_CPU_DESCRIPTOR_HANDLE handle);
void WriteTextureUav(ID3D12Device *device, ID3D12Resource *resource, DXGI_FORMAT format, D3D12_CPU_DESCRIPTOR_HANDLE handle);
void WriteTextureArrayUav(ID3D12Device *device, ID3D12Resource *resource, DXGI_FORMAT format, std::uint32_t slices, D3D12_CPU_DESCRIPTOR_HANDLE handle);
} // namespace translucency_detail

enum TranslucencyPipeline : std::uint32_t
{
    TranslucencyPipelineWater,
    TranslucencyPipelineMlabRaster,
    TranslucencyPipelineMlabResolve,
    TranslucencyPipelineCount
};

struct LayeredTranslucencyTargets
{
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    Microsoft::WRL::ComPtr<D3D12MA::Allocator> allocator;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root;
    std::array<Microsoft::WRL::ComPtr<ID3D12PipelineState>, TranslucencyPipelineCount> pipelines;
#if defined(HS_DEVELOPMENT_TOOLS)
    std::unique_ptr<TranslucencyDiagnosticsCapture> work;
#endif
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> tables, rtv_heap, exports;
    AllocationResource mlab_nodes, mlab_count;
    std::array<AllocationResource, 6> guides;
    AllocationResource color;
    AllocationResource constants;
    ViewExtent capacity;
    std::uint64_t generation{};
    bool enabled{}, usable{true}, mlab_count_initialized{}, guides_initialized{}, color_initialized{};
    std::uint32_t layer_count{}, frame_slot_count{}, srv_stride{}, rtv_stride{};
    std::vector<CompletionSet> slot_completion;
    CompletionSet completion;
    std::uint64_t bytes{};

    D3D12_CPU_DESCRIPTOR_HANDLE Cpu(std::uint32_t phase, std::uint32_t offset) const
    {
        auto handle = tables->GetCPUDescriptorHandleForHeapStart();
        handle.ptr += SIZE_T(phase * kLayeredTranslucencyTableSize + offset) * srv_stride;
        return handle;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE Rtv(std::uint32_t offset) const
    {
        auto handle = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        handle.ptr += SIZE_T(offset) * rtv_stride;
        return handle;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE GuideRtv(std::uint32_t index) const
    {
        return Rtv(1 + index);
    }
    D3D12_CPU_DESCRIPTOR_HANDLE Export() const
    {
        return exports->GetCPUDescriptorHandleForHeapStart();
    }
    D3D12_GPU_DESCRIPTOR_HANDLE Gpu(const LayeredTranslucencyInputs &inputs, std::uint32_t phase,
        std::uint32_t offset = 0) const
    {
        auto handle = inputs.table_gpu;
        handle.ptr += UINT64(phase * kLayeredTranslucencyTableSize + offset) * inputs.descriptor_stride;
        return handle;
    }
    void InitializeTable(std::byte *mapped, std::uint32_t phase, std::uint32_t layer, LayeredTranslucencyPhase semantic);
};

struct TranslucencySystem::Impl
{
    std::uint64_t next_generation{};
    std::shared_ptr<LayeredTranslucencyTargets> targets;
#if defined(HS_DEVELOPMENT_TOOLS)
    std::vector<RendererTranslucencyDiagnosticsSample> completed_work;
    RendererTranslucencyDiagnosticsStatus retired_work;
    bool diagnostic_submission_valid{};
#endif
    struct Import { AllocationResource *allocation{}; ResourceHandle handle; };
    struct Pending
    {
        const RenderGraphBuilder *graph{};
        std::shared_ptr<LayeredTranslucencyTargets> targets;
        LayeredTranslucencyInputs inputs;
        Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> shader_heap;
        std::vector<Import> imports;
        ResourceVersion color_version;
        std::array<ResourceVersion, 6> guide_versions;
        ResourceVersion mlab_nodes_v, mlab_count_v;
        bool will_init_mlab_count{}, will_init_guides{}, will_init_color{};
        bool composition_registered{};
    } pending;
};
} // namespace hs
