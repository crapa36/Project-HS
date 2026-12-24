#pragma once

#include "render_graph.hpp"
#include "renderer_sdk_frame.hpp"
#include "view_state.hpp"

#include <DirectXMath.h>
#include <d3d12.h>
#include <array>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace hs
{
struct AllocationResource;

#define HS_GUIDE_NATIVE
#include "../../../Content/Shaders/reconstruction_guides_abi.hlsli"
#undef HS_GUIDE_NATIVE

struct ReconstructionGuideResource
{
    ResourceVersion version;
    ID3D12Resource *resource{};
};
struct ReconstructionGuidesInputs
{
    ReconstructionGuideResource depth, motion, metadata, surface_history;
    ReconstructionGuideResource composite_hdr, opaque_hdr, exposure, transparency_revealage;
    ViewExtent render_active;
    std::uint32_t frame_slot{};
    CompletionSet completed;
    bool reset_history{};
    ReconstructionGuideResource transparent_depth, transparent_motion, transparent_history;
    ReconstructionGuideResource transparent_classification, transparent_metadata;
    ReconstructionGuideResource transparent_transport;
    bool transparent_guides_enabled{};
    ReconstructionGuideResource screen_overlay_alpha;
};
struct ReconstructionGuidesOutputs
{
    ResourceVersion pre_exposed, depth, motion;
    ID3D12Resource *pre_exposed_resource{};
    D3D12_CPU_DESCRIPTOR_HANDLE pre_exposed_srv{};
    ID3D12Resource *depth_resource{}, *motion_resource{};
    std::shared_ptr<const void> owner;
};
struct ReconstructionGuidesTargets;
class ReconstructionGuidesCandidate
{
    std::shared_ptr<ReconstructionGuidesTargets> targets_;
    friend class ReconstructionGuidesSystem;
};
class ReconstructionGuidesSystem
{
  public:
    using ShaderReader = std::function<Result(std::string_view, std::vector<std::byte> &)>;
    using ExecuteReconstruction = std::function<Result(ID3D12GraphicsCommandList *, const SdkReconstructionFrame &)>;
    ReconstructionGuidesSystem();
    ~ReconstructionGuidesSystem();
    ReconstructionGuidesSystem(const ReconstructionGuidesSystem &) = delete;
    ReconstructionGuidesSystem &operator=(const ReconstructionGuidesSystem &) = delete;
    [[nodiscard]] Result Prepare(ID3D12Device *device, D3D12MA::Allocator *allocator,
        ViewExtent render_capacity, ViewExtent output_extent, std::uint32_t frame_slot_count,
        const ShaderReader &read_shader, ReconstructionGuidesCandidate &candidate,
        bool composition_guide = false) const;
    [[nodiscard]] Result Commit(ReconstructionGuidesCandidate &&candidate,
                                const CompletionSet &completed);
    [[nodiscard]] Result Register(RenderGraphBuilder &graph, const ReconstructionGuidesInputs &inputs,
        ReconstructionGuidesConstants constants, SdkReconstructionFrame frame,
        ExecuteReconstruction execute, std::string_view provider_name,
        ReconstructionGuidesOutputs &outputs);
    [[nodiscard]] Result CompleteSubmission(const RenderGraphBuilder &graph,
        const CompletionSet &completion, bool success);
    [[nodiscard]] Result ResetAfterCompletion(const CompletionSet &completed);
  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
