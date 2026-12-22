#pragma once

#include <hs/core/result.hpp>
#include <hs/core/types.hpp>
#include "render_graph_types.hpp"

#include <d3d12.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

namespace D3D12MA { class Allocator; }
struct ID3D12Device;
struct ID3D12CommandQueue;
struct ID3D12Fence;

namespace hs
{


enum class QueueHint : std::uint8_t
{
    Direct,
    Compute,
    Copy,
};

struct CompletionSet
{
    std::uint64_t direct{};
    std::uint64_t compute{};
    std::uint64_t copy{};

    void Include(QueueHint queue, std::uint64_t value) noexcept
    {
        auto *target = queue == QueueHint::Direct ? &direct
            : queue == QueueHint::Compute ? &compute
            : queue == QueueHint::Copy ? &copy : nullptr;
        if (target && value > *target) *target = value;
    }

    void Merge(const CompletionSet &other) noexcept
    {
        Include(QueueHint::Direct, other.direct);
        Include(QueueHint::Compute, other.compute);
        Include(QueueHint::Copy, other.copy);
    }

    [[nodiscard]] std::uint64_t Required(QueueHint queue) const noexcept
    {
        return queue == QueueHint::Direct ? direct
            : queue == QueueHint::Compute ? compute
            : queue == QueueHint::Copy ? copy : 0;
    }

    [[nodiscard]] bool IsSatisfiedBy(const CompletionSet &completed) const noexcept
    {
        return completed.direct >= direct && completed.compute >= compute &&
               completed.copy >= copy;
    }
};

[[nodiscard]] constexpr bool QueueAccessCompatible(QueueHint queue, Access access) noexcept
{
    switch (queue)
    {
    case QueueHint::Direct:
        return true;
    case QueueHint::Compute:
        return access == Access::Common || access == Access::ComputeRead ||
               access == Access::UnorderedRead || access == Access::UnorderedWrite ||
               access == Access::CopySource || access == Access::CopyDest ||
               access == Access::IndirectArgs || access == Access::ConstantBuffer;
    case QueueHint::Copy:
        return access == Access::Common || access == Access::CopySource ||
               access == Access::CopyDest;
    }
    return false;
}

struct BufferRange
{
    std::uint64_t offset{};
    std::uint64_t size{};
};

struct TextureSubresourceRange
{
    std::uint32_t first_mip{};
    std::uint32_t mip_count{};
    std::uint32_t first_array_slice{};
    std::uint32_t array_slice_count{};
    std::uint32_t first_plane{};
    std::uint32_t plane_count{};
};

struct TextureDesc
{
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t format{};
    std::uint32_t flags{};
};

struct BufferDesc
{
    std::uint64_t size{};
    std::uint32_t flags{};
};

struct ExternalQueueCompletion
{
    std::shared_ptr<void> native_fence_owner;
    std::uint64_t value{};
    std::shared_ptr<void> resource_lease;
};

struct ExternalQueueBinding
{
    std::shared_ptr<void> native_queue_owner;
    QueueHint queue_type{QueueHint::Direct};
    std::shared_ptr<void> resource_lease;
};

struct ExternalResourceAccess
{
    ResourceHandle resource;
    Access incoming{Access::Common};
    Access outgoing{Access::Common};
};

enum class NativeBackingKind : std::uint8_t
{
    Unknown,
    Allocation,
    DxgiSwapchain,
    OwnedReservedTiles,
};

struct NativeResourceContract
{
    void *native_resource{};
    void *resource_identity{};
    void *device_identity{};
    void *heap_identity{};
    D3D12_RESOURCE_DESC description{};
    D3D12_HEAP_TYPE buffer_heap{D3D12_HEAP_TYPE_DEFAULT};
    std::uint64_t heap_offset{}, heap_size{};
    std::uint64_t generation{};
    NativeBackingKind backing{NativeBackingKind::Unknown};
};

struct ExternalResource
{
    void *native_resource{};
    CompletionSet completion{};
    QueueHint initial_queue{QueueHint::Direct};
    ExternalQueueCompletion external_completion{};
    const NativeResourceContract *contract{};
};
using ExternalTexture = ExternalResource;
using ExternalBuffer = ExternalResource;

class RenderGraphBuilder;
class TaskSystem;
struct GpuPassTiming;

struct NativePassSubmission
{
    std::uint32_t pass_index{};
    bool submitted{};
};

struct GraphExecutionOptions
{
    NativePassSubmission *native_pass_submission{};
    std::array<void *, 3> timestamp_query_heaps{};
    std::array<void *, 3> timestamp_readbacks{};
    std::uint32_t timestamp_base{};
    std::optional<std::array<std::uint32_t, 2>> timestamp_endpoint_positions;
    TaskSystem *task_system{};
    GpuPassTiming *cpu_pass_timings{};
    std::size_t cpu_pass_timing_count{};
};

struct GraphExecutionStats
{
    std::uint32_t direct_batches{};
    std::uint32_t compute_batches{};
    std::uint32_t copy_batches{};
    std::uint32_t cross_queue_waits{};
    std::uint32_t record_jobs{};
    std::uint32_t alias_activation_count{};
    std::uint64_t transient_bytes_without_aliasing{};
    std::uint64_t transient_backing_bytes{};
    std::uint64_t cpu_plan_us{}, cpu_record_us{}, cpu_submit_us{};
    std::uint64_t cpu_prepare_validation_us{}, cpu_prepare_info_key_us{};
    std::uint64_t cpu_prepare_compile_us{}, cpu_prepare_transient_us{};
};

class TransientResourcePool
{
  public:
    TransientResourcePool();
    ~TransientResourcePool();
    TransientResourcePool(const TransientResourcePool &) = delete;
    TransientResourcePool &operator=(const TransientResourcePool &) = delete;
    [[nodiscard]] Result Initialize(D3D12MA::Allocator *allocator, ID3D12Device *device);
    [[nodiscard]] Result ReserveTexture(const TextureDesc &description);
    void SetClaimCompletion(const CompletionSet &completion) noexcept;
    void ResetCompletedClaims(const CompletionSet &completed) noexcept;
    void Clear() noexcept;
    void Swap(TransientResourcePool &other) noexcept;
    [[nodiscard]] std::uint64_t AllocatedBytes() const noexcept;
  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    friend class RenderGraphBuilder;
};

class RenderGraphQueueExecutor
{
  public:
    RenderGraphQueueExecutor();
    ~RenderGraphQueueExecutor();
    RenderGraphQueueExecutor(const RenderGraphQueueExecutor &) = delete;
    RenderGraphQueueExecutor &operator=(const RenderGraphQueueExecutor &) = delete;

