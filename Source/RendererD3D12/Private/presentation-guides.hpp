#pragma once

#include "renderer_sdk_presentation.hpp"
#include <array>
#include <functional>
#include <memory>
#include <string_view>
#include <vector>

namespace hs
{
struct PresentationGuideResource { ResourceVersion version; ID3D12Resource *resource{}; };
struct PresentationGuidesInputs
{
    PresentationGuideResource display_linear, encoded_ui, depth, motion;
    PresentationGuideResource transparent_depth, transparent_motion, transparent_classification, transparent_metadata;
    ViewExtent render_active;
    std::uint32_t frame_slot{};
    CompletionSet completed;
    float paper_white_nits{200}, peak_nits{1000};
    SdkCamera camera;
    bool motion_contains_sky{};
    bool transparent_guides_enabled{};
    std::function<Result(ID3D12GraphicsCommandList *)> draw_devtools;
};
struct PresentationGuidesOutputs
{
    PresentationGuideResource hudless, ui, composite, depth, motion;
    std::shared_ptr<const void> owner;
};
struct PresentationGuidesTargets;
class PresentationGuidesCandidate
{
  public:
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
  private:
    std::shared_ptr<PresentationGuidesTargets> targets_;
    friend class PresentationGuides;
};
class PresentationGuides
{
  public:
    using ShaderReader = std::function<Result(std::string_view, std::vector<std::byte> &)>;
    PresentationGuides();
    ~PresentationGuides();
    [[nodiscard]] Result Prepare(ID3D12Device *, D3D12MA::Allocator *, ViewExtent render_capacity,
        ViewExtent output, DXGI_FORMAT output_format, DXGI_COLOR_SPACE_TYPE,
        SdkPresentationOwner, std::uint32_t frame_slots, const ShaderReader &, PresentationGuidesCandidate &) const;
    [[nodiscard]] Result Commit(PresentationGuidesCandidate &&, const CompletionSet &completed);
    [[nodiscard]] Result Register(RenderGraphBuilder &, PresentationInputsReusable, const PresentationGuidesInputs &,
        PresentationGuidesOutputs &, std::uint32_t color_pass_id, std::uint32_t guides_pass_id,
        std::uint32_t devtools_pass_id);
    [[nodiscard]] Result RegisterTagPass(RenderGraphBuilder &, const PresentationGuidesOutputs &,
        PresentationGuideResource back_buffer, SdkPresentationFrame frame, SdkPresentation &,
        std::uint32_t pass_id);
    [[nodiscard]] Result CompleteSubmission(const RenderGraphBuilder &, const CompletionSet &, bool success);
    [[nodiscard]] Result ResetAfterCompletion(const CompletionSet &completed);
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
