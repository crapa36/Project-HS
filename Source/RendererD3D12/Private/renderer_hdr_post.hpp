#pragma once

#include "render_graph.hpp"
#include "view_state.hpp"
#include <hs/core/graphics_settings.hpp>

#include <DirectXMath.h>
#include <d3d12.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>
#include <vector>

namespace hs
{
struct HdrPostSettings
{
    GraphicsMotionBlur motion_blur{GraphicsMotionBlur::Off};
    bool depth_of_field{}, color_grading{};
    float focal_length_m{0.05f}, f_number{2.8f};
    float sensor_width_m{0.036f}, max_coc_pixels{12.0f};
    DirectX::XMFLOAT4 grade_lift{0, 0, 0, 0};
    DirectX::XMFLOAT4 grade_contrast{1, 1, 1, 0};
    DirectX::XMFLOAT4 grade_gain{1, 1, 1, 0};
};
[[nodiscard]] inline bool IsActiveColorGrade(const HdrPostSettings &s) noexcept
{
    return s.color_grading &&
        (s.grade_lift.x != 0.0f || s.grade_lift.y != 0.0f || s.grade_lift.z != 0.0f ||
         s.grade_contrast.x != 1.0f || s.grade_contrast.y != 1.0f || s.grade_contrast.z != 1.0f ||
         s.grade_gain.x != 1.0f || s.grade_gain.y != 1.0f || s.grade_gain.z != 1.0f);
}
#define HS_HDR_POST_NATIVE
#include "../../../Content/Shaders/hdr_post_abi.hlsli"
#undef HS_HDR_POST_NATIVE
struct HdrPostResource { ResourceVersion version; ID3D12Resource *resource{}; };
struct HdrPostInputs
{
    HdrPostResource hdr, depth, motion, surface_history, normal;
    HdrPostResource transparent_depth, transparent_motion, transparent_history, transparent_classification;
    bool transparent_guides_enabled{};
    float sharpening{};
    ViewExtent render_active, output_active;
    std::uint32_t frame_slot{};
    CompletionSet completed;
};
struct HdrPostOutputs
{
    ResourceVersion hdr;
    ID3D12Resource *hdr_resource{};
    D3D12_CPU_DESCRIPTOR_HANDLE hdr_srv{};
};
struct HdrPostTargets;
class HdrPostCandidate
{
  public:
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
  private:
    std::shared_ptr<HdrPostTargets> targets_;
    friend class HdrPostSystem;
};
class HdrPostSystem
{
  public:
    using ShaderReader = std::function<Result(std::string_view, std::vector<std::byte> &)>;
    HdrPostSystem();
    ~HdrPostSystem();
    HdrPostSystem(const HdrPostSystem &) = delete;
    HdrPostSystem &operator=(const HdrPostSystem &) = delete;
    [[nodiscard]] Result Prepare(ID3D12Device *, D3D12MA::Allocator *, ViewExtent render_capacity,
        ViewExtent output_capacity, const HdrPostSettings &, std::uint32_t frame_slot_count,
        const ShaderReader &, HdrPostCandidate &) const;
    [[nodiscard]] Result Commit(HdrPostCandidate &&, const CompletionSet &completed);
    [[nodiscard]] bool HasActiveGrade() const noexcept;
    [[nodiscard]] Result RegisterMotionAndDoF(RenderGraphBuilder &, const HdrPostInputs &,
        HdrPostConstants, HdrPostOutputs &);
    [[nodiscard]] Result RegisterGrade(RenderGraphBuilder &, const HdrPostInputs &, HdrPostOutputs &);
    [[nodiscard]] Result CompleteSubmission(const RenderGraphBuilder &, const CompletionSet &, bool success);
    [[nodiscard]] Result ResetAfterCompletion(const CompletionSet &completed);
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