    [[nodiscard]] Result Initialize(ID3D12Device *device,
                                    ID3D12CommandQueue *direct_queue = nullptr,
                                    std::uint32_t frame_slot_count = 3,
                                    bool copy_timestamp_queries_supported = false);
    [[nodiscard]] Result Execute(RenderGraphBuilder &graph, std::uint32_t frame_slot,
                                 BarrierMode barriers, CompletionSet &completion,
                                 const GraphExecutionOptions *options = nullptr);
    [[nodiscard]] CompletionSet Completed() const noexcept;
    [[nodiscard]] Result Wait(const CompletionSet &completion);
    [[nodiscard]] Result Join(const CompletionSet &completion, QueueHint destination);
    [[nodiscard]] Result Drain();
    [[nodiscard]] std::uint64_t TimestampFrequency(QueueHint queue) const noexcept;
    [[nodiscard]] GraphExecutionStats LastExecutionStats() const noexcept;
    [[nodiscard]] ID3D12CommandQueue *NativeQueue(QueueHint queue) const noexcept;
    [[nodiscard]] ID3D12Fence *NativeFence(QueueHint queue) const noexcept;
    [[nodiscard]] Result ReleaseRecordersAfterCompletion();
    void Clear() noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class RenderPassContext
{
  public:
    [[nodiscard]] void *NativeCommandList() const noexcept;
    [[nodiscard]] void *Resolve(ResourceHandle handle) const noexcept;
    void UavBarrier(ResourceHandle handle) const noexcept;
    void UavBarriers(std::initializer_list<ResourceHandle> handles) const noexcept;
    [[nodiscard]] Result RecordLegacyResourceCommands(
        std::span<const ExternalResourceAccess> accesses,
        const std::function<Result()> &execute) const;

  private:
    RenderPassContext(void *native_command_list, void *enhanced_command_list,
                      BarrierMode barrier_mode, const void *graph,
                      QueueHint queue) noexcept;

    void *native_command_list_{};
    void *enhanced_command_list_{};
    BarrierMode barrier_mode_{};
    const void *graph_{};
    QueueHint queue_{};

    friend class RenderGraphQueueExecutor;
};

class RenderExternalPassContext
{
  public:
    [[nodiscard]] void *NativeCommandQueue() const noexcept { return native_queue_; }
    [[nodiscard]] void *Resolve(ResourceHandle handle) const noexcept;

