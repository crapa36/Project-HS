#pragma once
#include <hs/render_data/quality_profiles.hpp>

#include "render_graph.hpp"
#include "view_state.hpp"

#include <hs/core/graphics_settings.hpp>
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
struct AllocationResource;
#define HS_AO_NATIVE
#include "../../../Content/Shaders/ambient_occlusion_abi.hlsli"
#undef HS_AO_NATIVE
#include "../../../Content/Shaders/ambient_occlusion_programs.hlsli"
#define HS_AO_PRODUCT(role, family, file, entry, target) inline constexpr char kAo##role##ShaderProduct[] = "render/shader/" file;
HS_AO_PROGRAMS(HS_AO_PRODUCT)
#undef HS_AO_PRODUCT

struct AmbientOcclusionGuide
{
    ResourceVersion version;
    ID3D12Resource *resource{};
};

struct AmbientOcclusionInputs
{
    AmbientOcclusionGuide depth, normal, metadata, motion, surface_history;
    ViewExtent render_active;
    std::uint32_t frame_slot{};
    std::uint64_t frame_index{};
    CompletionSet completed;
    bool reset_history{};
    AmbientOcclusionGuide adaptive_density;
    QueueHint queue{QueueHint::Direct};
};

struct AmbientOcclusionOutputs
{
    ResourceVersion ao, contact;
    ID3D12Resource *ao_resource{}, *contact_resource{};
    D3D12_CPU_DESCRIPTOR_HANDLE ao_srv{}, contact_srv{};
    bool adaptive_density_used{};
};
struct AmbientOcclusionTargets;
class AmbientOcclusionCandidate
{
  public:
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
  private:
    std::shared_ptr<AmbientOcclusionTargets> targets_;
    friend class AmbientOcclusionSystem;
};

class AmbientOcclusionSystem
{
  public:
    using ShaderReader = std::function<Result(std::string_view, std::vector<std::byte> &)>;
    AmbientOcclusionSystem();
    ~AmbientOcclusionSystem();
    AmbientOcclusionSystem(const AmbientOcclusionSystem &) = delete;
    AmbientOcclusionSystem &operator=(const AmbientOcclusionSystem &) = delete;

    [[nodiscard]] Result Prepare(ID3D12Device *device, D3D12MA::Allocator *allocator,
        ViewExtent render_capacity, GraphicsQuality quality, const render_data::QualityProfile &, bool ao_enabled,
        bool contact_enabled, std::uint32_t frame_slot_count, const ShaderReader &read_shader,
        AmbientOcclusionCandidate &candidate, bool adaptive_compute=false) const;
    [[nodiscard]] Result Commit(AmbientOcclusionCandidate &&candidate,
                                const CompletionSet &completed);
    [[nodiscard]] Result Register(RenderGraphBuilder &graph, const AmbientOcclusionInputs &inputs,
        AmbientOcclusionConstants constants, AmbientOcclusionOutputs &outputs);
    [[nodiscard]] Result CompleteSubmission(const RenderGraphBuilder &graph,
        const CompletionSet &completion, bool success);
    void ResetHistory() noexcept;
    [[nodiscard]] Result ResetAfterCompletion(const CompletionSet &completed);
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
    [[nodiscard]] bool AdaptiveComputeApplied() const noexcept;
    [[nodiscard]] std::array<const AllocationResource *, 5> DiagnosticResources() const noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
