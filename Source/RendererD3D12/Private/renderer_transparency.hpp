#pragma once

#include "renderer_translucency_diagnostics_math.hpp"
#include "render_graph.hpp"
#include "view_state.hpp"
#include <hs/core/graphics_settings.hpp>
#include <hs/renderer/translucency_diagnostics.hpp>

#include <d3d12.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#define HS_RENDER_BINDING_NATIVE
#include "../../../Content/Shaders/layered_translucency_abi.hlsli"
#undef HS_RENDER_BINDING_NATIVE

namespace hs
{
class RendererPipelineCache;
struct AllocationResource;
constexpr std::uint32_t kLayeredTranslucencyMaxLayers = 8;
constexpr std::uint32_t kLayeredTranslucencyRegisterSpace = HS_TRANSLUCENCY_SPACE;
constexpr std::uint32_t kLayeredTranslucencySrvCount = HS_TRANSLUCENCY_SRV_COUNT;
constexpr std::uint32_t kLayeredTranslucencyUavCount = HS_TRANSLUCENCY_UAV_COUNT;
constexpr std::uint32_t kLayeredTranslucencyTableSize = HS_TRANSLUCENCY_TABLE_SIZE;
constexpr std::uint32_t kLayeredTranslucencyPhaseCount = HS_TRANSLUCENCY_PHASE_COUNT;
constexpr std::uint32_t kLayeredTranslucencyDescriptorsPerFrame =
    kLayeredTranslucencyTableSize * kLayeredTranslucencyPhaseCount;
enum class LayeredTranslucencyPhase : std::uint8_t
{
    Export = 0,
    Water = 1,
    MlabRaster = 2,
    MlabResolve = 3
};
struct LayeredTranslucencyGuide { ResourceVersion version; ID3D12Resource *resource{}; };
struct LayeredTranslucencySceneRead
{
    ResourceVersion version;
    Access access{Access::ShaderRead};
    bool operator==(const LayeredTranslucencySceneRead &) const noexcept = default;
};
using LayeredTranslucencyDraw = std::function<void(ID3D12GraphicsCommandList *, ID3D12PipelineState *,
    LayeredTranslucencyPhase, std::uint32_t, D3D12_GPU_DESCRIPTOR_HANDLE)>;
struct TranslucencyDiagnosticsContributorInput
{
    RendererTranslucencyDiagnosticsContributor source;
    ResourceVersion arguments;
    ID3D12Resource *argument_resource{};
    std::uint64_t argument_offset{};
};
struct TranslucencyDiagnosticsDrawCalls { std::uint32_t execute_indirect{}, draw_indexed{}, dispatch_mesh{}; };
using TranslucencyDiagnosticsDraw = std::function<TranslucencyDiagnosticsDrawCalls(ID3D12GraphicsCommandList *, ID3D12PipelineState *,
    LayeredTranslucencyPhase, std::uint32_t, D3D12_GPU_DESCRIPTOR_HANDLE, std::uint32_t contributor, std::uint64_t diagnostic_uav)>;
struct LayeredTranslucencyInputs
{
    LayeredTranslucencyGuide opaque_depth, hdr;
    D3D12_CPU_DESCRIPTOR_HANDLE opaque_readonly_dsv{};
    ViewExtent render_active;
    bool has_water{}, has_slimes{};
    std::uint32_t frame_slot{};
    CompletionSet completed;
    ID3D12DescriptorHeap *shader_heap{};
    D3D12_GPU_DESCRIPTOR_HANDLE table_gpu{};
    std::uint32_t descriptor_stride{};
    std::span<const LayeredTranslucencySceneRead> scene_reads;
    ResourceVersion previous_instances{}, previous_skin{};
    LayeredTranslucencyDraw draw;
    std::span<const TranslucencyDiagnosticsContributorInput> work_contributors;
    TranslucencyDiagnosticsDraw work_draw;
    std::uint64_t submitted_frame{}, tick{};
    std::uint32_t view_id{};
    ID3D12CommandQueue *direct_queue{};
    std::uint64_t direct_timestamp_frequency{};
};
struct LayeredTranslucencyOutputs
{
    ResourceVersion depth, motion, history, classification, metadata, transport;
    ID3D12Resource *depth_resource{}, *motion_resource{}, *history_resource{};
    ID3D12Resource *classification_resource{}, *metadata_resource{};
    ResourceVersion water_hdr;
    ResourceVersion corrected;
    ID3D12Resource *corrected_resource{};
    D3D12_CPU_DESCRIPTOR_HANDLE corrected_srv{};
    D3D12_CPU_DESCRIPTOR_HANDLE descriptors{};
};
void InitializeNullTranslucencyDescriptors(ID3D12Device *, D3D12_CPU_DESCRIPTOR_HANDLE, UINT stride);
struct LayeredTranslucencyTargets;
class LayeredTranslucencyCandidate
{
  public:
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
  private:
    std::shared_ptr<LayeredTranslucencyTargets> targets_;
    friend class TranslucencySystem;
};
class TranslucencySystem
{
  public:
    using ShaderReader = std::function<Result(std::string_view, std::vector<std::byte> &)>;
    TranslucencySystem();
    ~TranslucencySystem();
    TranslucencySystem(const TranslucencySystem &) = delete;
    TranslucencySystem &operator=(const TranslucencySystem &) = delete;
    [[nodiscard]] Result Prepare(ID3D12Device *, D3D12MA::Allocator *, ID3D12RootSignature *,
        ViewExtent capacity, std::uint32_t layer_count, bool enabled, std::uint32_t frame_slot_count,
        const ShaderReader &, RendererPipelineCache &, LayeredTranslucencyCandidate &,
        bool capture_translucency_diagnostics = false, TranslucencyDiagnosticsMode mode = TranslucencyDiagnosticsMode::Full) const;
    [[nodiscard]] Result Commit(LayeredTranslucencyCandidate &&, const CompletionSet &completed);
    [[nodiscard]] Result RegisterLayers(RenderGraphBuilder &, const LayeredTranslucencyInputs &,
        LayeredTranslucencyOutputs &);
    [[nodiscard]] Result RegisterComposition(RenderGraphBuilder &, const LayeredTranslucencyGuide &background,
        LayeredTranslucencyOutputs &);
    [[nodiscard]] Result CompleteSubmission(const RenderGraphBuilder &, const CompletionSet &, bool success);
    [[nodiscard]] Result ResetAfterCompletion(const CompletionSet &completed);
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
    [[nodiscard]] Result ConsumeCompletedWork(const CompletionSet &, std::vector<RendererTranslucencyDiagnosticsSample> &);
    [[nodiscard]] RendererTranslucencyDiagnosticsStatus WorkStatus() const;
#if defined(HS_DEVELOPMENT_TOOLS)
    [[nodiscard]] std::array<const AllocationResource *, 13> DiagnosticResources() const noexcept;
#endif
  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
