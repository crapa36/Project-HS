#pragma once

#include "renderer_impl.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace hs
{
[[nodiscard]] std::uint64_t ResourceWidth(const AllocationResource &owner) noexcept;

std::optional<PassBuilder> FramePass(RenderGraphBuilder &graph, bool restore,
    std::uint32_t &ordinal, std::uint32_t id, std::string_view name, QueueHint queue);

[[nodiscard]] Result BuildFinalGraph(RenderGraphBuilder &graph, ResourceVersion back_buffer,
    bool output_dependency_interval, bool output_ready, bool presentation,
    FinalGraphLayout &layout, bool restore);

// Every reading is zero while the timing stream is off.
struct CpuStageClock
{
    using time_point = std::chrono::steady_clock::time_point;
    bool enabled{};
    time_point stage_start{Now()};

    [[nodiscard]] time_point Now() const
    {
        return enabled ? std::chrono::steady_clock::now() : time_point{};
    }
    [[nodiscard]] std::uint64_t Since(time_point begin) const
    {
        if (!enabled) return 0;
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - begin).count());
    }
    // Microseconds since start; start moves to now.
    std::uint64_t Lap(time_point &start) const
    {
        if (!enabled) return 0;
        const auto end = std::chrono::steady_clock::now();
        const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
        start = end;
        return static_cast<std::uint64_t>(elapsed);
    }
    std::uint64_t Stage() { return Lap(stage_start); }
};

// Kernel plus user time of the calling thread in 100 ns units; GetLastError is preserved.
bool CurrentThreadCpuTicks(std::uint64_t &ticks) noexcept;

#if defined(HS_DEVELOPMENT_TOOLS)
void CalibrateQueueClocks(const RenderGraphQueueExecutor &executor, bool enabled,
    std::span<FrameContext::ClockAnchor> clocks);
#endif

// Critical timing keeps only the output interval endpoints, pass ids 37 and 38,
// and records their execution slots in endpoint_positions.
[[nodiscard]] Result CollectTimestampPasses(const RenderGraphBuilder &graph, const RenderGraphQueueExecutor &executor,
    bool endpoints_only, std::vector<GpuPassTiming> &passes,
    std::optional<std::array<std::uint32_t, 2>> &endpoint_positions);

// Retained frames rebind the recorded slots in declaration order; deduplication
// is keyed by allocation owner, never by rescanning prior imports.
struct FrameGraphImports
{
    RenderGraphBuilder &graph;
    ID3D12Device *device{};
    std::vector<FrameGraphLayout::ImportSlot> &slots;
    const std::pmr::unordered_map<ID3D12Resource *, ResourceHandle> &canonical_textures;
    std::pmr::unordered_map<AllocationResource *, ResourceHandle> imported;
    bool restored{};
    std::size_t cursor{};
    bool binding_failed{};

    ResourceHandle Import(AllocationResource &resource, Access initial, std::string_view name, ResourceKind kind);
    BufferHandle Buffer(AllocationResource &resource, Access initial, std::string_view name)
    {
        return Import(resource, initial, name, ResourceKind::Buffer);
    }
    TextureHandle Texture(AllocationResource &resource, Access initial, std::string_view name)
    {
        return Import(resource, initial, name, ResourceKind::Texture);
    }
    [[nodiscard]] bool Matched() const noexcept
    {
        return !binding_failed && (!restored || cursor == slots.size());
    }
};

enum class MaterialSampling { Surface, Opacity };

struct MaterialSamplingReads
{
    std::span<const TextureStreamingGraphBinding *const> material_textures, terrain_textures;
    ResourceVersion terrain_mips, terrain_sections, texture_metadata;
    ResourceVersion entity_surface_noise, entity_surface_gradient, entity_surface_stbn;
    ResourceVersion *feedback_requests{};
};

void DeclareMaterialSampling(PassBuilder &pass, const MaterialSamplingReads &reads, bool feedback_writer,
    MaterialSampling domain = MaterialSampling::Surface, Access sampling = Access::AllShaderRead);

struct GeometryPageGraph
{
    const GeometryPageGpu *page{};
    ResourceVersion version{};
};

void DeclareGeometryPageReads(PassBuilder &pass, std::span<const GeometryPageGraph> pages, bool skin_only = false);
} // namespace hs
