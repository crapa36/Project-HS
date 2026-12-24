#pragma once

#include "renderer_frame_state.hpp"

// Stages of RenderView in call order. A stage takes only the state it reads (const) or fills.
namespace hs
{
[[nodiscard]] Result PrepareFrameSources(const FrameSetup &setup, FrameTimings &timings, FrameLights &lights);
[[nodiscard]] Result PumpFrameStreaming(const FrameSetup &setup, FrameStreaming &streaming);
[[nodiscard]] Result OrderFrameInstances(const FrameSetup &setup, FrameHistory &history, FrameCamera &camera);
[[nodiscard]] Result PrepareStaticScene(const FrameSetup &setup, FrameHistory &history, FrameScene &scene);
[[nodiscard]] Result PlanSceneRanges(const FrameSetup &setup, FrameScene &scene, FrameGeometry &geometry);
[[nodiscard]] Result PrepareGeometryRecords(const FrameSetup &setup, FrameHistory &history, const FrameScene &scene,
    FrameGeometry &geometry);
[[nodiscard]] Result PrepareStaticDrawRefs(const FrameSetup &setup, const FrameScene &scene);
[[nodiscard]] Result PrepareVisibilityRaster(const FrameSetup &setup, FrameScene &scene, const FrameGeometry &geometry);
[[nodiscard]] Result PrepareFrameUpload(const FrameSetup &setup, const FrameScene &scene, FrameGeometry &geometry,
    FrameUploadLayout &frame_upload);
[[nodiscard]] Result EnsureVisibilityArguments(const FrameSetup &setup, FrameGeometry &geometry);
[[nodiscard]] Result PrepareFrameUi(const FrameSetup &setup, FrameTimings &timings, FrameUi &ui);
[[nodiscard]] Result PrepareViewConstants(const FrameSetup &setup, FrameLights &lights, const FrameHistory &history,
    FrameCamera &camera, FrameConstants &constants, const FrameUploadLayout &frame_upload, FramePost &post,
    FrameUi &ui);
[[nodiscard]] Result PrepareVfxLights(const FrameSetup &setup, FrameTimings &timings, FrameLights &lights,
    const FrameCamera &camera);
[[nodiscard]] Result PrepareCharacterConstants(const FrameSetup &setup, FrameTimings &timings, const FrameHistory &history,
    FrameConstants &constants, const FrameScene &scene, FrameInstances &instances,
    const FrameUploadLayout &frame_upload);
[[nodiscard]] Result PrepareFrameSkins(const FrameSetup &setup, FrameTimings &timings, const FrameLights &lights,
    FrameHistory &history, FrameConstants &constants, FrameInstances &instances);
[[nodiscard]] Result ReconcileFrameInstances(const FrameSetup &setup, FrameTimings &timings, const FrameHistory &history,
    const FrameScene &scene, FrameInstances &instances, const FrameUploadLayout &frame_upload);
[[nodiscard]] Result ReserveSkinCache(const FrameSetup &setup, FrameTimings &timings, FrameInstances &instances);
[[nodiscard]] Result ReserveDynamicScene(const FrameSetup &setup, FrameTimings &timings, FrameConstants &constants,
    FrameInstances &instances);
[[nodiscard]] Result PrepareFrameShadows(const FrameSetup &setup, const FrameLights &lights, const FrameHistory &history,
    const FrameCamera &camera, const FrameScene &scene, const FrameInstances &instances,
    const FrameGeometry &geometry, FrameShadows &shadows);
void PrepareCascadeConstants(const FrameSetup &setup, const FrameLights &lights, const FrameCamera &camera,
    FrameConstants &constants);
[[nodiscard]] Result DemandFrameStreaming(const FrameSetup &setup, FrameTimings &timings, const FrameLights &lights,
    const FrameCamera &camera, const FrameConstants &constants, FrameScene &scene, const FrameInstances &instances,
    StreamingDemandViews &demand_views, const FrameShadows &shadows);
[[nodiscard]] Result UploadStreamedTextures(const FrameSetup &setup, FrameStreaming &streaming);
[[nodiscard]] Result PrepareTextureFeedback(const FrameSetup &setup, FrameTimings &timings, const FrameStreaming &streaming);
[[nodiscard]] Result PlanDynamicSceneUpload(const FrameSetup &setup, FrameTimings &timings, const FrameScene &scene,
    FrameInstances &instances, const FrameUploadLayout &frame_upload, FrameUploads &uploads);
[[nodiscard]] Result PrepareFrameDescriptors(const FrameSetup &setup, const FrameHistory &history, const FrameScene &scene,
    const FrameInstances &instances, const FrameUploadLayout &frame_upload, FrameDescriptors &descriptors,
    FramePost &post);
[[nodiscard]] Result PrepareTranslucency(const FrameSetup &setup, const FrameCamera &camera, const FrameConstants &constants,
    const FrameScene &scene, const FrameGeometry &geometry, FrameTranslucency &translucency, FramePost &post);
void CollectGeometryPageSlots(const FrameSetup &setup);
[[nodiscard]] Result PrepareLocalShadows(const FrameSetup &setup, const FrameLights &lights, const FrameHistory &history,
    const FrameCamera &camera, FrameShadows &shadows);
[[nodiscard]] Result PrepareFrameLighting(const FrameSetup &setup, const FrameLights &lights, FrameHistory &history,
    const FrameCamera &camera, const FrameConstants &constants, const FrameScene &scene,
    const FrameGeometry &geometry, FrameLighting &lighting);
[[nodiscard]] Result CertifyBackBuffer(const FrameSetup &setup);
[[nodiscard]] Result ImportMaterialSampling(const FrameSetup &setup, FrameResources &resources, FrameVersions &versions);
[[nodiscard]] Result ImportSceneResources(const FrameSetup &setup, const FrameHistory &history, const FrameScene &scene,
    const FrameInstances &instances, const FrameUploads &uploads, FrameResources &resources, FrameVersions &versions);
[[nodiscard]] Result ImportViewTargets(const FrameSetup &setup, const FrameDescriptors &descriptors, FramePost &post,
    FrameResources &resources, FrameVersions &versions);
[[nodiscard]] Result AddTargetInitializationPasses(const FrameSetup &setup, FrameDescriptors &descriptors, const FrameUi &ui,
    FrameResources &resources, FrameVersions &versions);
[[nodiscard]] Result AddSceneUploadPasses(const FrameSetup &setup, const FrameInstances &instances, const FrameUploads &uploads,
    FrameResources &resources, FrameVersions &versions);
[[nodiscard]] Result AddSkinCachePass(const FrameSetup &setup, const FrameScene &scene, const FrameInstances &instances,
    const FrameUploadLayout &frame_upload, const FrameDescriptors &descriptors, const FrameResources &resources,
    FrameVersions &versions);
[[nodiscard]] Result AddVisibilityPasses(const FrameSetup &setup, const FrameScene &scene, const FrameInstances &instances,
    FrameGeometry &geometry, const FrameUploadLayout &frame_upload, const StreamingDemandViews &demand_views,
    const FrameDescriptors &descriptors, FrameResources &resources, FrameVersions &versions);
[[nodiscard]] Result AddVisibilityClearPasses(const FrameSetup &setup, const FrameDescriptors &descriptors,
    FrameVersions &versions);
[[nodiscard]] Result AddGBufferPasses(const FrameSetup &setup, FrameTimings &timings, const FrameHistory &history,
    const FrameScene &scene, const FrameInstances &instances, FrameGeometry &geometry,
    const FrameUploadLayout &frame_upload, FrameDescriptors &descriptors, FrameResources &resources,
    FrameVersions &versions);
[[nodiscard]] Result AddMaterialResolvePasses(const FrameSetup &setup, const FrameHistory &history, const FrameScene &scene,
    const FrameInstances &instances, const FrameGeometry &geometry, const FrameDescriptors &descriptors,
    const FrameResources &resources, FrameVersions &versions);
[[nodiscard]] Result AddShadowMapPasses(const FrameSetup &setup, const FrameLights &lights, const FrameScene &scene,
    const FrameInstances &instances, const FrameUploadLayout &frame_upload, const FrameDescriptors &descriptors,
    FrameShadows &shadows, FrameResources &resources, const FrameVersions &versions,
    PendingFrameEffects &pending_effects);
[[nodiscard]] Result AddCascadedShadowPass(const FrameSetup &setup, FrameTimings &timings, const FrameScene &scene,
    const FrameInstances &instances, const FrameGeometry &geometry, const FrameUploadLayout &frame_upload,
    FrameDescriptors &descriptors, const FrameShadows &shadows, FrameResources &resources, FrameVersions &versions);
[[nodiscard]] Result AddLightSourcePasses(const FrameSetup &setup, FrameTimings &timings, const FrameLights &lights,
    const FrameCamera &camera, const FrameScene &scene, const FrameDescriptors &descriptors,
    const FrameShadows &shadows, FrameLighting &lighting, FrameVersions &versions,
    PendingFrameEffects &pending_effects, const FrameSubmission &submission);
[[nodiscard]] Result AddAdaptiveShadingPasses(const FrameSetup &setup, FrameTimings &timings, const FrameHistory &history,
    const FrameShadows &shadows, FrameLighting &lighting, const FrameVersions &versions,
    PendingFrameEffects &pending_effects, const FrameSubmission &submission);
[[nodiscard]] Result AddAmbientOcclusionPasses(const FrameSetup &setup, FrameTimings &timings, const FrameHistory &history,
    FrameConstants &constants, const FrameDescriptors &descriptors, FrameLighting &lighting,
    const FrameVersions &versions, PendingFrameEffects &pending_effects, const FrameSubmission &submission);
[[nodiscard]] Result AddDeferredLightingPasses(const FrameSetup &setup, const FrameCamera &camera, const FrameConstants &constants,
    const FrameDescriptors &descriptors, const FrameShadows &shadows, FrameLighting &lighting,
    FrameResources &resources, FrameVersions &versions, PendingFrameEffects &pending_effects,
    const FrameSubmission &submission);
[[nodiscard]] Result AddReflectionPasses(const FrameSetup &setup, const FrameHistory &history, const FrameCamera &camera,
    const FrameConstants &constants, const FrameDescriptors &descriptors, FrameLighting &lighting,
    FrameResources &resources, FrameVersions &versions, PendingFrameEffects &pending_effects,
    const FrameSubmission &submission);
[[nodiscard]] Result AddVolumetricPasses(const FrameSetup &setup, const FrameLights &lights, const FrameHistory &history,
    const FrameCamera &camera, const FrameConstants &constants, const FrameDescriptors &descriptors,
    const FrameShadows &shadows, FrameLighting &lighting, FrameResources &resources, FrameVersions &versions,
    PendingFrameEffects &pending_effects, const FrameSubmission &submission);
[[nodiscard]] Result AddLayeredTranslucencyPasses(const FrameSetup &setup, FrameTimings &timings, const FrameHistory &history,
    FrameConstants &constants, const FrameScene &scene, const FrameInstances &instances,
    const FrameGeometry &geometry, const FrameUploadLayout &frame_upload, const FrameDescriptors &descriptors,
    const FrameShadows &shadows, const FrameLighting &lighting, FrameTranslucency &translucency,
    FrameResources &resources, const FrameVersions &versions, PendingFrameEffects &pending_effects,
    const FrameSubmission &submission);
[[nodiscard]] Result AddTransparentPass(const FrameSetup &setup, FrameTimings &timings, const FrameHistory &history,
    const FrameScene &scene, const FrameInstances &instances, const FrameGeometry &geometry,
    const FrameUploadLayout &frame_upload, FrameDescriptors &descriptors, const FrameShadows &shadows,
    const FrameLighting &lighting, const FrameTranslucency &translucency, const FrameResources &resources,
    FrameVersions &versions);
[[nodiscard]] Result AddCompositePass(const FrameSetup &setup, const FrameUploadLayout &frame_upload,
    const FrameDescriptors &descriptors, const FrameShadows &shadows, const FrameLighting &lighting,
    FrameTranslucency &translucency, FrameResources &resources, FrameVersions &versions,
    const PendingFrameEffects &pending_effects);
[[nodiscard]] Result AddScreenOverlayPass(const FrameSetup &setup, FrameConstants &constants, const FrameDescriptors &descriptors,
    FramePost &post, FrameResources &resources, FrameVersions &versions, PendingFrameEffects &pending_effects,
    const FrameSubmission &submission);
[[nodiscard]] Result AddReconstructionPasses(const FrameSetup &setup, const FrameHistory &history, const FrameCamera &camera,
    const FrameConstants &constants, const FrameDescriptors &descriptors, const FrameTranslucency &translucency,
    FramePost &post, const FrameVersions &versions, PendingFrameEffects &pending_effects,
    const FrameSubmission &submission);
[[nodiscard]] Result AddPostPasses(const FrameSetup &setup, const FrameTimings &timings, const FrameHistory &history,
    const FrameCamera &camera, const FrameConstants &constants, const FrameDescriptors &descriptors,
    const FrameTranslucency &translucency, FramePost &post, const FrameUi &ui, FrameVersions &versions,
    PendingFrameEffects &pending_effects, const FrameSubmission &submission);
[[nodiscard]] Result AddSdkPresentationPasses(const FrameSetup &setup, const FrameTranslucency &translucency,
    const FramePost &post, const FrameUi &ui, FrameVersions &versions, PendingFrameEffects &pending_effects,
    const FrameSubmission &submission);
[[nodiscard]] Result FinalizeFrameGraph(const FrameSetup &setup, FrameTimings &timings, const FrameHistory &history,
    const FrameInstances &instances, const FrameUploads &uploads, const FrameResources &resources,
    const FrameVersions &versions, const PendingFrameEffects &pending_effects, FrameSubmission &submission);
[[nodiscard]] Result PrepareFrameExecution(const FrameSetup &setup, FrameTimings &timings, const FrameConstants &constants,
    const FrameStreaming &streaming, const FrameDescriptors &descriptors, const FrameLighting &lighting,
    const FrameTranslucency &translucency, const FrameResources &resources, FrameSubmission &submission);
[[nodiscard]] Result ExecuteFrameGraph(const FrameSetup &setup, const FrameHistory &history, const FrameInstances &instances,
    const FrameStreaming &streaming, const FrameResources &resources, PendingFrameEffects &pending_effects,
    FrameSubmission &submission);
void CommitFrameInstances(const FrameSetup &setup, const FrameHistory &history, const FrameScene &scene,
    FrameInstances &instances, const FrameResources &resources);
void RecordFrameSubmission(const FrameSetup &setup, FrameTimings &timings, const FrameStreaming &streaming,
    const FrameUi &ui, const FrameResources &resources, const PendingFrameEffects &pending_effects,
    FrameSubmission &submission);
[[nodiscard]] Result CompleteFrameServices(const FrameSetup &setup, const FrameScene &scene, const FrameLighting &lighting,
    const FrameVersions &versions, PendingFrameEffects &pending_effects);
void CommitFrameShadows(const FrameSetup &setup, const FrameLights &lights, FrameShadows &shadows);
[[nodiscard]] Result CompleteFrameEffects(const FrameSetup &setup, const FrameTimings &timings, FrameGeometry &geometry,
    PendingFrameEffects &pending_effects);
[[nodiscard]] Result CommitFrameStreaming(const FrameSetup &setup, const FrameTimings &timings, const FrameScene &scene,
    const FrameUploads &uploads, const FrameDescriptors &descriptors, const FrameResources &resources,
    const PendingFrameEffects &pending_effects, const FrameSubmission &submission);
void CommitFrameHistory(const FrameSetup &setup, const FrameHistory &history, const FrameCamera &camera,
    const FrameConstants &constants, const FrameScene &scene, const FrameInstances &instances,
    const FrameDescriptors &descriptors, const FrameShadows &shadows, const FrameTranslucency &translucency,
    const FramePost &post, const FrameResources &resources);
[[nodiscard]] Result PresentFrame(const FrameSetup &setup, FrameSubmission &submission,
    [[maybe_unused]] const RendererFrameCapture *capture, RendererFrameResult &frame_result);
void DescribeFrameResult(const FrameSetup &setup, const FrameUi &ui, RendererFrameResult &frame_result);
}
