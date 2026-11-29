#pragma once

#include "render_graph.hpp"
#include "view_state.hpp"

#include <DirectXMath.h>
#include <d3d12.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>
#include <vector>

namespace hs
{
// Shared with the shader: constants, descriptor slots and graph roles.
#define HS_SSS_NATIVE
#include "../../../Content/Shaders/subsurface_abi.hlsli"
#undef HS_SSS_NATIVE

struct SubsurfaceGuide { ResourceVersion version; ID3D12Resource *resource{}; };
struct SubsurfaceInputs
{
    SubsurfaceGuide depth, normal, metadata, diffuse, hdr, material_parameters;
    ViewExtent render_active;
    std::uint32_t frame_slot{};
    CompletionSet completed;
};
struct SubsurfaceOutputs
{
    ResourceVersion corrected;
    ID3D12Resource *corrected_resource{};
    D3D12_CPU_DESCRIPTOR_HANDLE corrected_srv{};
};
struct SubsurfaceLayout
{
    bool valid{}, enabled{};
    ViewExtent capacity{};
    std::array<ResourceVersion, 6> guides{};
    std::array<TextureHandle, 2> textures{};
    ResourceVersion corrected{};
    std::array<std::uint32_t, 2> passes{};
};
struct SubsurfaceTargets;
class SubsurfaceCandidate
{
  public:
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
  private:
    std::shared_ptr<SubsurfaceTargets> targets_;
    friend class SubsurfaceSystem;
};

// Native two-pass RGB screen-space diffusion. Caller selects enabled from
// resident authored capability, retains all imported resources, waits the frame
// slot, and completes every attempted graph submission, including failure.
class SubsurfaceSystem
{
  public:
    using ShaderReader = std::function<Result(std::string_view, std::vector<std::byte> &)>;
    SubsurfaceSystem();
    ~SubsurfaceSystem();
    SubsurfaceSystem(const SubsurfaceSystem &) = delete;
    SubsurfaceSystem &operator=(const SubsurfaceSystem &) = delete;
    [[nodiscard]] Result Prepare(ID3D12Device *device, D3D12MA::Allocator *allocator,
        ViewExtent render_capacity, bool enabled, std::uint32_t frame_slot_count,
        const ShaderReader &read_shader, SubsurfaceCandidate &candidate) const;
    [[nodiscard]] Result Commit(SubsurfaceCandidate &&candidate, const CompletionSet &completed);
    [[nodiscard]] Result Register(RenderGraphBuilder &graph, const SubsurfaceInputs &inputs,
        SubsurfaceConstants constants, SubsurfaceOutputs &outputs, SubsurfaceLayout *layout = nullptr);
    [[nodiscard]] Result BindRetained(RenderGraphBuilder &, const SubsurfaceInputs &,
        SubsurfaceConstants, const SubsurfaceLayout &, SubsurfaceOutputs &);
    [[nodiscard]] bool MatchesLayout(const SubsurfaceInputs &, const SubsurfaceLayout &) const noexcept;
    [[nodiscard]] bool MatchesShape(const SubsurfaceLayout &) const noexcept;
    [[nodiscard]] Result CompleteSubmission(const RenderGraphBuilder &graph,
        const CompletionSet &completion, bool success);
    [[nodiscard]] Result ResetAfterCompletion(const CompletionSet &completed);
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
    // Called only after all old submissions have reliably completed.
  private:
    [[nodiscard]] Result RegisterFrame(RenderGraphBuilder &, const SubsurfaceInputs &,
        SubsurfaceConstants, SubsurfaceOutputs &, SubsurfaceLayout *, const SubsurfaceLayout *);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace hs
