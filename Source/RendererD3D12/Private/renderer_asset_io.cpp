#include "renderer_asset_io.hpp"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <limits>
#include <new>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace hs
{
AssetReadBuffer::AssetReadBuffer(std::size_t size) : size_(size)
{
    if (size_)
    {
        data_.reset(static_cast<std::byte *>(HeapAlloc(GetProcessHeap(), 0, size_)));
        if (!data_) throw std::bad_alloc();
    }
}
AssetReadBuffer::AssetReadBuffer(AssetReadBuffer &&other) noexcept
    : data_(std::move(other.data_)), size_(std::exchange(other.size_, 0))
{}
AssetReadBuffer &AssetReadBuffer::operator=(AssetReadBuffer &&other) noexcept
{
    if (this != &other)
    {
        data_ = std::move(other.data_);
        size_ = std::exchange(other.size_, 0);
    }
    return *this;
}
void AssetReadBuffer::HeapDelete::operator()(std::byte *data) const noexcept
{
    HeapFree(GetProcessHeap(), 0, data);
}
void AssetReadBuffer::Reset() noexcept
{
    data_.reset();
    size_ = 0;
}
namespace
{
Result IoFailure(std::string message)
{
    return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12", std::move(message));
}
constexpr std::uint32_t kMaxConcurrentAssetCpuTasks = 32;
struct ReadOwner
{
    ImmutableAssetRead input;
    ResidencyTicket storage;
    AssetReadBuffer bytes;
    std::future<AssetReadBuffer> future;
    std::uint32_t *cpu_task_count{};
    // The owner joins its tasks before destroying their cancellation flag.
    std::atomic_bool cancelled{};
    ~ReadOwner()
    {
        if (future.valid()) future.wait();
        if (cpu_task_count) --*cpu_task_count;
    }
};
} // namespace
struct RendererAssetIo::Impl
{
    std::uint32_t active_cpu_tasks{};
    std::unordered_map<std::uint64_t, std::unique_ptr<ReadOwner>> reads;
};
RendererAssetIo::RendererAssetIo() : impl_(std::make_unique<Impl>()) {}
RendererAssetIo::~RendererAssetIo() = default;
bool RendererAssetIo::HasPendingReads() const noexcept { return !impl_->reads.empty(); }
void RendererAssetIo::SetWaitForReads(bool wait) noexcept { wait_for_reads_ = wait; }
Result RendererAssetIo::Enqueue(ImmutableAssetRead input, StreamingManager &streaming,
                                ResidencyManager &residency, ResidencyTicket storage, bool &submitted)
{
    submitted = false;
    const auto *page = streaming.Find(input.request);
    if (!page || page->state != StreamingPageState::Requested ||
        page->asset_id != input.logical_id || page->content_generation != input.generation ||
        input.logical_id.empty() || input.source.empty() || !input.generation_lease || !input.expected_bytes ||
        input.expected_bytes > std::numeric_limits<std::size_t>::max() ||
        input.expected_bytes > static_cast<std::uint64_t>(std::numeric_limits<std::streamsize>::max()) ||
        !storage || !residency.Contains(storage) || impl_->reads.contains(input.request.value))
        return IoFailure("Immutable asset read identity, lease or reservation is invalid.");
    if (input.ranges.empty() && (input.source.IsPacked() || input.source.HasAdmittedWholeFileProof()))
    {
        std::uint64_t bytes{};
        if (auto result = input.source.ByteCount(bytes); !result) return result;
        if (bytes != input.expected_bytes) return IoFailure("Immutable pack range differs from its reservation.");
    }
    if (!input.ranges.empty())
    {
        std::uint64_t product_bytes{}, total{};
        if (auto result = input.source.ByteCount(product_bytes); !result) return result;
        for (const auto &range : input.ranges)
        {
            if (!range.byte_count || range.offset > product_bytes ||
                range.byte_count > product_bytes - range.offset || total > UINT64_MAX - range.byte_count)
                return IoFailure("Immutable asset subresource range exceeds its admitted product.");
            total += range.byte_count;
        }
        if (total != input.expected_bytes)
            return IoFailure("Immutable asset range total differs from its host reservation.");
    }
    if (impl_->active_cpu_tasks >= kMaxConcurrentAssetCpuTasks)
        return Result::Success(); // Requested remains eligible for a later pump.
    auto read = std::make_unique<ReadOwner>();
    read->input = std::move(input);
    read->storage = storage;
    read->cpu_task_count = &impl_->active_cpu_tasks;
    ++impl_->active_cpu_tasks;
    const auto expected = read->input.expected_bytes;
    const auto key = read->input.request.value;
    auto *retained = read.get();
    impl_->reads.emplace(key, std::move(read));
    if (!streaming.BeginRead({key}) || !streaming.SubmitRead({key}))
    { impl_->reads.erase(key); return IoFailure("Async asset request state transition failed."); }
    try
    {
        auto source = std::move(retained->input.source);
        auto prepare = std::move(retained->input.prepare);
        auto ranges = std::move(retained->input.ranges);
        auto *cancellation = &retained->cancelled;
        retained->future = std::async(std::launch::async,
            [source = std::move(source), expected, prepare = std::move(prepare),
             ranges = std::move(ranges), cancellation] {
            AssetReadBuffer bytes(static_cast<std::size_t>(expected));
            if (ranges.empty())
            {
                if (auto result = source.ReadInto(bytes.Bytes()); !result)
                    throw std::runtime_error(std::string(result.Message()));
            }
            else
            {
                if (!cancellation->load(std::memory_order_acquire))
                {
                    if (auto result = source.ReadRanges(ranges, bytes.Bytes(), cancellation); !result)
                        throw std::runtime_error(std::string(result.Message()));
                }
            }
            if (prepare && !cancellation->load(std::memory_order_acquire)) prepare(bytes.Bytes());
            return bytes;
        });
    }
    catch (const std::exception &error)
    {
        static_cast<void>(streaming.FinishRead({key}));
        static_cast<void>(streaming.Cancel({key}));
        impl_->reads.erase(key);
        return IoFailure("Could not submit immutable async asset read: " + std::string(error.what()));
    }
    submitted = true;
    return Result::Success();
}
Result RendererAssetIo::Poll(StreamingRequestId request, StreamingManager &streaming,
                             ResidencyManager &residency, AssetReadCompletion &output)
{
    return CompleteRead(request, streaming, residency, output, wait_for_reads_);
}

Result RendererAssetIo::CompleteRead(StreamingRequestId request, StreamingManager &streaming,
                                     ResidencyManager &residency, AssetReadCompletion &output, bool wait)
{
    output.ready = output.cancelled = false;
    output.storage = {};
    // Release the previous payload without allocating another Debug iterator proxy.
    output.bytes.Reset();
    const auto found = impl_->reads.find(request.value);
    if (found == impl_->reads.end()) return IoFailure("Asset read owner is missing.");
    auto &read = *found->second;
    const auto *page = streaming.Find(request);
    const bool cancellation_requested = read.cancelled.load(std::memory_order_relaxed);
    const bool ledger_cancelled = !page || page->state == StreamingPageState::Cancelled ||
        page->content_generation != read.input.generation;
    const bool cancelled = cancellation_requested || ledger_cancelled;
    if (!cancellation_requested && ledger_cancelled)
        read.cancelled.store(true, std::memory_order_release);
    const auto fail_completed_read = [&](std::string message) {
        static_cast<void>(streaming.FinishRead(request));
        static_cast<void>(streaming.Cancel(request));
        static_cast<void>(residency.ReleaseNow(read.storage));
        impl_->reads.erase(found);
        return IoFailure(std::move(message));
    };
    if (!read.future.valid()) return Result::Success();
    if (!wait && read.future.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return Result::Success();
    try { read.bytes = read.future.get(); }
    catch (const std::exception &error)
    {
        return fail_completed_read("Immutable asset read failed: " + std::string(error.what()));
    }
    if (!cancelled &&
        (read.bytes.size() != read.input.expected_bytes ||
         !residency.CommitHost(read.storage, read.bytes.size())))
        return fail_completed_read("Completed immutable read size or shared host accounting is invalid.");
    static_cast<void>(streaming.FinishRead(request));
    output.ready = true;
    output.cancelled = cancelled;
    if (cancelled)
    {
        static_cast<void>(streaming.Cancel(request));
        static_cast<void>(residency.ReleaseNow(read.storage));
    }
    else
    {
        output.bytes = std::move(read.bytes);
        output.storage = read.storage;
    }
    impl_->reads.erase(found);
    return Result::Success();
}
void RendererAssetIo::Cancel(StreamingRequestId request, StreamingManager &streaming) noexcept
{
    static_cast<void>(streaming.Cancel(request));
    const auto found = impl_->reads.find(request.value);
    if (found == impl_->reads.end()) return;
    found->second->cancelled.store(true, std::memory_order_release);
}
Result RendererAssetIo::CollectCancelled(StreamingManager &streaming, ResidencyManager &residency)
{
    for (auto iterator = impl_->reads.begin(); iterator != impl_->reads.end();)
    {
        const auto request = iterator->second->input.request;
        const auto *page = streaming.Find(request);
        const bool cancelled = iterator->second->cancelled.load(std::memory_order_relaxed) || !page ||
            page->state == StreamingPageState::Cancelled ||
            page->content_generation != iterator->second->input.generation;
        ++iterator; // Poll may erase the retained owner, but never inserts one.
        if (!cancelled) continue;
        Cancel(request, streaming);
        AssetReadCompletion output;
        if (auto result = Poll(request, streaming, residency, output); !result) return result;
    }
    return Result::Success();
}
Result RendererAssetIo::DrainSubmitted(StreamingManager &streaming, ResidencyManager &residency)
{
    for (const auto &entry : impl_->reads) Cancel({entry.first}, streaming);
    while (!impl_->reads.empty())
    {
        AssetReadCompletion output;
        if (auto result = CompleteRead({impl_->reads.begin()->first}, streaming, residency, output, true); !result)
            return result;
    }
    return Result::Success();
}
void RendererAssetIo::SwapState(RendererAssetIo &other) noexcept { impl_.swap(other.impl_); }
} // namespace hs
