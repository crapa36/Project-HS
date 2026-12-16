#include "renderer_transparency_targets.hpp"
#include "renderer_pipeline_cache.hpp"

#include <cstring>
#include <iterator>
#include <utility>

namespace hs
{
using namespace translucency_detail;

namespace
{
using Microsoft::WRL::ComPtr;
constexpr std::uint32_t kConstantStride = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;
constexpr std::array<DXGI_FORMAT, 6> kGuideFormats{
    DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R32G32_FLOAT,
    kColor, DXGI_FORMAT_R32G32_UINT, DXGI_FORMAT_R16G16_FLOAT};
constexpr std::array<std::string_view, TranslucencyPipelineCount> kShaderProducts{
    "render/shader/layered_translucency_water_ps.dxil",
    "render/shader/layered_translucency_mlab_raster_ps.dxil",
    "render/shader/layered_translucency_mlab_resolve_cs.dxil"};
constexpr std::array<std::string_view, 2> kVertexProducts{
    "render/shader/scene_vs.dxil",
    "render/shader/layered_translucency_mlab_raster_vs.dxil"};
#if defined(HS_DEVELOPMENT_TOOLS)
constexpr std::array<std::string_view, 2> kWorkPixelProducts{
    "diagnostics/shader/layered_translucency_water_ps_translucency_diagnostics.dxil",
    "diagnostics/shader/layered_translucency_mlab_raster_ps_translucency_diagnostics.dxil"};
#endif

Result NativeFailure(std::string_view operation, HRESULT error)
{
    return Failure(ErrorCode::TaskFailed, std::string(operation) + " failed (HRESULT " +
        std::to_string(static_cast<std::int32_t>(error)) + ").");
}

Result CreateTexture(D3D12MA::Allocator *allocator, ViewExtent extent, std::uint16_t array_size,
    DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags, AllocationResource &texture)
{
    D3D12MA::ALLOCATION_DESC allocation{};
    allocation.HeapType = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = extent.width;
    desc.Height = extent.height;
    desc.DepthOrArraySize = array_size;
    desc.MipLevels = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Flags = flags;
    D3D12_CLEAR_VALUE clear{};
    clear.Format = format;
    const bool allow_clear = (flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) != 0;
    const auto native = allocator->CreateResource(&allocation, &desc, D3D12_RESOURCE_STATE_COMMON,
        allow_clear ? &clear : nullptr, &texture.allocation,
        IID_PPV_ARGS(texture.resource.ReleaseAndGetAddressOf()));
    if (FAILED(native)) return NativeFailure("Create translucency texture", native);
    texture.graph_access = Access::Common;
    return Result::Success();
}

Result CheckFormat(ID3D12Device *device, DXGI_FORMAT format, bool rtv, bool uav_load)
{
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support{format};
    const auto native = device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support));
    if (FAILED(native)) return NativeFailure("Check translucency format", native);
    if (!(support.Support1 & D3D12_FORMAT_SUPPORT1_TEXTURE2D) ||
        !(support.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_LOAD) ||
        !(support.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW))
        return Failure(ErrorCode::TaskFailed, "Translucency texture format lacks typed UAV/SRV load support.");
    if (rtv && !(support.Support1 & D3D12_FORMAT_SUPPORT1_RENDER_TARGET))
        return Failure(ErrorCode::TaskFailed, "Translucency texture format lacks RTV support.");
    const UINT uav_mask = uav_load
        ? (D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD | D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE)
        : D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE;
    if ((support.Support2 & uav_mask) != uav_mask)
        return Failure(ErrorCode::TaskFailed, "Translucency texture format lacks required UAV typed load/store support.");
    return Result::Success();
}

