#pragma once

#include "renderer_sdk_frame.hpp"
#include "renderer_streamline.hpp"
#include <hs/renderer/renderer.hpp>
#include <memory>
#include <optional>
#include <span>

namespace hs
{
class FsrSession;
enum class SdkPresentationOwner : std::uint8_t { None, Streamline, Fsr };
enum class SdkLatencyOwner : std::uint8_t { None, Reflex };
struct SdkPresentationDisplay
{
    ViewExtent render_capacity, output_extent;
    DXGI_FORMAT format{DXGI_FORMAT_R8G8B8A8_UNORM};
    DXGI_COLOR_SPACE_TYPE color_space{DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709};
    bool vsync{}, dynamic_resolution{};
    float target_fps{};
};

// Proof that this frame's guide writes are ordered after the SDK reads of the reused slot; graph completion alone does not show that.
class PresentationInputsReusable
{
    PresentationInputsReusable() = default;
    friend class SdkPresentation;
};

class SdkPresentation
{
  public:
    SdkPresentation();
    ~SdkPresentation();
    SdkPresentation(const SdkPresentation &) = delete;
    SdkPresentation &operator=(const SdkPresentation &) = delete;
    [[nodiscard]] Result Resolve(ID3D12Device *, const RendererPresentationRequest &,
        StreamlineSession *, FsrSession *, const SdkPresentationDisplay &, bool gpu_idle_acknowledged);
    // There must be no existing swapchain for this HWND. For Streamline, upgrade
    // the creation factory first and then AttachSLChain to its created proxy.
    [[nodiscard]] Result UpgradeCreationFactory(void **factory);
    [[nodiscard]] Result CreateSwapChain(ID3D12CommandQueue *, IDXGIFactory2 *, HWND,
        const DXGI_SWAP_CHAIN_DESC1 &, DXGI_COLOR_SPACE_TYPE,
        Microsoft::WRL::ComPtr<IDXGISwapChain4> &);
    [[nodiscard]] Result AttachSLChain(IDXGISwapChain4 *, ID3D12CommandQueue *);
    [[nodiscard]] Result WaitUntilInputsReusable(std::span<ID3D12CommandQueue *const> graph_queues,
        std::optional<PresentationInputsReusable> &reusable);
    [[nodiscard]] Result RecordDirect(ID3D12GraphicsCommandList *, const SdkPresentationFrame &);
    [[nodiscard]] Result NotifySubmission(const SdkFrameIdentity &, ID3D12CommandQueue *,
                                         ID3D12Fence *, std::uint64_t value);
    [[nodiscard]] Result Present(IDXGISwapChain4 *, const SdkFrameIdentity &, UINT sync_interval, UINT flags,
                                 bool &native_presented, RendererStreamlinePresentCount *observation);
    [[nodiscard]] Result DrainBeforeSwapChainMutation(bool abandon_completed_prepare = false);
    [[nodiscard]] Result DestroyAfterGpuCompletion(bool gpu_idle_acknowledged);
    [[nodiscard]] Result PrepareResize();
    [[nodiscard]] Result CompleteResize(ViewExtent output, ViewExtent render_capacity);
    [[nodiscard]] Result SetGenerationActive(bool active);
    [[nodiscard]] Result InputSleep(const SdkFrameIdentity &);
    [[nodiscard]] Result Marker(const SdkFrameIdentity &, SdkLatencyMarker);
    [[nodiscard]] const RendererPresentationStatus &Status() const noexcept;
    void ReportFrameGenerationPolicy(const RendererPresentationRequest &requested, bool cadence_suppressed, bool allowed);
    [[nodiscard]] SdkPresentationOwner PresentationOwner() const noexcept;
    [[nodiscard]] SdkLatencyOwner LatencyOwner() const noexcept;
    [[nodiscard]] bool IsEnabled() const noexcept;
    [[nodiscard]] bool UsesFrameLimiter() const noexcept;
    [[nodiscard]] std::uint32_t OutputFramesPerRender() const noexcept;
  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    RendererPresentationStatus status_;
};
}
