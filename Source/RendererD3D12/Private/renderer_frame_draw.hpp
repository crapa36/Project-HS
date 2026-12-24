#pragma once

#include "renderer_frame_state.hpp"

namespace hs
{
// What the shared geometry draws need. Passes capture it by value; the referenced state outlives the graph.
struct SceneDraw
{
    const FrameSetup &setup;
    const FrameScene &scene;
    const FrameInstances &instances;
    const FrameGeometry &geometry;
    const FrameUploadLayout &frame_upload;
    const FrameDescriptors &descriptors;
};

[[nodiscard]] ID3D12PipelineState *EnvironmentPipeline(const FrameSetup &setup, std::size_t asset, bool shadow_draw);
void BindSceneRoots(const SceneDraw &scene_draw, ID3D12GraphicsCommandList *list, bool cached_skin = true,
    bool history = true);
void DrawSceneInstances(const SceneDraw &scene_draw, ID3D12GraphicsCommandList *list, bool shadow_draw,
    std::uint32_t cascade = 0);
void DrawTranslucencyGeometry(const SceneDraw &scene_draw, const FrameTranslucency &translucency,
    ID3D12GraphicsCommandList *list, ID3D12PipelineState *pipeline, bool filter_water, bool want_water);
}