bool SupportsRovMlab(ID3D12Device *device)
{
    D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
    if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options))) ||
        !options.ROVsSupported || !options.TypedUAVLoadAdditionalFormats)
        return false;
    if (!CheckFormat(device, kMlabNodesFormat, false, true) ||
        !CheckFormat(device, kMlabCountFormat, false, true) ||
        !CheckFormat(device, kColor, true, false))
        return false;
    for (std::size_t index = 0; index < kGuideFormats.size(); ++index)
        if (!CheckFormat(device, kGuideFormats[index], true, index == 0))
            return false;
    return true;
}

void WriteNullDescriptors(ID3D12Device *device, D3D12_CPU_DESCRIPTOR_HANDLE table, UINT stride)
{
    device->CreateConstantBufferView(nullptr, table);
    const auto srv_at = [&](UINT slot) { return D3D12_CPU_DESCRIPTOR_HANDLE{table.ptr + SIZE_T(1 + slot) * stride}; };
    const auto uav_at = [&](UINT slot) { return D3D12_CPU_DESCRIPTOR_HANDLE{table.ptr + SIZE_T(1 + kLayeredTranslucencySrvCount + slot) * stride}; };
    WriteTextureArraySrv(device, nullptr, kMlabNodesFormat, 1, srv_at(HS_TRANSLUCENCY_SRV_MLAB_NODES));
    WriteTextureSrv(device, nullptr, kColor, srv_at(HS_TRANSLUCENCY_SRV_BACKGROUND));
    for (UINT index = 0; index < kGuideFormats.size(); ++index)
        WriteTextureSrv(device, nullptr, kGuideFormats[index], srv_at(HS_TRANSLUCENCY_SRV_GUIDE_DEPTH + index));
    WriteTextureUav(device, nullptr, kMlabCountFormat, uav_at(HS_TRANSLUCENCY_UAV_MLAB_COUNT));
    WriteTextureArrayUav(device, nullptr, kMlabNodesFormat, 1, uav_at(HS_TRANSLUCENCY_UAV_MLAB_NODES));
    for (UINT index = 0; index < kGuideFormats.size(); ++index)
        WriteTextureUav(device, nullptr, kGuideFormats[index], uav_at(HS_TRANSLUCENCY_UAV_GUIDE_DEPTH + index));
    WriteTextureUav(device, nullptr, kColor, uav_at(HS_TRANSLUCENCY_UAV_RESOLVED_HDR));
}
} // namespace

namespace translucency_detail
{
Result Failure(ErrorCode code, std::string message)
{
    return Result::Failure(code, "hs_renderer_transparency", std::move(message));
}
bool ValidExtent(ViewExtent extent)
{
    return extent.width && extent.height && extent.width <= D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION &&
        extent.height <= D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
}
void WriteTextureSrv(ID3D12Device *device, ID3D12Resource *resource, DXGI_FORMAT format, D3D12_CPU_DESCRIPTOR_HANDLE handle)
{
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = format;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(resource, &view, handle);
}
void WriteTextureArraySrv(ID3D12Device *device, ID3D12Resource *resource, DXGI_FORMAT format, std::uint32_t slices, D3D12_CPU_DESCRIPTOR_HANDLE handle)
{
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = format;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Texture2DArray.MipLevels = 1;
    view.Texture2DArray.ArraySize = slices;
    device->CreateShaderResourceView(resource, &view, handle);
}
void WriteTextureUav(ID3D12Device *device, ID3D12Resource *resource, DXGI_FORMAT format, D3D12_CPU_DESCRIPTOR_HANDLE handle)
{
    D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
    view.Format = format;
    view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    device->CreateUnorderedAccessView(resource, nullptr, &view, handle);
}
void WriteTextureArrayUav(ID3D12Device *device, ID3D12Resource *resource, DXGI_FORMAT format, std::uint32_t slices, D3D12_CPU_DESCRIPTOR_HANDLE handle)
{
    D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
    view.Format = format;
    view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
    view.Texture2DArray.ArraySize = slices;
    device->CreateUnorderedAccessView(resource, nullptr, &view, handle);
}
} // namespace translucency_detail

