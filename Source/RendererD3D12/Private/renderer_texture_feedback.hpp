#pragma once

#include "renderer_texture_streaming.hpp"
#include "../../../Content/Shaders/terrain_page_abi.hlsli"
#include <hs/render_data/material_schema.hpp>
#include <array>
#include <cstdint>
#include <span>

namespace hs
{
inline constexpr std::uint32_t kTextureFeedbackBindingCount = static_cast<std::uint32_t>(render_data::kAuthoredMaterialNames.size() * render_data::kMaterialTextureSlots);
inline constexpr std::uint32_t kTextureFeedbackDescriptorCount = 2;
namespace texture_feedback_detail
{
inline constexpr std::uint32_t kNoMipDemand = ~std::uint32_t{};
[[nodiscard]] std::array<std::uint32_t, 2> DecodeTerrainMipRequests(std::uint32_t word) noexcept;
}
struct TextureFeedbackLayout
{
    BufferHandle requests{};
    ResourceVersion metadata_version{};
    std::uint32_t clear_pass_index{}, decode_pass_index{};
};
class RendererTextureFeedback
{
  public:
    RendererTextureFeedback() = default;
    RendererTextureFeedback(RendererTextureFeedback &&) noexcept = default;
    RendererTextureFeedback &operator=(RendererTextureFeedback &&) noexcept = default;
    RendererTextureFeedback(const RendererTextureFeedback &) = delete;
    RendererTextureFeedback &operator=(const RendererTextureFeedback &) = delete;
    [[nodiscard]] Result Initialize(ID3D12Device *, D3D12MA::Allocator *, std::uint32_t frame_count);
    [[nodiscard]] Result PrepareFrame(std::uint32_t, const CompletionSet &completed,
        std::span<const TextureStreamId> material_slots, std::span<const TextureStreamId> terrain_planes, const RendererTextureStreaming &,
        ResidencyManager &, std::uint32_t max_anisotropy);
    [[nodiscard]] Result WriteDescriptors(std::uint32_t, ID3D12DescriptorHeap *,
        D3D12_CPU_DESCRIPTOR_HANDLE first, D3D12_GPU_DESCRIPTOR_HANDLE gpu_first,
        D3D12_CPU_DESCRIPTOR_HANDLE terrain_cpu, UINT stride);
    [[nodiscard]] Result ImportMetadata(RenderGraphBuilder &, std::uint32_t frame,
        TextureFeedbackLayout &, bool restore, ResourceVersion &) const;
    [[nodiscard]] Result AddClearPass(RenderGraphBuilder &, std::uint32_t frame,
        TextureFeedbackLayout &, bool restore, ResourceVersion &requests);
    static void DeclareSampling(PassBuilder &pass, ResourceVersion &requests)
    { if (requests.resource) requests = pass.ReadWrite(requests, Access::UnorderedWrite); }
    [[nodiscard]] Result AddDecodePass(RenderGraphBuilder &, std::uint32_t frame,
        TextureFeedbackLayout &, bool restore, ResourceVersion requests);
    [[nodiscard]] bool MatchesLayout(std::uint32_t frame, const TextureFeedbackLayout &) const noexcept;
    void MarkSubmitted(std::uint32_t frame, const CompletionSet &) noexcept;
    [[nodiscard]] Result Consume(std::uint32_t frame, const CompletionSet &completed,
        std::uint64_t demand_frame, RendererTextureStreaming &);
#ifdef HS_DEVELOPMENT_TOOLS
    // Caller supplies a completed SubmittedFrame-validated bank; planes are borrowed until the next PrepareFrame.
    [[nodiscard]] Result ReadTerrainRequests(std::uint32_t frame, const CompletionSet &completed,
        std::span<std::uint32_t, HS_TERRAIN_PAGE_TILE_CAPACITY> words,
        std::span<const TextureStreamId> &planes) const;
#endif
  private:
    struct FeedbackFrame;
    Result Allocate(AllocationResource &, const D3D12_RESOURCE_DESC &, D3D12_HEAP_TYPE,
        D3D12_RESOURCE_STATES, ResidencyManager &, bool pinned, ResidencyTicket &);
    Result CreateFrame(FeedbackFrame &, ResidencyManager &);

    Microsoft::WRL::ComPtr<ID3D12Device> device_;
    D3D12MA::Allocator *allocator_{};
    bool unified_memory_{};
    std::uint32_t pixel_phase_{};
    std::vector<std::shared_ptr<FeedbackFrame>> frames_;
};
} // namespace hs
