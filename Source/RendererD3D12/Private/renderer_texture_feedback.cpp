#include "renderer_texture_feedback.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <tuple>
#include <utility>

namespace hs
{
std::array<std::uint32_t, 2> texture_feedback_detail::DecodeTerrainMipRequests(std::uint32_t word) noexcept
{
    const auto low = word & ((1u << HS_TERRAIN_REQUEST_MIP_BITS) - 1u);
    const auto high = word >> HS_TERRAIN_REQUEST_MIP_BITS;
    return {low ? static_cast<std::uint32_t>(std::countr_zero(low)) : kNoMipDemand,
            high ? static_cast<std::uint32_t>(std::countr_zero(high)) : kNoMipDemand};
}
namespace
{
constexpr std::uint32_t kRequestWords = kTextureFeedbackBindingCount + HS_TERRAIN_PAGE_TILE_CAPACITY;
constexpr std::uint64_t kRequestBytes = kRequestWords * sizeof(std::uint32_t);
Result FeedbackFailure(std::string text)
{ return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12", std::move(text)); }
Result NativeFailure(const char *operation, HRESULT hr)
{ return FeedbackFailure(std::string(operation) + " (HRESULT " + std::to_string(hr) + ")."); }
D3D12_RESOURCE_DESC Buffer(std::uint64_t size)
{
    D3D12_RESOURCE_DESC result{}; result.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    result.Width = size; result.Height = 1; result.DepthOrArraySize = 1; result.MipLevels = 1;
    result.SampleDesc = {1, 0}; result.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; return result;
}
} // namespace
struct RendererTextureFeedback::FeedbackFrame
{
    AllocationResource metadata, requests, readback;
    std::array<TextureStreamId, kTextureFeedbackBindingCount> bindings{};
    std::array<std::uint32_t, kTextureFeedbackBindingCount> mip_counts{};
    std::vector<TextureStreamId> terrain_planes;
    ID3D12DescriptorHeap *heap{};
    D3D12_CPU_DESCRIPTOR_HANDLE written_cpu{}, terrain_cpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE written_gpu{};
    UINT written_stride{};
    CompletionSet completion;
    bool scheduled{}, pending{};
};

Result RendererTextureFeedback::Allocate(AllocationResource &resource, const D3D12_RESOURCE_DESC &description,
    D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state, ResidencyManager &residency, bool pinned,
    ResidencyTicket &ticket)
{
    const auto segment = unified_memory_ || heap == D3D12_HEAP_TYPE_DEFAULT
        ? ResidencySegment::Local : ResidencySegment::NonLocal;
    const auto info = device_->GetResourceAllocationInfo(0, 1, &description);
    if (!info.SizeInBytes || info.SizeInBytes == UINT64_MAX)
        return FeedbackFailure("Texture feedback allocation size is invalid.");
    residency.SampleAllocatorStats(allocator_);
    ScopedGpuAdmission admission(residency, info.SizeInBytes, segment);
    if (!admission) return FeedbackFailure("Texture feedback exceeds the shared GPU budget.");
    D3D12MA::ALLOCATION_DESC allocation{}; allocation.HeapType = heap;
    const auto hr = allocator_->CreateResource(&allocation, &description, state, nullptr,
        &resource.allocation, IID_PPV_ARGS(&resource.resource));
    if (FAILED(hr)) return NativeFailure("Allocate texture feedback resource", hr);
    residency.SampleAllocatorStats(allocator_);
    ticket = residency.Register(resource.allocation->GetSize(), pinned, ResidencyStorage::GpuAllocation, segment);
    if (!ticket) return FeedbackFailure("Could not account texture feedback storage.");
    admission.Complete();
    return Result::Success();
}
Result RendererTextureFeedback::CreateFrame(FeedbackFrame &frame, ResidencyManager &residency)
{
    auto requests = Buffer(kRequestBytes);
    requests.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    const std::array<std::tuple<AllocationResource *, D3D12_RESOURCE_DESC, D3D12_HEAP_TYPE, D3D12_RESOURCE_STATES, bool>, 3> resources{{
        {&frame.metadata, Buffer(kTextureFeedbackBindingCount * sizeof(TextureMipMetadata)),
            D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, true},
        {&frame.requests, requests, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, false},
        {&frame.readback, Buffer(kRequestBytes), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, false}}};
    std::array<ResidencyTicket, 3> tickets{};
    for (std::size_t index = 0; index < resources.size(); ++index)
    {
        const auto &[resource, description, heap, state, pinned] = resources[index];
        if (auto result = Allocate(*resource, description, heap, state, residency, pinned, tickets[index]); !result)
        {
            for (const auto ticket : tickets)
                if (ticket) static_cast<void>(residency.ReleaseNow(ticket));
            return result;
        }
    }
    return Result::Success();
}

Result RendererTextureFeedback::Initialize(ID3D12Device *device, D3D12MA::Allocator *allocator,
                                            std::uint32_t frame_count)
{
    if (!device || !allocator || !frame_count || device_)
        return FeedbackFailure("Texture feedback initialization requires a device, allocator and frame banks.");
    device_ = device; allocator_ = allocator;
    D3D12_FEATURE_DATA_ARCHITECTURE1 architecture{};
    architecture.NodeIndex = 0;
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE1, &architecture, sizeof(architecture))))
        unified_memory_ = architecture.UMA != FALSE;
    else
    {
        D3D12_FEATURE_DATA_ARCHITECTURE legacy{};
        legacy.NodeIndex = 0;
        if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE, &legacy, sizeof(legacy))))
            unified_memory_ = legacy.UMA != FALSE;
    }
    frames_.resize(frame_count); return Result::Success();
}
Result RendererTextureFeedback::PrepareFrame(std::uint32_t slot, const CompletionSet &completed,
    std::span<const TextureStreamId> bindings, std::span<const TextureStreamId> terrain_planes,
    const RendererTextureStreaming &streaming, ResidencyManager &residency, std::uint32_t max_anisotropy)
{
    if (slot >= frames_.size() || bindings.size() != kTextureFeedbackBindingCount ||
        terrain_planes.size() > HS_TERRAIN_PAGE_PLANE_CAPACITY || terrain_planes.size() % 3 != 0)
        return FeedbackFailure("Texture feedback material/frame binding count is invalid.");
    if (!frames_[slot])
    {
        auto created = std::make_shared<FeedbackFrame>();
        if (auto result = CreateFrame(*created, residency); !result) return result;
        frames_[slot] = std::move(created);
    }
    auto &frame = *frames_[slot];
    if (!frame.completion.IsSatisfiedBy(completed) || frame.pending)
        return FeedbackFailure("Texture feedback frame bank is still in flight or unconsumed.");
    static constexpr std::array<std::uint32_t, kTextureFeedbackPixelPhaseCount> kPhaseOrder{
        0, 10, 2, 8, 5, 15, 7, 13, 1, 11, 3, 9, 4, 14, 6, 12};
    const auto enabled_word = (1u + kPhaseOrder[pixel_phase_++ % kTextureFeedbackPixelPhaseCount]) | (max_anisotropy << 8u);
    std::array<TextureMipMetadata, kTextureFeedbackBindingCount> metadata{};
    for (UINT index = 0; index < bindings.size(); ++index)
    {
        const auto view = streaming.View(bindings[index]);
        const bool enabled = view.resource && view.reserved && view.mip_feedback;
        if (view.resource) metadata[index] = {view.first_mip, view.resident_min_mip,
            view.logical_description.mip_count, enabled ? enabled_word : 0u};
        frame.bindings[index] = bindings[index];
        frame.mip_counts[index] = enabled ? view.logical_description.mip_count : 0u;
    }
    frame.terrain_planes.assign(terrain_planes.begin(), terrain_planes.end());
    void *mapped{}; const D3D12_RANGE no_read{};
    const auto hr = frame.metadata.resource->Map(0, &no_read, &mapped);
    if (FAILED(hr)) return NativeFailure("Map completed texture metadata bank", hr);
    std::memcpy(mapped, metadata.data(), sizeof(metadata)); frame.metadata.resource->Unmap(0, nullptr);
    frame.scheduled = false;
    return Result::Success();
}
Result RendererTextureFeedback::WriteDescriptors(std::uint32_t slot, ID3D12DescriptorHeap *heap,
    D3D12_CPU_DESCRIPTOR_HANDLE first, D3D12_GPU_DESCRIPTOR_HANDLE gpu_first,
    D3D12_CPU_DESCRIPTOR_HANDLE terrain_cpu, UINT stride)
{
    if (slot >= frames_.size() || !frames_[slot] || !heap ||
        stride != device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV))
        return FeedbackFailure("Texture feedback descriptor bank is not prepared.");
    auto &frame = *frames_[slot];
    if (frame.heap == heap && frame.written_cpu.ptr == first.ptr && frame.written_gpu.ptr == gpu_first.ptr &&
        frame.terrain_cpu.ptr == terrain_cpu.ptr && frame.written_stride == stride) return Result::Success();
    D3D12_SHADER_RESOURCE_VIEW_DESC metadata{}; metadata.Format = DXGI_FORMAT_UNKNOWN;
    metadata.ViewDimension = D3D12_SRV_DIMENSION_BUFFER; metadata.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    metadata.Buffer.NumElements = kTextureFeedbackBindingCount; metadata.Buffer.StructureByteStride = sizeof(TextureMipMetadata);
    device_->CreateShaderResourceView(frame.metadata.resource.Get(), &metadata, first);
    D3D12_UNORDERED_ACCESS_VIEW_DESC requests{}; requests.Format = DXGI_FORMAT_R32_UINT;
    requests.ViewDimension = D3D12_UAV_DIMENSION_BUFFER; requests.Buffer.NumElements = kRequestWords;
    auto requests_cpu = first; requests_cpu.ptr += stride;
    device_->CreateUnorderedAccessView(frame.requests.resource.Get(), nullptr, &requests, requests_cpu);
    requests.Buffer.FirstElement = kTextureFeedbackBindingCount;
    requests.Buffer.NumElements = HS_TERRAIN_PAGE_TILE_CAPACITY;
    device_->CreateUnorderedAccessView(frame.requests.resource.Get(), nullptr, &requests, terrain_cpu);
    frame.heap = heap; frame.written_cpu = first; frame.written_gpu = gpu_first;
    frame.terrain_cpu = terrain_cpu; frame.written_stride = stride;
    return Result::Success();
}
bool RendererTextureFeedback::MatchesLayout(std::uint32_t slot, const TextureFeedbackLayout &) const noexcept
{
    return slot < frames_.size() && frames_[slot] && frames_[slot]->heap;
}
Result RendererTextureFeedback::AddClearPass(RenderGraphBuilder &graph, std::uint32_t slot,
    TextureFeedbackLayout &layout, bool restore, ResourceVersion &requests)
{
    if (slot >= frames_.size() || !frames_[slot] || !frames_[slot]->heap)
        return FeedbackFailure("Texture feedback GPU descriptors were not written.");
    const auto frame = frames_[slot];
    if (!restore) layout.clear_pass_index = graph.PassCount();
    auto pass = restore ? graph.BindPass(layout.clear_pass_index, 1200) :
        graph.AddPass(1200, "Clear texture mip requests", QueueHint::Direct);
    if (!pass) return FeedbackFailure("Texture feedback retained clear pass changed.");
    if (auto certified = frame->requests.EnsureNativeContract(device_.Get()); !certified) return certified;
    const ExternalBuffer external{frame->requests.resource.Get(), frame->completion,
        QueueHint::Direct, {}, frame->requests.NativeContract()};
    if (restore)
    {
        if (!graph.BindBuffer(layout.requests, external, Access::Common))
            return FeedbackFailure("Texture mip request retained buffer import changed.");
    }
    else
    {
        layout.requests = graph.ImportBuffer(external, Access::Common, "texture mip requests");
        requests = pass->Write(graph.Version(layout.requests), Access::UnorderedWrite);
    }
    pass->SetExecuteChecked([frame](RenderPassContext &context) {
        auto *commands = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        ID3D12DescriptorHeap *heaps[]{frame->heap}; commands->SetDescriptorHeaps(1, heaps);
        auto cpu = frame->written_cpu; cpu.ptr += frame->written_stride;
        auto gpu = frame->written_gpu; gpu.ptr += frame->written_stride;
        const UINT zero[4]{};
        commands->ClearUnorderedAccessViewUint(gpu, cpu, frame->requests.resource.Get(), zero, 0, nullptr);
        return Result::Success();
    });
    return Result::Success();
}
Result RendererTextureFeedback::ImportMetadata(RenderGraphBuilder &graph, std::uint32_t slot,
    TextureFeedbackLayout &layout, bool restore, ResourceVersion &out) const
{
    if (slot >= frames_.size() || !frames_[slot])
        return FeedbackFailure("Texture feedback metadata frame is missing.");
    auto &frame = *frames_[slot];
    if (auto certified = frame.metadata.EnsureNativeContract(device_.Get()); !certified) return certified;
    const ExternalBuffer external{frame.metadata.resource.Get(), frame.completion,
        QueueHint::Direct, {}, frame.metadata.NativeContract()};
    if (restore)
    {
        if (!graph.BindBuffer(layout.metadata_version.resource, external, Access::AllShaderRead))
            return FeedbackFailure("Texture feedback retained metadata import changed.");
    }
    else
    {
        layout.metadata_version = graph.Version(graph.ImportBuffer(external, Access::AllShaderRead,
            "Material resident mip metadata"));
    }
    out = layout.metadata_version;
    return Result::Success();
}
Result RendererTextureFeedback::AddDecodePass(RenderGraphBuilder &graph, std::uint32_t slot,
    TextureFeedbackLayout &layout, bool restore, ResourceVersion requests)
{
    if (slot >= frames_.size() || !frames_[slot]) return FeedbackFailure("Texture feedback frame is missing.");
    const auto frame = frames_[slot];
    if (!restore) layout.decode_pass_index = graph.PassCount();
    auto pass = restore ? graph.BindPass(layout.decode_pass_index, 1201) :
        graph.AddPass(1201, "Read back texture mip requests", QueueHint::Direct);
    if (!pass) return FeedbackFailure("Texture feedback retained readback pass changed.");
    if (!restore)
    {
        pass->Read(requests, Access::CopySource);
        graph.SetFinalAccess(requests, Access::Common);
    }
    pass->SetExecuteChecked([frame](RenderPassContext &context) {
        auto *commands = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
        commands->CopyBufferRegion(frame->readback.resource.Get(), 0, frame->requests.resource.Get(), 0, kRequestBytes);
        return Result::Success();
    });
    frame->scheduled = true; return Result::Success();
}
void RendererTextureFeedback::MarkSubmitted(std::uint32_t slot, const CompletionSet &completion) noexcept
{
    if (slot >= frames_.size() || !frames_[slot]) return;
    auto &frame = *frames_[slot]; frame.completion = completion;
    frame.pending = frame.scheduled;
}
Result RendererTextureFeedback::Consume(std::uint32_t slot, const CompletionSet &completed,
    std::uint64_t demand_frame, RendererTextureStreaming &streaming)
{
    if (slot >= frames_.size()) return FeedbackFailure("Texture feedback bank index is invalid.");
    const auto frame = frames_[slot];
    if (!frame || !frame->pending) return Result::Success();
    if (!frame->completion.IsSatisfiedBy(completed))
        return FeedbackFailure("Texture feedback readback was requested before all queues completed.");
    void *address{}; const D3D12_RANGE range{0, kRequestBytes};
    const auto hr = frame->readback.resource->Map(0, &range, &address);
    if (FAILED(hr)) return NativeFailure("Map texture mip requests", hr);
    const auto *words = static_cast<const std::uint32_t *>(address);
    for (UINT index = 0; index < kTextureFeedbackBindingCount; ++index)
    {
        if (!frame->mip_counts[index] || !words[index]) continue;
        const auto mip = std::min<std::uint32_t>(std::countr_zero(words[index]), frame->mip_counts[index] - 1u);
        streaming.Demand(frame->bindings[index], mip, UINT32_MAX - mip, demand_frame);
    }
    const auto *terrain = words + kTextureFeedbackBindingCount;
    for (std::size_t tile = 0; tile < frame->terrain_planes.size() / 3; ++tile)
    {
        const auto mip = texture_feedback_detail::DecodeTerrainMipRequests(terrain[tile]);
        if (mip[0] != texture_feedback_detail::kNoMipDemand)
        {
            streaming.Demand(frame->terrain_planes[tile * 3], mip[0], 0, demand_frame);
            streaming.Demand(frame->terrain_planes[tile * 3 + 1], mip[0], 0, demand_frame);
        }
        if (mip[1] != texture_feedback_detail::kNoMipDemand)
            streaming.Demand(frame->terrain_planes[tile * 3 + 2], mip[1], 0, demand_frame);
    }
    const D3D12_RANGE none{}; frame->readback.resource->Unmap(0, &none);
    frame->pending = false; return Result::Success();
}
#ifdef HS_DEVELOPMENT_TOOLS
Result RendererTextureFeedback::ReadTerrainRequests(std::uint32_t slot, const CompletionSet &completed,
    std::span<std::uint32_t, HS_TERRAIN_PAGE_TILE_CAPACITY> words,
    std::span<const TextureStreamId> &planes) const
{
    planes = {};
    if (slot >= frames_.size()) return FeedbackFailure("Texture feedback bank index is invalid.");
    const auto frame = frames_[slot];
    if (!frame || !frame->scheduled || frame->terrain_planes.empty()) return Result::Success();
    if (!frame->completion.IsSatisfiedBy(completed))
        return FeedbackFailure("Texture feedback readback was requested before all queues completed.");
    void *address{};
    const D3D12_RANGE range{kTextureFeedbackBindingCount * sizeof(std::uint32_t), kRequestBytes};
    const auto hr = frame->readback.resource->Map(0, &range, &address);
    if (FAILED(hr)) return NativeFailure("Map terrain feedback", hr);
    std::memcpy(words.data(), static_cast<const std::uint32_t *>(address) + kTextureFeedbackBindingCount,
        HS_TERRAIN_PAGE_TILE_CAPACITY * sizeof(std::uint32_t));
    const D3D12_RANGE none{};
    frame->readback.resource->Unmap(0, &none);
    planes = frame->terrain_planes;
    return Result::Success();
}
#endif
} // namespace hs