void LayeredTranslucencyTargets::InitializeTable(std::byte *mapped, std::uint32_t phase, std::uint32_t layer, LayeredTranslucencyPhase semantic)
{
    const std::array<std::uint32_t, 4> values{layer, layer_count, static_cast<std::uint32_t>(semantic), 0};
    std::memcpy(mapped + SIZE_T(phase) * kConstantStride, values.data(), sizeof(values));
    D3D12_CONSTANT_BUFFER_VIEW_DESC cbv{constants.resource->GetGPUVirtualAddress() + UINT64(phase) * kConstantStride,
                                      kConstantStride};
    device->CreateConstantBufferView(&cbv, Cpu(phase, 0));
}

void InitializeNullTranslucencyDescriptors(ID3D12Device *device, D3D12_CPU_DESCRIPTOR_HANDLE table, UINT stride)
{
    WriteNullDescriptors(device, table, stride);
    for (UINT phase = 1; phase < kLayeredTranslucencyPhaseCount; ++phase)
        device->CopyDescriptorsSimple(kLayeredTranslucencyTableSize,
            {table.ptr + SIZE_T(phase * kLayeredTranslucencyTableSize) * stride}, table,
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
}

TranslucencySystem::TranslucencySystem() : impl_(std::make_unique<Impl>()) {}
TranslucencySystem::~TranslucencySystem() = default;
std::uint64_t LayeredTranslucencyCandidate::AllocatedBytes() const noexcept { return targets_ ? targets_->bytes : 0; }
std::uint64_t TranslucencySystem::AllocatedBytes() const noexcept { return impl_->targets ? impl_->targets->bytes : 0; }
#if defined(HS_DEVELOPMENT_TOOLS)
std::array<const AllocationResource *, 13> TranslucencySystem::DiagnosticResources() const noexcept
{
    if (!impl_->targets || !impl_->targets->enabled || !impl_->targets->usable ||
        !impl_->diagnostic_submission_valid) return {};
    const auto &targets = *impl_->targets;
    return {
        &targets.guides[0], &targets.guides[1], &targets.guides[2],
        &targets.guides[3], &targets.guides[4], &targets.guides[5],
        &targets.color};
}
#endif

Result TranslucencySystem::Prepare(ID3D12Device *device, D3D12MA::Allocator *allocator,
    ID3D12RootSignature *root, ViewExtent capacity, std::uint32_t layerCount, bool enabled,
    std::uint32_t frameSlots, const ShaderReader &readShader, RendererPipelineCache &pipelineCache,
    LayeredTranslucencyCandidate &candidate, bool captureTranslucencyDiagnostics, TranslucencyDiagnosticsMode mode) const
{
    if (!device || !allocator || !root || !ValidExtent(capacity) || layerCount > kLayeredTranslucencyMaxLayers ||
        (enabled && !layerCount) || !frameSlots ||
        frameSlots > D3D12_MAX_SHADER_VISIBLE_DESCRIPTOR_HEAP_SIZE_TIER_1 / kLayeredTranslucencyDescriptorsPerFrame ||
        (enabled && !readShader))
        return Failure(ErrorCode::InvalidArgument, "Invalid translucency device, root, extent, quality, frame slots or shader reader.");
    auto next = std::make_shared<LayeredTranslucencyTargets>();
    next->device = device;
    next->allocator = allocator;
    next->root = root;
    next->capacity = capacity;
    next->enabled = enabled && SupportsRovMlab(device);
    next->layer_count = layerCount;
    next->frame_slot_count = frameSlots;
    next->slot_completion.resize(frameSlots);
    if (!next->enabled) { candidate.targets_ = std::move(next); return Result::Success(); }
#if defined(HS_DEVELOPMENT_TOOLS)
    if (captureTranslucencyDiagnostics)
    {
        next->work = std::make_unique<TranslucencyDiagnosticsCapture>();
        if (auto prepared = next->work->Initialize(device, allocator, frameSlots, capacity, mode); !prepared) return prepared;
    }
    else
#else
    static_cast<void>(captureTranslucencyDiagnostics);
    static_cast<void>(mode);
#endif
    {
    }

    if (auto created = CreateTexture(allocator, capacity, static_cast<std::uint16_t>(layerCount),
            kMlabNodesFormat, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, next->mlab_nodes); !created) return created;
    if (auto created = CreateTexture(allocator, capacity, 1,
            kMlabCountFormat, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, next->mlab_count); !created) return created;
    constexpr auto rt_uav = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    for (std::uint32_t index = 0; index < next->guides.size(); ++index)
        if (auto created = CreateTexture(allocator, capacity, 1, kGuideFormats[index], rt_uav, next->guides[index]); !created) return created;
    if (auto created = CreateTexture(allocator, capacity, 1, kColor, rt_uav, next->color); !created) return created;

    constexpr D3D12_INPUT_ELEMENT_DESC layout[]{
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"BLENDINDICES", 0, DXGI_FORMAT_R16G16B16A16_UINT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"BLENDWEIGHT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 48, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TANGENT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 56, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"MATERIAL", 0, DXGI_FORMAT_R16_UINT, 0, 72, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"OPTICAL_COMPONENT", 0, DXGI_FORMAT_R16_UINT, 0, 74, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};

    for (std::uint32_t index = TranslucencyPipelineWater; index <= TranslucencyPipelineMlabRaster; ++index)
    {
#if defined(HS_DEVELOPMENT_TOOLS)
        const auto product = captureTranslucencyDiagnostics ? kWorkPixelProducts[index] : kShaderProducts[index];
#else
        const auto product = kShaderProducts[index];
#endif
        const auto vertex_product = kVertexProducts[index];
        std::vector<std::byte> vertex;
        if (auto read = readShader(vertex_product, vertex); !read) return read;
        if (vertex.empty()) return Failure(ErrorCode::TaskFailed, "Translucency vertex shader is empty: " + std::string(vertex_product));
        std::vector<std::byte> pixel;
        if (auto read = readShader(product, pixel); !read) return read;
        if (pixel.empty()) return Failure(ErrorCode::TaskFailed, "Translucency pixel shader is empty: " + std::string(product));
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline{};
        pipeline.pRootSignature = root;
        pipeline.VS = {vertex.data(), vertex.size()};
        pipeline.PS = {pixel.data(), pixel.size()};
        pipeline.SampleMask = UINT_MAX;
        pipeline.SampleDesc.Count = 1;
        pipeline.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pipeline.RasterizerState.CullMode = D3D12_CULL_MODE_BACK;
        pipeline.RasterizerState.DepthClipEnable = TRUE;
        pipeline.InputLayout = {layout, static_cast<UINT>(std::size(layout))};
        pipeline.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pipeline.DepthStencilState.DepthEnable = TRUE;
        pipeline.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        pipeline.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER;
        pipeline.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        for (auto &blend : pipeline.BlendState.RenderTarget)
        {
            blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
            blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_ZERO;
            blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
            blend.LogicOp = D3D12_LOGIC_OP_NOOP;
            blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        }
        if (index == TranslucencyPipelineWater)
        {
            pipeline.NumRenderTargets = 7;
            pipeline.RTVFormats[0] = kColor;
            for (std::size_t g = 0; g < kGuideFormats.size(); ++g)
                pipeline.RTVFormats[1 + g] = kGuideFormats[g];
            pipeline.BlendState.IndependentBlendEnable = TRUE;
        }
        else
        {
            pipeline.NumRenderTargets = 0;
        }
        const auto native = pipelineCache.CreateGraphics(&pipeline, IID_PPV_ARGS(&next->pipelines[index]));
        if (FAILED(native)) return NativeFailure("Create translucency graphics pipeline " + std::string(product), native);
#if defined(HS_DEVELOPMENT_TOOLS)
        if (next->work) next->work->Pipeline(index, pipeline, vertex, pixel, vertex_product, product);
#endif
    }

    {
        std::vector<std::byte> compute_bytes;
        if (auto read = readShader(kShaderProducts[TranslucencyPipelineMlabResolve], compute_bytes); !read) return read;
        if (compute_bytes.empty()) return Failure(ErrorCode::TaskFailed, "Translucency compute shader is empty.");
        D3D12_COMPUTE_PIPELINE_STATE_DESC compute{};
        compute.pRootSignature = root;
        compute.CS = {compute_bytes.data(), compute_bytes.size()};
        const auto native = pipelineCache.CreateCompute(&compute, IID_PPV_ARGS(&next->pipelines[TranslucencyPipelineMlabResolve]));
        if (FAILED(native)) return NativeFailure("Create translucency MLAB resolve compute pipeline", native);
    }

    D3D12_DESCRIPTOR_HEAP_DESC heap{};
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap.NumDescriptors = kLayeredTranslucencyDescriptorsPerFrame;
    auto native = device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&next->tables));
    if (FAILED(native)) return NativeFailure("Create translucency source tables", native);
    next->srv_stride = device->GetDescriptorHandleIncrementSize(heap.Type);
    heap.NumDescriptors = 1;
    native = device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&next->exports));
    if (FAILED(native)) return NativeFailure("Create translucency exports", native);
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap.NumDescriptors = 7;
    native = device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&next->rtv_heap));
    if (FAILED(native)) return NativeFailure("Create translucency RTVs", native);
    next->rtv_stride = device->GetDescriptorHandleIncrementSize(heap.Type);

    device->CreateRenderTargetView(next->color.resource.Get(), nullptr, next->Rtv(0));
    WriteTextureSrv(device, next->color.resource.Get(), kColor, next->Export());
    for (std::uint32_t index = 0; index < next->guides.size(); ++index)
        device->CreateRenderTargetView(next->guides[index].resource.Get(), nullptr, next->GuideRtv(index));

    D3D12MA::ALLOCATION_DESC uploadAllocation{};
    uploadAllocation.HeapType = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC upload{};
    upload.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    upload.Width = UINT64(kLayeredTranslucencyPhaseCount) * kConstantStride;
    upload.Height = 1;
    upload.DepthOrArraySize = 1;
    upload.MipLevels = 1;
    upload.SampleDesc.Count = 1;
    upload.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    native = allocator->CreateResource(&uploadAllocation, &upload, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
        &next->constants.allocation, IID_PPV_ARGS(next->constants.resource.ReleaseAndGetAddressOf()));
    if (FAILED(native)) return NativeFailure("Create translucency constants", native);
    void *mapped{};
    D3D12_RANGE noRead{0, 0};
    native = next->constants.resource->Map(0, &noRead, &mapped);
    if (FAILED(native)) return NativeFailure("Map translucency constants", native);
    auto *phase_constants = static_cast<std::byte *>(mapped);

    WriteNullDescriptors(device, next->Cpu(kExportPhase, 0), next->srv_stride);
    next->InitializeTable(phase_constants, kExportPhase, 0, LayeredTranslucencyPhase::Export);
    WriteTextureSrv(device, next->color.resource.Get(), kColor, next->Cpu(kExportPhase, 1 + HS_TRANSLUCENCY_SRV_BACKGROUND));
    for (std::uint32_t index = 0; index < next->guides.size(); ++index)
        WriteTextureSrv(device, next->guides[index].resource.Get(), kGuideFormats[index],
            next->Cpu(kExportPhase, 1 + HS_TRANSLUCENCY_SRV_GUIDE_DEPTH + index));

    WriteNullDescriptors(device, next->Cpu(kWaterPhase, 0), next->srv_stride);
    next->InitializeTable(phase_constants, kWaterPhase, 0, LayeredTranslucencyPhase::Water);

    WriteNullDescriptors(device, next->Cpu(kMlabRasterPhase, 0), next->srv_stride);
    next->InitializeTable(phase_constants, kMlabRasterPhase, 0, LayeredTranslucencyPhase::MlabRaster);
    const auto uav_base = 1u + kLayeredTranslucencySrvCount;
    WriteTextureUav(device, next->mlab_count.resource.Get(), kMlabCountFormat, next->Cpu(kMlabRasterPhase, uav_base + HS_TRANSLUCENCY_UAV_MLAB_COUNT));
    WriteTextureArrayUav(device, next->mlab_nodes.resource.Get(), kMlabNodesFormat, next->layer_count, next->Cpu(kMlabRasterPhase, uav_base + HS_TRANSLUCENCY_UAV_MLAB_NODES));

    WriteNullDescriptors(device, next->Cpu(kMlabResolvePhase, 0), next->srv_stride);
    next->InitializeTable(phase_constants, kMlabResolvePhase, 0, LayeredTranslucencyPhase::MlabResolve);
    WriteTextureArraySrv(device, next->mlab_nodes.resource.Get(), kMlabNodesFormat, next->layer_count, next->Cpu(kMlabResolvePhase, 1 + HS_TRANSLUCENCY_SRV_MLAB_NODES));
    WriteTextureUav(device, next->mlab_count.resource.Get(), kMlabCountFormat, next->Cpu(kMlabResolvePhase, uav_base + HS_TRANSLUCENCY_UAV_MLAB_COUNT));
    for (std::uint32_t index = 0; index < next->guides.size(); ++index)
        WriteTextureUav(device, next->guides[index].resource.Get(), kGuideFormats[index], next->Cpu(kMlabResolvePhase, uav_base + HS_TRANSLUCENCY_UAV_GUIDE_DEPTH + index));
    WriteTextureUav(device, next->color.resource.Get(), kColor, next->Cpu(kMlabResolvePhase, uav_base + HS_TRANSLUCENCY_UAV_RESOLVED_HDR));

    next->constants.resource->Unmap(0, nullptr);

    auto include = [&](const AllocationResource &resource) { if (resource.allocation) next->bytes += resource.allocation->GetSize(); };
    include(next->constants);
    include(next->mlab_nodes);
    include(next->mlab_count);
    for (const auto &resource : next->guides) include(resource);
    include(next->color);
