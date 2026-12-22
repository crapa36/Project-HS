#pragma once

#include "renderer_sdk_frame.hpp"

#include <memory>
#include <optional>
#include <string_view>

namespace hs
{
struct RendererStreamlinePresentCount;
enum class StreamlineFeature : std::uint8_t { SuperResolution, FrameGeneration, Reflex };
struct StreamlineFeatures
{
    bool super_resolution{}, frame_generation{}, reflex{};
};
struct StreamlineInputExtent { ViewExtent optimal, minimum, maximum; };
struct StreamlineFrameGenerationCapabilities
{
    std::uint32_t maximum_multiplier{}, minimum_dimension{}, frames_actually_presented{};
    bool dynamic_supported{}, vsync_supported{};
};
struct StreamlineReflexState
{
    bool low_latency_available{}, latency_report_available{};
    std::uint32_t statistics_window_message{};
};

class StreamlineSession
{
  public:
    StreamlineSession();
    ~StreamlineSession();
    StreamlineSession(const StreamlineSession &) = delete;
    StreamlineSession &operator=(const StreamlineSession &) = delete;

    [[nodiscard]] Result InitializeBeforeDevice(StreamlineFeatures features);
    [[nodiscard]] Result BindDevice(ID3D12Device *native_device);
    // Upgrade immediately after creation. Use the device proxy only for
    // CreateCommandQueue, the factory proxy for CreateSwapChain*, and the
    // swapchain proxy for all hooks listed by sl_hooks.h, including Present,
    // GetBuffer, GetCurrentBackBufferIndex, ResizeBuffers and fullscreen state.
    [[nodiscard]] Result UpgradeDevice(void **device);
    void ReportPresentationBootstrapFailure(std::string_view reason);
    [[nodiscard]] Result UpgradeFactory(void **factory);
    [[nodiscard]] Result UpgradeSwapChain(void **swapchain);
    [[nodiscard]] Result GetNativeInterface(void *proxy, void **native);
    [[nodiscard]] Result AttachPresentation(IDXGISwapChain4 *proxy, ID3D12CommandQueue *presenting_queue);

    [[nodiscard]] Result QueryInputExtent(const GraphicsModeId &quality, ViewExtent output,
                                         StreamlineInputExtent &range);
    [[nodiscard]] Result ConfigureReconstruction(const GraphicsModeId &quality, ViewExtent output);
    // Inputs enter NON_PIXEL_SHADER_RESOURCE, output UNORDERED_ACCESS. Graph
    // completion retains their owners. Subsequent passes rebind all CL state.
    [[nodiscard]] Result ExecuteSuperResolution(ID3D12GraphicsCommandList *commands,
                                               const SdkReconstructionFrame &frame);
    [[nodiscard]] Result ReleaseReconstructionAfterCompletion();
    [[nodiscard]] Result BeginFrame(SdkFrameIdentity identity);
    [[nodiscard]] std::optional<std::uint64_t> NativeFrameToken(SdkFrameIdentity identity) const noexcept;
    [[nodiscard]] Result InputSleep(SdkFrameIdentity identity);
    [[nodiscard]] Result Marker(SdkFrameIdentity identity, SdkLatencyMarker marker);
    [[nodiscard]] Result ConfigureReflex(bool enabled, bool boost = false, std::uint32_t frame_limit_us = 0);
    [[nodiscard]] Result QueryReflexState(StreamlineReflexState &state);
    [[nodiscard]] Result QueryFrameGenerationCapabilities(StreamlineFrameGenerationCapabilities &capabilities);
    [[nodiscard]] Result ConfigureFrameGeneration(GraphicsFrameGenerationMode mode,
                                                 std::uint32_t multiplier, float target_fps = 0.0f,
                                                 ViewExtent dynamic_resolution_optimal = {});
    [[nodiscard]] Result PreparePresent(const SdkPresentationFrame &frame);
    // Call on the present thread immediately after the actual proxy Present.
    // The presenting queue signal is the retirement boundary for FG inputs;
    // returned Present and graph fences alone do not retire them. Each lease
    // retains both COM resources and owners. The optional output captures the
    // post-Present SDK frame count without consuming it a second time.
    [[nodiscard]] Result PresentCompleted(SdkFrameIdentity identity,
                                         std::uint32_t *frames_actually_presented = nullptr,
                                         RendererStreamlinePresentCount *observation = nullptr);
    [[nodiscard]] Result WaitForPresentationInputs(ID3D12CommandQueue *queue);
    [[nodiscard]] Result DrainPresentation();
    [[nodiscard]] Result DetachPresentationAfterCompletion();
    [[nodiscard]] Result PauseFrameGeneration();
    [[nodiscard]] Result ResumeFrameGeneration(bool &frame_generation_active);
    [[nodiscard]] Result PrepareResize();
    [[nodiscard]] Result CompleteResize(ViewExtent output, ViewExtent dynamic_resolution_optimal,
                                        bool &frame_generation_active);
    [[nodiscard]] Result ShutdownAfterCompletion();
    [[nodiscard]] Result UnloadAfterProxyRelease();

    [[nodiscard]] ReconstructionAvailability Availability(StreamlineFeature feature) const noexcept;
    [[nodiscard]] std::string_view FailureReason(StreamlineFeature feature) const noexcept;
    [[nodiscard]] bool Initialized() const noexcept;
    [[nodiscard]] bool FrameGenerationEnabled() const noexcept;
    [[nodiscard]] bool ReconstructionConfigured() const noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
