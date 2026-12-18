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
    float sharpening{}; // Grade input only; zero when bloom already sharpened it.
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
// Saved graph declarations only. Native targets, completions, descriptors and
// executable callbacks are always supplied by the current frame.
struct HdrPostMotionLayout
{
    std::uint64_t target_generation{};
    std::array<ResourceHandle, 9> imports{};
    std::array<ResourceVersion, 9> versions{};
    std::array<ResourceVersion, 9> inputs{};
    ResourceVersion output{};
    std::uint32_t first_pass{};
    bool enabled{}, motion{}, dof{}, transparent_guides{};
};
struct HdrPostGradeLayout
{
    std::uint64_t target_generation{};
    std::array<ResourceHandle, 9> imports{};
    ResourceVersion input{}, lut{}, output{};
    std::uint32_t first_pass{};
    bool enabled{}, imports_in_grade{}, initialize_lut{};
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
    // Pre-exposed output-resolution HDR. These passes never write temporal history.
    [[nodiscard]] Result RegisterMotionAndDoF(RenderGraphBuilder &, const HdrPostInputs &,
        HdrPostConstants, HdrPostOutputs &, HdrPostMotionLayout *layout = nullptr);
    [[nodiscard]] bool MatchesMotionShape(const HdrPostMotionLayout &, bool transparent_guides) const noexcept;
    [[nodiscard]] bool MatchesMotionLayout(const HdrPostInputs &, const HdrPostMotionLayout &) const noexcept;
    [[nodiscard]] Result BindRetainedMotionAndDoF(RenderGraphBuilder &, const HdrPostInputs &,
        HdrPostConstants, const HdrPostMotionLayout &, HdrPostOutputs &);
    // Invoke after bloom, on the same graph. Grade-only can be the first registration.
    [[nodiscard]] Result RegisterGrade(RenderGraphBuilder &, const HdrPostInputs &, HdrPostOutputs &,
        HdrPostGradeLayout *layout = nullptr);
    [[nodiscard]] bool MatchesGradeShape(const HdrPostGradeLayout &,
        bool geometry_registered_before_grade) const noexcept;
    [[nodiscard]] bool MatchesGradeLayout(const HdrPostInputs &, const HdrPostGradeLayout &,
        bool geometry_registered_before_grade) const noexcept;
    [[nodiscard]] Result BindRetainedGrade(RenderGraphBuilder &, const HdrPostInputs &,
        const HdrPostGradeLayout &, HdrPostOutputs &);
    [[nodiscard]] Result CompleteSubmission(const RenderGraphBuilder &, const CompletionSet &, bool success);
    [[nodiscard]] Result ResetAfterCompletion(const CompletionSet &completed);
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
    // Called only after all old submissions have reliably completed.
  private:
    [[nodiscard]] Result RegisterMotionImpl(RenderGraphBuilder &, const HdrPostInputs &,
        HdrPostConstants, HdrPostOutputs &, HdrPostMotionLayout *, const HdrPostMotionLayout *);
    [[nodiscard]] Result RegisterGradeImpl(RenderGraphBuilder &, const HdrPostInputs &,
        HdrPostOutputs &, HdrPostGradeLayout *, const HdrPostGradeLayout *);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace hs
