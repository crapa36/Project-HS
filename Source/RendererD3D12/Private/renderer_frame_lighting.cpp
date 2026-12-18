#include "renderer_frame_lighting.hpp"

namespace hs
{
void ReadLighting(PassBuilder &pass, const LightingReads &reads)
{
    if (reads.local_shadows.resources[0])
        for (const auto version : {reads.local_shadows.metadata, reads.local_shadows.records,
                reads.local_shadows.static_bank, reads.local_shadows.dynamic_bank, reads.local_shadows.draw_records})
            pass.Read(version, Access::AllShaderRead);
    if (reads.local_probes.record_resource)
        for (const auto version : {reads.local_probes.radiance, reads.local_probes.prefiltered,
                reads.local_probes.sh, reads.local_probes.records})
            if (version.resource) pass.Read(version, Access::AllShaderRead);
    if (reads.virtual_shadows.resources[0])
        for (const auto version : {reads.virtual_shadows.metadata, reads.virtual_shadows.page_table,
                reads.virtual_shadows.static_bank, reads.virtual_shadows.dynamic_bank, reads.virtual_shadows.draw_records})
            pass.Read(version, Access::ShaderRead);
    pass.Read(reads.probe.radiance, Access::ShaderRead);
    pass.Read(reads.probe.prefiltered, Access::ShaderRead);
    pass.Read(reads.probe.irradiance, Access::ShaderRead);
    pass.Read(reads.lights.lights, Access::ShaderRead);
    pass.Read(reads.lights.grid, Access::ShaderRead);
}

void ReadVolumetrics(PassBuilder &pass, const VolumetricOutputs &volumetrics, ResourceVersion raw_hdr)
{
    if (!volumetrics.constant_resource) return;
    for (const auto version : {volumetrics.constants, volumetrics.filtered_scattering.version,
            volumetrics.column_depth.version, volumetrics.cumulative_transport.version, raw_hdr})
        pass.Read(version, Access::AllShaderRead);
}

Result RecordDeferredLighting(RenderPassContext &context, const DeferredLightingPass &pass)
{
    auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
    BindGraphics(list, pass.bindings);
    if (pass.clear_targets)
    {
        constexpr float clear[] = {0, 0, 0, 0};
        list->ClearRenderTargetView(pass.targets[0], clear, 0, nullptr);
        for (std::size_t index = 0; index < pass.auxiliary.size(); ++index)
            if (pass.auxiliary[index]) list->ClearRenderTargetView(pass.targets[index + 1], clear, 0, nullptr);
    }
    list->OMSetRenderTargets(static_cast<UINT>(pass.targets.size()), pass.targets.data(), FALSE, nullptr);
    const auto auxiliary_mask = static_cast<unsigned>(pass.auxiliary[0] != nullptr) |
        (static_cast<unsigned>(pass.auxiliary[1] != nullptr) << 1);
    list->SetPipelineState(pass.pipelines[auxiliary_mask].Get());
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    AdaptiveShadingRasterScope rate_scope;
    if (auto bound = pass.adaptive_shading.BeginRaster(context, pass.adaptive_outputs, rate_scope); !bound)
        return bound;
    list->DrawInstanced(3, 1, 0, 0);
    return Result::Success();
}
} // namespace hs
