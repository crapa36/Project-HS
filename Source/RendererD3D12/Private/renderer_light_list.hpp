#pragma once

#include "render_graph.hpp"
#include "view_state.hpp"
#include <hs/render_data/render_snapshot_values.hpp>
#include <hs/core/graphics_settings.hpp>
#include <DirectXMath.h>
#include <d3d12.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#define HS_RENDER_BINDING_NATIVE
#include "../../../Content/Shaders/render_binding_contract.hlsli"
#undef HS_RENDER_BINDING_NATIVE
#include "../../../Content/Shaders/light_list_abi.hlsli"

namespace hs
{
inline constexpr std::uint32_t kLightListResourceCount = HS_LIGHT_LIST_SRV_COUNT;
struct LocalShadowLightReference;
#define HS_LIGHT_LIST_NATIVE_TYPE_Float4 DirectX::XMFLOAT4
#define HS_LIGHT_LIST_NATIVE_TYPE_Uint4 DirectX::XMUINT4
#define HS_LIGHT_LIST_NATIVE_TYPE_Matrix DirectX::XMFLOAT4X4
#define HS_LIGHT_LIST_DECLARE_FIELD(kind, native_name, shader_name, offset) \
    HS_LIGHT_LIST_NATIVE_TYPE_##kind native_name{};
struct alignas(16) GpuLightRecord
{
    HS_LIGHT_LIST_RECORD_FIELDS(HS_LIGHT_LIST_DECLARE_FIELD)
};
#undef HS_LIGHT_LIST_DECLARE_FIELD
static_assert(sizeof(GpuLightRecord) == HS_LIGHT_LIST_RECORD_BYTES);
#define HS_LIGHT_LIST_ASSERT_OFFSET(kind, native_name, shader_name, offset) \
    static_assert(offsetof(GpuLightRecord, native_name) == offset);
HS_LIGHT_LIST_RECORD_FIELDS(HS_LIGHT_LIST_ASSERT_OFFSET)
#undef HS_LIGHT_LIST_ASSERT_OFFSET

#define HS_LIGHT_LIST_DECLARE_FIELD(kind, native_name, shader_name, offset) \
    HS_LIGHT_LIST_NATIVE_TYPE_##kind native_name{};
struct alignas(16) LightListConstants
{
    HS_LIGHT_LIST_CONSTANT_FIELDS(HS_LIGHT_LIST_DECLARE_FIELD)
};
#undef HS_LIGHT_LIST_DECLARE_FIELD
#undef HS_LIGHT_LIST_NATIVE_TYPE_Float4
#undef HS_LIGHT_LIST_NATIVE_TYPE_Uint4
#undef HS_LIGHT_LIST_NATIVE_TYPE_Matrix
static_assert(sizeof(LightListConstants) == HS_LIGHT_LIST_HEADER_BYTES);
#define HS_LIGHT_LIST_ASSERT_OFFSET(kind, native_name, shader_name, offset) \
    static_assert(offsetof(LightListConstants, native_name) == offset);
HS_LIGHT_LIST_CONSTANT_FIELDS(HS_LIGHT_LIST_ASSERT_OFFSET)
#undef HS_LIGHT_LIST_ASSERT_OFFSET

struct LightListInputs
{
    std::span<const LightView> lights;
    std::span<const LocalShadowLightReference> local_shadow_records;
    ViewExtent render_active;
    std::uint32_t frame_slot{};
    CompletionSet completed;
    DirectX::XMFLOAT4X4 unjittered_view{}, unjittered_projection{};
    DirectX::XMFLOAT3 camera_origin{};
    float near_plane{}, far_plane{};
    std::span<const std::uint64_t> transient_light_ids;
};
struct LightListOutputs
{
    ResourceVersion lights, grid;
    std::array<ID3D12Resource *, kLightListResourceCount> resources{};
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, kLightListResourceCount> srvs{};
    std::uint32_t light_count{}, directional_count{};
};
struct LightListLayout
{
    bool valid{}, clustered{};
    ViewExtent capacity{};
    std::uint32_t max_lights{};
    std::array<BufferHandle, kLightListResourceCount> resources{};
    BufferHandle upload{};
    BufferRange upload_range{};
    std::array<ResourceVersion, kLightListResourceCount> uploaded{};
    std::array<ResourceVersion, kLightListResourceCount> outputs{};
    std::array<std::uint32_t,2> passes{};
};

struct LightListTargets;
struct AllocationResource;
struct LightListDiagnostics
{
    std::array<const AllocationResource *, kLightListResourceCount> resources{};
    ViewExtent capacity{};
    std::uint32_t frame_slot_count{}, frame_slot{};
    std::uint64_t allocated_bytes{}, upload_allocated_bytes{};
};
class LightListCandidate
{
  public:
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
  private:
    std::shared_ptr<LightListTargets> targets_;
    friend class LightListSystem;
};

class LightListSystem
{
  public:
    using ShaderReader = std::function<Result(std::string_view, std::vector<std::byte> &)>;
    LightListSystem();
    ~LightListSystem();
    LightListSystem(const LightListSystem &) = delete;
    LightListSystem &operator=(const LightListSystem &) = delete;
    [[nodiscard]] Result Prepare(ID3D12Device *device, D3D12MA::Allocator *allocator,
        ViewExtent render_capacity, std::uint32_t max_lights, std::uint32_t frame_slot_count,
        const ShaderReader &read_shader, LightListCandidate &candidate) const;
    [[nodiscard]] Result Commit(LightListCandidate &&candidate, const CompletionSet &completed);
    [[nodiscard]] Result Register(RenderGraphBuilder &graph, const LightListInputs &inputs,
        LightListOutputs &outputs, LightListLayout *layout = nullptr);
    [[nodiscard]] bool MatchesLayout(const LightListLayout &, std::uint32_t frame_slot,
        std::size_t light_count, bool clustered)const noexcept;
    [[nodiscard]] Result BindRetained(RenderGraphBuilder &,const LightListInputs &,
        const LightListLayout &,LightListOutputs &);
    [[nodiscard]] Result CompleteSubmission(const RenderGraphBuilder &graph,
        const CompletionSet &completion, bool success);
    [[nodiscard]] Result ResetAfterCompletion(const CompletionSet &completed);
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
    [[nodiscard]] LightListDiagnostics DiagnosticResources() const noexcept;
  private:
    [[nodiscard]] Result RegisterFrame(RenderGraphBuilder &,const LightListInputs &,LightListOutputs &,
        LightListLayout *,const LightListLayout *);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
