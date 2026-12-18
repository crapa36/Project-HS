#pragma once

#include "renderer_impl.hpp"
#include "renderer_frame_visibility.hpp"
#include "renderer_reconstruction.hpp"
#include "renderer_view_bindings.hpp"
#include "translucency_coverage.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace hs
{
struct ViewJitterInputs
{
    // Null unless SR reconstruction is active for this view.
    ReconstructionProvider *provider{};
    ViewExtent render_active{};
    std::uint64_t frame_number{};
    std::uint32_t width{}, render_width{}, render_height{};
    bool temporal{};
};

// Clip-space jitter. The phase advances only after a successful render of the
// view, and history resets keep the same phase convention.
[[nodiscard]] Result SelectViewJitter(const ViewJitterInputs &inputs, DirectX::XMFLOAT2 &jitter);

struct SdkCameraInputs
{
    DirectX::XMMATRIX view, projection;
    const SdkCamera &previous;
    DirectX::XMFLOAT4X4 current_unjittered_view_projection{}, previous_unjittered_view_projection{};
    DirectX::XMFLOAT3 position{};
    DirectX::XMFLOAT2 jitter_pixels{};
    float near_plane{}, far_plane{}, vertical_fov_radians{}, delta_seconds{};
    bool reset_history{};
};

[[nodiscard]] SdkCamera MakeSdkCamera(const SdkCameraInputs &inputs);

struct DevToolsDebugCommand
{
    std::uint8_t command{};
    std::uint64_t value{};
    std::uint32_t secondary{};
};

#if defined(HS_DEVELOPMENT_TOOLS)
struct DevToolsPanelInputs
{
    const DevToolsFrameData &devtools;
    // Pass names are the previous frame's compiled plan; this frame is not built yet.
    const RenderGraphBuilder &graph;
    D3D12MA::Allocator &allocator;
    DirectX::XMFLOAT4X4 label_view_projection{};
    std::uint64_t tick{}, checksum{};
    std::size_t instance_count{}, ui_model_count{};
    std::uint32_t particle_count{}, particle_capacity{};
};

// Records one ImGui frame through ImGui::Render. Returns the simulation command
// a button requested this frame.
DevToolsDebugCommand DrawDevToolsPanel(const DevToolsPanelInputs &inputs, PreviewEditValues &preview);
#endif

inline bool IsWaterBucket(std::size_t bucket) noexcept
{
    return bucket < kEnvironmentVisibilityBucketCount && bucket / 3 == render_data::kMeadowWaterGeometry;
}

struct TranslucencyCoverageInputs
{
    std::span<const TranslucencyDraw> draws;
    std::span<const RenderInstance> static_instances;
    std::span<const GpuStaticDrawRef> static_refs;
    std::span<const float> environment_radii;
    std::span<const GpuInstance> dynamic_instances;
    std::size_t dynamic_instance_count{};
    std::span<const std::uint8_t> cooked_skin_bounds;
    const renderer_detail::TranslucencyCoverageProjection &projection;
    bool projection_valid{};
    const DirectX::XMMATRIX &view;
    // Explicit work capture retains its diagnostic phases even for an empty raster domain.
    bool keep_outside_contributors{};
};

struct TranslucencyCoverage
{
    std::array<std::array<bool, kGpuVisibilityBucketCount>, 2> source_visible;
    bool has_water{};
    bool has_slime{};
};

[[nodiscard]] TranslucencyCoverage ResolveTranslucencyCoverage(const TranslucencyCoverageInputs &inputs);

struct RibbonDrawPass
{
    ID3D12PipelineState *oit_pipeline{};
    ID3D12PipelineState *additive_pipeline{};
    ID3D12CommandSignature *signature{};
    ID3D12Resource *arguments{};
    D3D12_GPU_VIRTUAL_ADDRESS outputs{};
    D3D12_GPU_VIRTUAL_ADDRESS previous{};
    D3D12_GPU_DESCRIPTOR_HANDLE skin_table{};
    // Additive ribbons precede the first OIT ribbon.
    std::uint32_t additive_count{};
    std::uint32_t total_count{};
};

void DrawRibbons(ID3D12GraphicsCommandList *list, const RibbonDrawPass &pass, bool oit);

void DrawBloomStep(ID3D12GraphicsCommandList *list, const ViewRootBindings &bindings,
    ID3D12PipelineState *pipeline, D3D12_CPU_DESCRIPTOR_HANDLE target, std::uint32_t width, std::uint32_t height);
} // namespace hs
