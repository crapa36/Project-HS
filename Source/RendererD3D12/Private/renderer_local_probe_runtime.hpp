#pragma once

#include "renderer_local_probe.hpp"
#include <hs/render_data/geometry_package.hpp>
#if defined(HS_OFFLINE_PROBE_BAKER)
#include <D3D12MemAlloc.h>
#include <wrl/client.h>
#endif

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace D3D12MA { class Allocator; }

namespace hs
{
namespace renderer_detail { struct FrameConstants; }
struct RendererConfig;
class RendererPipelineCache;
struct LocalProbeRuntimeCaptureLayout;

#if defined(HS_OFFLINE_PROBE_BAKER)
struct LocalProbeCapturePage
{
    Microsoft::WRL::ComPtr<ID3D12Resource> vertices, indices;
    Microsoft::WRL::ComPtr<D3D12MA::Allocation> vertex_allocation, index_allocation;
    ResourceVersion vertex_version, index_version;
    D3D12_VERTEX_BUFFER_VIEW vertex_view{};
    D3D12_INDEX_BUFFER_VIEW index_view{};
    std::uint32_t first_index{}, index_count{}, generation{}, page_slot{};
    std::int32_t base_vertex{};
    render_data::GeometryBounds bounds;
    bool complete{};
    std::array<std::byte, 32> source_digest{};
};
#endif

struct LocalProbePageRevision
{
    std::uint32_t page_slot{}, generation{}, index_count{};
    std::array<std::byte, 32> source_digest{};
    render_data::GeometryBounds bounds;
};
#if defined(HS_OFFLINE_PROBE_BAKER)
struct LocalProbeTextureFact
{
    std::string_view logical_id;
    std::uint32_t sampled_mip{};
    bool ready{};
};
#endif

struct LocalProbeRuntimeFrameInputs
{
    std::shared_ptr<const StaticRenderScene> scene;
    std::uint32_t static_instance_generation{};
    float foliage_density{};
    const renderer_detail::FrameConstants *frame_constants{};
    std::span<const LocalProbePageRevision> page_revisions;
    CompletionSet completed;
#if defined(HS_OFFLINE_PROBE_BAKER)
    const RendererConfig *config{};
    RendererPipelineCache *pipeline_cache{};
    std::span<const LightView> lights;
    std::span<const LocalProbeTextureFact> texture_facts;
    bool texture_facts_valid{};
    Microsoft::WRL::ComPtr<ID3D12Resource> static_instances;
    Microsoft::WRL::ComPtr<D3D12MA::Allocation> static_allocation;
    ResourceVersion static_version;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> frame_srv_heap, sampler_heap;
    D3D12_CPU_DESCRIPTOR_HANDLE frame_srv_base{};
    D3D12_GPU_DESCRIPTOR_HANDLE sampler_table{};
    std::span<const LocalProbeCapturePage> pages;
    std::span<const LocalProbeSceneRead> scene_reads;
    std::vector<std::shared_ptr<const void>> binding_owners;
    std::uint32_t max_cube_views{6};
    std::function<void(PassBuilder &)> declare_material_sampling, declare_shadow_sampling;
#endif
};

struct LocalProbeCaptureState;
#if defined(HS_DEVELOPMENT_TOOLS)
struct LocalProbeRevisionDiagnostics
{
    render_data::SceneProbeRevisions baseline, compatibility;
};
#endif
struct LocalProbeRuntimeFramePlan
{
    const LocalProbeRuntimeFrameInputs *source{};
    render_data::SceneProbeRevisions revisions;
    std::shared_ptr<const StaticRenderScene> scene;
    std::uint64_t static_instance_generation{};
#if defined(HS_OFFLINE_PROBE_BAKER)
    std::size_t light_count{},page_count{},scene_read_count{};
    std::uint32_t max_cube_views{};
    std::array<std::byte,32> capture_identity{};
    bool capture_identity_valid{},capture_sources_ready{};
    bool capture{},shadow{};
#endif
    bool active{};
};
struct LocalProbeRuntimeLayout
{
    LocalProbeLayout service;
    std::shared_ptr<LocalProbeRuntimeCaptureLayout> capture;
    bool active{};
};
class LocalProbeRuntimeCandidate
{
  private:
    LocalProbeCandidate service_;
    std::shared_ptr<LocalProbeCaptureState> capture_;
    bool prepared_{};
    friend class LocalProbeRuntime;
};

class LocalProbeRuntime
{
  public:
#if defined(HS_OFFLINE_PROBE_BAKER)
    [[nodiscard]] Result PrepareCaptureMaterialOrdinals(const std::shared_ptr<const StaticRenderScene> &,
        float foliage_density);
    [[nodiscard]] std::span<const std::uint32_t> CachedCaptureMaterialOrdinals(
        const std::shared_ptr<const StaticRenderScene> &, float foliage_density) const noexcept;
#endif
    LocalProbeRuntime();
    ~LocalProbeRuntime();
    LocalProbeRuntime(const LocalProbeRuntime &) = delete;
    LocalProbeRuntime &operator=(const LocalProbeRuntime &) = delete;
    [[nodiscard]] Result Prepare(ID3D12Device *, D3D12MA::Allocator *, ID3D12RootSignature *,
        const RendererConfig &, std::string_view scene_generation,
        LocalProbeRuntimeCandidate &, RendererPipelineCache *) const;
    [[nodiscard]] Result Commit(LocalProbeRuntimeCandidate &&, const CompletionSet &completed);
    [[nodiscard]] Result PrepareFrameRecordData(const LocalProbeRuntimeFrameInputs &,
        LocalProbeRuntimeFramePlan &);
    [[nodiscard]] bool MatchesLayout(const LocalProbeRuntimeFrameInputs &,
        const LocalProbeRuntimeFramePlan &,const LocalProbeRuntimeLayout &) const;
    [[nodiscard]] Result Register(RenderGraphBuilder &,const LocalProbeRuntimeFrameInputs &,
        const LocalProbeRuntimeFramePlan &,LocalProbeOutputs &,LocalProbeRuntimeLayout *);
    [[nodiscard]] Result BindRetained(RenderGraphBuilder &,const LocalProbeRuntimeFrameInputs &,
        const LocalProbeRuntimeFramePlan &,const LocalProbeRuntimeLayout &,LocalProbeOutputs &);
    [[nodiscard]] Result CompleteSubmission(const RenderGraphBuilder &, const CompletionSet &, bool success,
        const std::shared_ptr<const StaticRenderScene> &, render_data::SceneProbeRevisions);
    [[nodiscard]] Result ResetAfterCompletion(const CompletionSet &completed);
#if defined(HS_OFFLINE_PROBE_BAKER)
    [[nodiscard]] Result BeginOfflineIteration(const CompletionSet &,bool reflections_only);
    [[nodiscard]] Result ExportBakedPackage(RenderGraphQueueExecutor &, TransientResourcePool &,
        std::uint32_t frame_slot, BarrierMode, std::vector<std::byte> &package_bytes,
        LocalProbeOfflineGridState &, bool final_reflections);
#endif
    [[nodiscard]] render_data::SceneProbeRevisions BaselineRevisions() const noexcept;
#if defined(HS_DEVELOPMENT_TOOLS)
    [[nodiscard]] LocalProbeRevisionDiagnostics RevisionDiagnostics() const;
#endif
#if defined(HS_OFFLINE_PROBE_BAKER)
    [[nodiscard]] LocalProbeBakeStatus BakeStatus(const CompletionSet &) const noexcept;
#endif
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
  private:
    [[nodiscard]] Result CurrentRevisions(const LocalProbeRuntimeFrameInputs &,
        render_data::SceneProbeRevisions &) const;
    [[nodiscard]] Result RegisterImpl(RenderGraphBuilder &,const LocalProbeRuntimeFrameInputs &,
        const LocalProbeRuntimeFramePlan &,LocalProbeOutputs &,LocalProbeRuntimeLayout *,
        const LocalProbeRuntimeLayout *);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