#if defined(HS_DEVELOPMENT_TOOLS)
    if (next->work) next->bytes += next->work->Status().readback_bytes;
#endif
    candidate.targets_ = std::move(next);
    return Result::Success();
}

Result TranslucencySystem::Commit(LayeredTranslucencyCandidate &&candidate, const CompletionSet &completed)
{
    if (impl_->pending.graph) return Failure(ErrorCode::InvalidState, "Complete pending translucency before replacing targets.");
    if (!candidate.targets_) return Failure(ErrorCode::InvalidArgument, "Translucency candidate was not prepared.");
    if (impl_->targets && !impl_->targets->completion.IsSatisfiedBy(completed))
        return Failure(ErrorCode::InvalidState, "Old translucency targets are still in GPU use.");
#if defined(HS_DEVELOPMENT_TOOLS)
    if (auto collected = ConsumeCompletedWork(completed, impl_->completed_work); !collected) return collected;
    if (impl_->targets && impl_->targets->work && impl_->targets->work->Status().pending_frames)
        return Failure(ErrorCode::InvalidState, "Old translucency contributor queries are still in GPU use.");
    if (impl_->targets && impl_->targets->work)
    {
        const auto previous = impl_->targets->work->Status();
        impl_->retired_work.mesh_statistics_supported |= previous.mesh_statistics_supported;
        impl_->retired_work.shader_counters_enabled |= previous.shader_counters_enabled;
        impl_->retired_work.submitted_frames += previous.submitted_frames;
        impl_->retired_work.completed_frames += previous.completed_frames;
        impl_->retired_work.failed_frames += previous.failed_frames;
        impl_->retired_work.samples += previous.samples;
        impl_->retired_work.overflowed |= previous.overflowed;
        impl_->retired_work.shader_invalid_samples += previous.shader_invalid_samples;
        impl_->retired_work.shader_clear_commands += previous.shader_clear_commands;
        impl_->retired_work.shader_copy_commands += previous.shader_copy_commands;
    }
#endif
    if (impl_->next_generation == UINT64_MAX)
        return Failure(ErrorCode::InvalidState, "Translucency target generation is exhausted.");
    candidate.targets_->generation = ++impl_->next_generation;
    impl_->targets = std::move(candidate.targets_);
#if defined(HS_DEVELOPMENT_TOOLS)
    impl_->diagnostic_submission_valid = false;
#endif
    return Result::Success();
}

