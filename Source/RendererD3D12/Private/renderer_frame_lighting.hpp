#pragma once

#include "renderer_impl.hpp"
#include "renderer_view_bindings.hpp"

#include <array>

namespace hs
{
struct LightingReads
{
    const LocalShadowOutputs &local_shadows;
    const LocalProbeOutputs &local_probes;
    const VirtualShadowOutputs &virtual_shadows;
    const LightingProbeOutputs &probe;
    const LightListOutputs &lights;
};

void ReadLighting(PassBuilder &pass, const LightingReads &reads);

void ReadVolumetrics(PassBuilder &pass, const VolumetricOutputs &volumetrics, ResourceVersion raw_hdr);

struct DeferredLightingPass
{
    const ViewRootBindings &bindings;
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, 3> targets;
    std::array<ID3D12Resource *, 2> auxiliary;
    const std::array<ComPtr<ID3D12PipelineState>, 4> &pipelines;
    bool clear_targets{};
    AdaptiveShadingSystem &adaptive_shading;
    const AdaptiveShadingOutputs &adaptive_outputs;
};

[[nodiscard]] Result RecordDeferredLighting(RenderPassContext &context, const DeferredLightingPass &pass);
}