  private:
    RenderExternalPassContext(void *native_queue, const void *graph) noexcept
        : native_queue_(native_queue), graph_(graph) {}
    void *native_queue_{};
    const void *graph_{};
    friend class RenderGraphQueueExecutor;
};

class PassBuilder
{
  public:
    void Read(ResourceVersion version, Access access);
    void Read(ResourceVersion version, Access access, BufferRange range);
    void Read(ResourceVersion version, Access access, TextureSubresourceRange range);
    [[nodiscard]] ResourceVersion Write(ResourceVersion predecessor, Access access);
    [[nodiscard]] ResourceVersion Write(ResourceVersion predecessor, Access access, BufferRange range);
    [[nodiscard]] ResourceVersion Write(ResourceVersion predecessor, Access access, TextureSubresourceRange range);
    [[nodiscard]] ResourceVersion ReadWrite(ResourceVersion predecessor, Access access);
    [[nodiscard]] ResourceVersion ReadWrite(ResourceVersion predecessor, Access access, BufferRange range);
    [[nodiscard]] ResourceVersion ReadWrite(ResourceVersion predecessor, Access access, TextureSubresourceRange range);
    void SetExecute(std::move_only_function<void(RenderPassContext &)> execute);
    void SetExecuteChecked(std::move_only_function<Result(RenderPassContext &)> execute);
    void SetExecuteOnOwner(std::move_only_function<Result(RenderPassContext &)> execute);
    void SetExternalExecute(ExternalQueueBinding binding,
        std::span<const ExternalResourceAccess> accesses,
        std::move_only_function<Result(RenderExternalPassContext &, ExternalQueueCompletion &)> execute);

  private:
    PassBuilder(void *graph, std::uint32_t pass) noexcept;

    void *graph_{};
    std::uint32_t pass_{};

    friend class RenderGraphBuilder;
};

class RenderGraphBuilder
{
  public:
    using PlanHandle = std::uint64_t;
    static constexpr std::size_t RetainedPlanCapacity = 24;
    RenderGraphBuilder();
    ~RenderGraphBuilder();

    RenderGraphBuilder(const RenderGraphBuilder &) = delete;
    RenderGraphBuilder &operator=(const RenderGraphBuilder &) = delete;

    void Reset();
    [[nodiscard]] bool RestorePlan(PlanHandle handle);
    [[nodiscard]] PlanHandle PreparedPlan() const noexcept;
    [[nodiscard]] bool AllImportsCertified() const noexcept;
    [[nodiscard]] bool BindTexture(TextureHandle slot, const ExternalTexture &texture, Access initial);
    [[nodiscard]] bool BindBuffer(BufferHandle slot, const ExternalBuffer &buffer, Access initial);
    [[nodiscard]] std::optional<PassBuilder> AddOrBindNextPass(std::optional<std::uint32_t> &retained_index,
        std::uint32_t id, std::string_view name, QueueHint queue = QueueHint::Direct);
    [[nodiscard]] std::optional<PassBuilder> BindPass(std::uint32_t declaration_index,
                                                       std::uint32_t expected_pass_id);
    [[nodiscard]] std::uint32_t ResourceCount() const noexcept;
    [[nodiscard]] TextureHandle CreateTexture(const TextureDesc &description,
                                              std::string_view name);
    [[nodiscard]] BufferHandle CreateBuffer(const BufferDesc &description,
                                            std::string_view name);
    [[nodiscard]] TextureHandle ImportTexture(const ExternalTexture &texture, Access initial,
                                              std::string_view name);
    [[nodiscard]] BufferHandle ImportBuffer(const ExternalBuffer &buffer, Access initial,
                                            std::string_view name);
    [[nodiscard]] ResourceVersion Version(ResourceHandle resource) const noexcept { return {resource, 0}; }
    [[nodiscard]] PassBuilder AddPass(std::uint32_t pass_id, std::string_view name, QueueHint queue);
    void AddOrderingDependency(std::uint32_t producer_id, std::uint32_t consumer_id);
    [[nodiscard]] std::uint32_t DeclaredPassId(std::uint32_t index) const noexcept;
    void SetFinalAccess(ResourceVersion version, Access access);

    [[nodiscard]] Result Prepare(TransientResourcePool &pool, GraphExecutionStats *capture_cpu = nullptr);
    [[nodiscard]] void *Resolve(ResourceHandle handle) const noexcept;
    [[nodiscard]] std::optional<D3D12_RESOURCE_DESC> ResourceDescription(ResourceHandle handle) const noexcept;
    [[nodiscard]] std::uint32_t PassCount() const noexcept;
    [[nodiscard]] std::uint32_t CompiledPassId(std::uint32_t execution_index) const noexcept;
    [[nodiscard]] std::string_view CompiledPassName(std::uint32_t execution_index) const noexcept;
    [[nodiscard]] QueueHint CompiledPassQueue(std::uint32_t execution_index) const noexcept;
    [[nodiscard]] std::vector<std::uint32_t> OutputDependencyClosureSlots(std::uint32_t pass_id) const;
    [[nodiscard]] bool OutputClosureImportsReady(std::span<const std::uint32_t> slots,
                                                 const CompletionSet &completed) const noexcept;
    [[nodiscard]] Access FinalAccess(ResourceHandle resource) const noexcept;
    [[nodiscard]] CompletionSet ResourceCompletion(ResourceHandle resource) const noexcept;
    [[nodiscard]] QueueHint FinalQueue(ResourceHandle resource) const noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    friend class PassBuilder;
    friend class RenderPassContext;
    friend class RenderExternalPassContext;
    friend class RenderGraphQueueExecutor;
};

}
