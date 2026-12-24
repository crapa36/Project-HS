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
struct SubsurfaceTargets;
class SubsurfaceCandidate
{
  public:
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
  private:
    std::shared_ptr<SubsurfaceTargets> targets_;
    friend class SubsurfaceSystem;
};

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
        SubsurfaceConstants constants, SubsurfaceOutputs &outputs);
    [[nodiscard]] Result CompleteSubmission(const RenderGraphBuilder &graph,
        const CompletionSet &completion, bool success);
    [[nodiscard]] Result ResetAfterCompletion(const CompletionSet &completed);
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
