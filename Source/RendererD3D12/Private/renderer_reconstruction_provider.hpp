#pragma once

#include "renderer_fsr.hpp"
#include "renderer_streamline.hpp"

#include <wrl/client.h>
#include <string>

namespace hs
{
// One selected reconstruction path. DLSS and FSR borrow the renderer's single
// sessions also used by presentation. Preparing a candidate never replaces
// either shared session's live reconstruction state.
class ReconstructionProvider
{
  public:
    [[nodiscard]] Result Prepare(std::string_view provider, ID3D12Device *device,
        StreamlineSession *streamline, FsrSession *fsr, const GraphicsModeId &quality,
        ViewExtent output);
    // Shared SDK configuration changes happen only after the renderer drains
    // graph work. The old provider can be configured again to restore its state.
    [[nodiscard]] Result ConfigureAfterCompletion(ViewExtent render_capacity);
    [[nodiscard]] Result ResetAfterCompletion();
    [[nodiscard]] Result Execute(ID3D12GraphicsCommandList *commands, const SdkReconstructionFrame &frame);
    [[nodiscard]] bool Initialized() const noexcept { return configured_; }
    [[nodiscard]] bool NeedsCompositionGuide() const noexcept { return composition_guide_; }
    [[nodiscard]] ReconstructionAvailability Availability() const noexcept;
    [[nodiscard]] std::string_view FailureReason() const noexcept;
    [[nodiscard]] const StreamlineInputExtent &InputRange() const noexcept { return input_; }
    [[nodiscard]] std::string_view ProviderId() const noexcept;
    [[nodiscard]] ViewExtent RenderCapacity() const noexcept { return capacity_; }
  private:
    enum class Kind { None, Dlss, Fsr };
    Kind kind_{Kind::None};
    Microsoft::WRL::ComPtr<ID3D12Device> device_;
    StreamlineSession *streamline_{};
    FsrSession *fsr_{};
    GraphicsModeId quality_;
    ViewExtent output_, capacity_;
    StreamlineInputExtent input_;
    ReconstructionAvailability availability_{ReconstructionAvailability::Unavailable};
    std::string failure_;
    bool configured_{}, configuration_attempted_{}, composition_guide_{};
};
} // namespace hs