Result TranslucencySystem::ResetAfterCompletion(const CompletionSet &completed)
{
    if (impl_->pending.graph) return Failure(ErrorCode::InvalidState, "Complete pending translucency before reset.");
    if (impl_->targets && !impl_->targets->completion.IsSatisfiedBy(completed))
        return Failure(ErrorCode::InvalidState, "Translucency reset requires completed GPU uses.");
#if defined(HS_DEVELOPMENT_TOOLS)
    if (auto collected = ConsumeCompletedWork(completed, impl_->completed_work); !collected) return collected;
    if (impl_->targets && impl_->targets->work && impl_->targets->work->Status().pending_frames)
        return Failure(ErrorCode::InvalidState, "Translucency reset requires completed native contributor queries.");
    impl_->retired_work = {};
#endif
    impl_->targets.reset();
#if defined(HS_DEVELOPMENT_TOOLS)
    impl_->diagnostic_submission_valid = false;
#endif
    return Result::Success();
}

#if defined(HS_DEVELOPMENT_TOOLS)
Result TranslucencySystem::ConsumeCompletedWork(const CompletionSet &completed, std::vector<RendererTranslucencyDiagnosticsSample> &output)
{
    if (impl_->targets && impl_->targets->work)
        if (auto result = impl_->targets->work->Collect(completed, impl_->completed_work); !result) return result;
    if (&output != &impl_->completed_work)
    {
        if (output.size() + impl_->completed_work.size() >
            240 * TranslucencyDiagnosticsRetainedLayout::kMaxContributors * kLayeredTranslucencyPhaseCount)
        {
            impl_->retired_work.overflowed = true;
            return Failure(ErrorCode::InvalidState, "Translucency contributor output exceeded its bounded pending rows; preserved rows require capture drain.");
        }
        output.insert(output.end(), std::make_move_iterator(impl_->completed_work.begin()), std::make_move_iterator(impl_->completed_work.end()));
        impl_->completed_work.clear();
    }
    return Result::Success();
}
RendererTranslucencyDiagnosticsStatus TranslucencySystem::WorkStatus() const
{
    auto status = impl_->targets && impl_->targets->work ? impl_->targets->work->Status() : RendererTranslucencyDiagnosticsStatus{};
    status.submitted_frames += impl_->retired_work.submitted_frames;
    status.completed_frames += impl_->retired_work.completed_frames;
    status.failed_frames += impl_->retired_work.failed_frames;
    status.samples += impl_->retired_work.samples;
    status.mesh_statistics_supported |= impl_->retired_work.mesh_statistics_supported;
    status.shader_counters_enabled |= impl_->retired_work.shader_counters_enabled;
    status.overflowed |= impl_->retired_work.overflowed;
    status.shader_invalid_samples += impl_->retired_work.shader_invalid_samples;
    status.shader_clear_commands += impl_->retired_work.shader_clear_commands;
    status.shader_copy_commands += impl_->retired_work.shader_copy_commands;
    return status;
}
#else
Result TranslucencySystem::ConsumeCompletedWork(const CompletionSet &, std::vector<RendererTranslucencyDiagnosticsSample> &output)
{ output.clear(); return Result::Success(); }
RendererTranslucencyDiagnosticsStatus TranslucencySystem::WorkStatus() const { return {}; }
#endif
} // namespace hs
