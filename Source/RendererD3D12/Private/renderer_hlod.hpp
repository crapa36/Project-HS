#pragma once

#include "render_graph.hpp"
#include "renderer_geometry.hpp"
#include <hs/render_data/scene_hlod.hpp>

#include <DirectXMath.h>
#include <d3d12.h>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace hs
{
class HlodSlotSet
{
public:
    void Resize(std::uint32_t capacity);
    void Clear() noexcept;
    [[nodiscard]] bool Insert(std::uint32_t slot) noexcept;
    [[nodiscard]] bool Contains(std::uint32_t slot) const noexcept;
private:
    std::uint32_t capacity_{};
    std::vector<std::uint64_t> words_;
};

inline constexpr std::uint32_t kHlodProxyResident = 1u;
inline constexpr std::uint32_t kHlodRepresentationChanged = 1u;
inline constexpr std::uint32_t kHlodViewCount = 4;

struct GpuHlodProxyBinding
{
    std::uint32_t logical_page{}, physical_page_slot{}, page_version{}, content_generation{};
    std::uint32_t geometry_record_id{}, command_ordinal{}, bucket_index{}, flags{};
    std::uint32_t instance_slot{}, instance_generation{}, visible_ref_index{}, reserved{};
};
static_assert(sizeof(GpuHlodProxyBinding) == 48);

struct HlodMemberBinding
{
    std::uint64_t stable_id{};
    std::uint32_t instance_slot{}, instance_generation{};
};

struct GpuHlodBucket
{
    std::uint32_t first_command{}, command_count{}, material_word{}, reserved{};
};
static_assert(sizeof(GpuHlodBucket) == 16);

struct GpuHlodLeafMask
{
    std::uint32_t generation{}, view_mask{15}, history_flags{}, reserved{};
};
static_assert(sizeof(GpuHlodLeafMask) == 16);
struct GpuHlodProxySelection
{
    std::uint32_t view_mask{}, change_mask{}, page_version{}, reserved{};
};
static_assert(sizeof(GpuHlodProxySelection) == 16);

struct alignas(16) GpuHlodView
{
    DirectX::XMFLOAT4 origin_near{};
    DirectX::XMFLOAT4 forward{};
    std::array<DirectX::XMFLOAT4, 6> frustum_planes{};
    DirectX::XMFLOAT4 error_policy{};
};
static_assert(sizeof(GpuHlodView) == 144);
#define HS_HLOD_NATIVE
#include "../../../Content/Shaders/scene_hlod_abi.hlsli"
#undef HS_HLOD_NATIVE

struct HlodExternalBuffer
{
    ID3D12Resource *resource{};
    ResourceVersion version;
    const NativeResourceContract *contract{};
};

struct HlodFrameInputs
{
    std::uint32_t frame_slot{}, active_view_mask{1};
    std::uint64_t rendered_frame_id{}, static_scene_generation{}, history_generation{};
    bool history_valid{true};
    CompletionSet completed;
    std::string_view content_generation_id;
    std::uint32_t layout_abi{};
    std::array<std::byte, 32> layout_digest{};
    std::span<const HlodMemberBinding> members;
    std::span<const GpuHlodProxyBinding> proxies;
    std::span<const GpuHlodBucket> buckets;
    std::array<GpuHlodView, kHlodViewCount> views;
    HlodExternalBuffer static_scene, geometry_records, proxy_refs;
};

struct HlodFrameOutputs
{
    ResourceVersion leaf_masks, proxy_selection, indexed_commands, mesh_commands;
    ResourceVersion command_counts, page_demand, status;
    std::array<ID3D12Resource *, 7> resources{};
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, 2> srvs{};
    std::uint32_t static_slot_capacity{}, proxy_command_capacity{}, bucket_count{}, page_count{};
};

struct HlodStorage;
struct HlodFrameRecordData
{
    const HlodStorage *owner{};
    const HlodFrameInputs *inputs{};
    std::uint64_t rendered_frame_id{};
    bool enabled{}, history{}, upload{}, read_geometry{}, read_refs{};
    std::uint32_t slot{},previous{},bucket_count{};
};
struct HlodLayout
{
    bool valid{},history{},upload{},read_geometry{},read_refs{};
    std::array<std::uint64_t,5> shape{};
    std::array<ResourceVersion,3> guides{};
    std::array<BufferHandle,16> imports{};
    std::array<std::uint32_t,6> passes{};
    std::array<ResourceVersion,11> outputs{};
};
class HlodCandidate
{
public:
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
    [[nodiscard]] std::uint64_t DefaultBytes() const noexcept;
    [[nodiscard]] std::uint64_t UploadBytes() const noexcept;
private:
    std::shared_ptr<HlodStorage> storage_;
    friend class HlodSystem;
};

class HlodSystem
{
public:
    using ShaderReader = std::function<Result(std::string_view, std::vector<std::byte> &)>;
    HlodSystem();
    ~HlodSystem();
    HlodSystem(const HlodSystem &) = delete;
    HlodSystem &operator=(const HlodSystem &) = delete;
    [[nodiscard]] Result AllocationRequirements(ID3D12Device *, const render_data::AdmittedSceneHlod &,
        std::uint32_t static_slot_capacity, std::uint32_t frame_slot_count,
        std::uint64_t &default_bytes, std::uint64_t &upload_bytes) const;
    [[nodiscard]] Result Prepare(ID3D12Device *, D3D12MA::Allocator *,
        const std::shared_ptr<const render_data::AdmittedSceneHlod> &, std::string_view content_generation_id,
        std::uint32_t content_generation, std::uint32_t static_slot_capacity,
        std::uint32_t frame_slot_count, const ShaderReader &, HlodCandidate &) const;
    [[nodiscard]] Result Commit(HlodCandidate &&, const CompletionSet &completed);
    [[nodiscard]] Result PrepareFrameRecordData(const HlodFrameInputs &,HlodFrameRecordData &);
    [[nodiscard]] bool MatchesLayout(const HlodFrameInputs &,const HlodFrameRecordData &,const HlodLayout &)const noexcept;
    [[nodiscard]] Result Register(RenderGraphBuilder &, const HlodFrameInputs &, HlodFrameOutputs &,
        HlodLayout *layout=nullptr,const HlodFrameRecordData *prepared=nullptr);
    [[nodiscard]] Result BindRetained(RenderGraphBuilder &,const HlodFrameInputs &,
        const HlodFrameRecordData &,const HlodLayout &,HlodFrameOutputs &);
    [[nodiscard]] Result CompleteSubmission(const RenderGraphBuilder &, const CompletionSet &, bool success);
    [[nodiscard]] Result ResetAfterCompletion(const CompletionSet &completed);
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
    [[nodiscard]] CompletionSet FrameCompletion(std::uint32_t frame_slot) const noexcept;
private:
    [[nodiscard]] Result RegisterFrame(RenderGraphBuilder &,const HlodFrameInputs &,HlodFrameOutputs &,
        HlodLayout *,const HlodLayout *,const HlodFrameRecordData *);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
